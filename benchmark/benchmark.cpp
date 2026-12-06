#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif
#include "../aces.h"
#include "antiqsort.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstdint>
#include <cstring>
#include <vector>
#include <random>
#include <cmath>
#include <functional>
#include <memory>
#include <new>
#include <numeric>
#include <string>
#include <thread>
#include <type_traits>

// ==================== 平台兼容与防优化宏 ====================
#ifdef _WIN32
    #ifndef NOMINMAX
        #define NOMINMAX
    #endif
    #include <windows.h>
    #include <conio.h>
#endif

#if defined(_MSC_VER)
    #include <intrin.h>
    // __noop 会完全丢弃实参，不足以阻止编译器消除排序。把被排序数据的地址
    // 写到全局 volatile 指针，再用读写屏障固定顺序，效果与 GCC 的 memory clobber 相当。
    namespace { volatile const void* g_dno_sink = nullptr; }
    template <class T>
    __forceinline void DoNotOptimize(T&& val) {
        g_dno_sink = static_cast<const void*>(std::addressof(val));
        _ReadWriteBarrier();
    }
#else
    // 输入约束（"r,m"）而非读写约束（"+r,m"）：后者在部分 GCC 版本上对指针类型
    // 会报 "impossible constraint in 'asm'"。配合 "memory" clobber 足以阻止优化器
    // 消除或重排排序调用。
    template <class T>
    inline void DoNotOptimize(T const& val) {
        asm volatile("" : : "r,m"(val) : "memory");
    }
#endif

#include "reference_sorts.h"

// GNU parallel mode（<parallel/algorithm> + OpenMP）作为并行接口的对照实现。
// 由 CMake 在 GCC + OpenMP 可用时定义 ACES_HAVE_GNU_PARALLEL；直接编译时加
// -fopenmp -DACES_HAVE_GNU_PARALLEL 启用，否则退回 benchmark/reference_sorts.h
// 里的分块并行归并。
#if defined(ACES_HAVE_GNU_PARALLEL)
    #include <parallel/algorithm>
    #include <omp.h>
#endif

// ==================== Benchmark 测试框架 ====================

// ---------- 动态内存峰值跟踪（完整矩阵用） ----------
// 重载全局 new/delete，在每个分配前放一个 Header；统计「当前存活字节」的峰值。
// 只在基准进程内生效，用来量化各算法额外申请的缓冲（如归并/基数用的 n 元素缓冲）。
namespace memtrack {

struct Header {
    std::size_t size;
    void* raw;
};

inline std::atomic<long long> live_bytes{0};
inline std::atomic<long long> peak_bytes{0};

inline void add(std::size_t n) {
    const long long l = live_bytes.fetch_add(static_cast<long long>(n)) +
                        static_cast<long long>(n);
    long long p = peak_bytes.load(std::memory_order_relaxed);
    while (l > p && !peak_bytes.compare_exchange_weak(p, l, std::memory_order_relaxed)) {
    }
}

inline void* allocate(std::size_t n, std::size_t alignment) {
    if (alignment < alignof(Header)) alignment = alignof(Header);
    const std::size_t total = n + sizeof(Header) + alignment;
    void* raw = std::malloc(total);
    if (!raw) throw std::bad_alloc();
    const std::uintptr_t start =
        reinterpret_cast<std::uintptr_t>(raw) + sizeof(Header);
    const std::uintptr_t aligned =
        (start + alignment - 1) & ~(static_cast<std::uintptr_t>(alignment) - 1);
    Header* h = reinterpret_cast<Header*>(aligned) - 1;
    h->size = n;
    h->raw = raw;
    add(n);
    return reinterpret_cast<void*>(aligned);
}

inline void release(void* p) noexcept {
    if (!p) return;
    Header* h = reinterpret_cast<Header*>(p) - 1;
    live_bytes.fetch_sub(static_cast<long long>(h->size), std::memory_order_relaxed);
    std::free(h->raw);
}

inline long long peak_delta(long long base) {
    long long p = peak_bytes.load(std::memory_order_relaxed) - base;
    return p < 0 ? 0 : p;
}

}  // namespace memtrack

void* operator new(std::size_t n) { return memtrack::allocate(n, alignof(std::max_align_t)); }
void* operator new[](std::size_t n) { return memtrack::allocate(n, alignof(std::max_align_t)); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept {
    try { return memtrack::allocate(n, alignof(std::max_align_t)); } catch (...) { return nullptr; }
}
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept {
    try { return memtrack::allocate(n, alignof(std::max_align_t)); } catch (...) { return nullptr; }
}
void* operator new(std::size_t n, std::align_val_t a) { return memtrack::allocate(n, static_cast<std::size_t>(a)); }
void* operator new[](std::size_t n, std::align_val_t a) { return memtrack::allocate(n, static_cast<std::size_t>(a)); }
void operator delete(void* p) noexcept { memtrack::release(p); }
void operator delete[](void* p) noexcept { memtrack::release(p); }
void operator delete(void* p, std::size_t) noexcept { memtrack::release(p); }
void operator delete[](void* p, std::size_t) noexcept { memtrack::release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { memtrack::release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { memtrack::release(p); }
void operator delete(void* p, std::align_val_t) noexcept { memtrack::release(p); }
void operator delete[](void* p, std::align_val_t) noexcept { memtrack::release(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { memtrack::release(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { memtrack::release(p); }

// 计时统一使用 steady_clock（单调时钟，不受系统时间调整影响），单位微秒
using Clock = std::chrono::steady_clock;

// 每次测量的最小单位是 1 微秒；调用方在数据拷贝之外计时，故不会把 memcpy 计入

// ---------- 结果校验 ----------
// 严格升序校验 + 消费结果，双重防优化
// 入参刻意用非 const 引用：DoNotOptimize 的 "+r,m" 约束不接受 const 限定的操作数
bool CheckSorted(std::vector<int>& arr) {
    for (size_t i = 1; i < arr.size(); ++i) {
        if (arr[i] < arr[i - 1]) return false;
    }
    DoNotOptimize(arr.data());
    return true;
}

// 只查有序性会让「把元素改小再排序」这类错误蒙混过关。验证时额外与预排序的
// 参考数组逐位比对，开销在计时区间之外，不影响测量结果。
struct CheckSortedPermutation {
    std::vector<int> expected;
    explicit CheckSortedPermutation(const std::vector<int>& original)
        : expected(original) {
        std::sort(expected.begin(), expected.end());
    }
    bool operator()(const std::vector<int>& arr) const {
        return std::is_sorted(arr.begin(), arr.end())
            && std::equal(arr.begin(), arr.end(), expected.begin());
    }
};

inline CheckSortedPermutation make_sorted_check(const std::vector<int>& original) {
    return CheckSortedPermutation(original);
}

// partial_sort：前 k 个必须与全排序后的前 k 个完全一致
bool CheckPartialSorted(std::vector<int>& arr, int k, const std::vector<int>& reference) {
    for (int i = 0; i < k; ++i) {
        if (arr[i] != reference[i]) return false;
    }
    DoNotOptimize(arr.data());
    return true;
}

// nth_element：第 nth 个必须等于全排序后的对应元素，且满足左右分区性质
bool CheckNthElement(std::vector<int>& arr, int nth, const std::vector<int>& reference) {
    if (arr[nth] != reference[nth]) return false;
    for (int i = 0; i < nth; ++i) {
        if (arr[i] > arr[nth]) return false;
    }
    for (size_t i = nth + 1; i < arr.size(); ++i) {
        if (arr[i] < arr[nth]) return false;
    }
    DoNotOptimize(arr.data());
    return true;
}

// ---------- 计时 ----------
// 单次操作耗时下限目标：低于该值时把计时单元拉长为「多份互不相干的拷贝」，
// 避免短操作落进时钟分辨率里被读成 0（小规模常见）。
// 虚拟化环境里 steady_clock 的底层计数器可能读到 0 或非有限值，先剔除这类样本。
// 统计量取中位数：既能抵抗偶发长尾，又不会像「丢弃低于中位数 1/4 的样本再取最小」
// 那样系统性低估耗时。
constexpr double MIN_MEASURE_US = 2000.0;
// 多份拷贝的总内存上限。64 MB 会让小数组的计时单元远超 LLC，引入缓存效应；
// 16 MB 仍能撑长短操作，又更接近常规工作集。
constexpr size_t COPY_BUDGET    = 16u << 20;
constexpr size_t MAX_COPIES     = 1u << 14;    // 计时单元最多包含的拷贝份数

// 采样结果的中位数；所有样本都不可信时返回 0
inline double robust_median(std::vector<double>& samples) {
    std::vector<double> valid;
    valid.reserve(samples.size());
    for (double v : samples) {
        if (v > 0.0 && std::isfinite(v)) valid.push_back(v);
    }
    if (valid.empty()) return 0.0;
    const std::size_t mid = valid.size() / 2;
    std::nth_element(valid.begin(), valid.begin() + mid, valid.end());
    if (valid.size() % 2 == 0) {
        const double hi = *std::max_element(valid.begin(), valid.begin() + mid);
        return (hi + valid[mid]) * 0.5;
    }
    return valid[mid];
}

// 返回微秒。拷贝发生在计时区间之外，仅测量算法本身。
// 计时单元由 copies 份互不相同的拷贝组成：份数随「单份耗时太短」自动放大，
// 上限由内存预算决定。测不出来时返回 0（打印层显示为 "-"）。
template <typename T, typename BenchFunc>
double measure_us(const std::vector<T>& original, BenchFunc func, int runs, int warmup,
                  size_t copy_budget = COPY_BUDGET) {
    // 预热
    {
        std::vector<T> arr = original;
        for (int i = 0; i < warmup; ++i) {
            arr = original;
            func(arr);
        }
    }

    const int sample_count = std::max(runs, 3);
    const size_t elem_bytes = sizeof(T) > 0 ? sizeof(T) : 1;
    const size_t n = std::max<size_t>(original.size(), 1);
    const size_t max_copies = std::min(MAX_COPIES,
        std::max<size_t>(1, copy_budget / (elem_bytes * n)));

    size_t copies = 1;
    for (;;) {
        // 一批拷贝只分配一次；每次采样用赋值（同尺寸、不再分配）复位数据。
        // 这样计时区间内没有分配器与缺页噪声，小规模读数才稳定。
        std::vector<std::vector<T>> pool(copies, original);
        std::vector<double> samples;
        samples.reserve((size_t)sample_count);
        for (int i = 0; i < sample_count; ++i) {
            for (auto& v : pool) v = original;   // 复位在计时之外
            auto start = Clock::now();
            for (auto& v : pool) {
                func(v);
                DoNotOptimize(v.data());       // O(1) 屏障，防止排序被整体优化掉
            }
            auto end = Clock::now();
            samples.push_back(
                std::chrono::duration<double, std::micro>(end - start).count() / (double)copies);
        }

        const double per_copy = robust_median(samples);
        if (per_copy <= 0.0) {
            // 时钟完全没前进：靠更多拷贝把计时单元撑长；到上限只能放弃
            if (copies >= max_copies) return 0.0;
            copies = std::min(max_copies, copies * 4);
            continue;
        }
        if (per_copy * (double)copies >= MIN_MEASURE_US || copies >= max_copies) return per_copy;

        // 按当前读数直接算出达标所需份数，省去逐级放大
        const double need = std::ceil(MIN_MEASURE_US / per_copy);
        copies = std::min(max_copies, std::max(copies * 2, (size_t)need));
    }
}

// ---------- 打印 ----------
// 0 表示该环境测不出来：数值与比值都显示 "-"，避免出现 0.0 / inf / nan
inline std::string us_text(double us) {
    if (us <= 0.0) return "-";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.1f", us);
    return buf;
}

inline std::string ratio_text(double num, double den) {
    if (num <= 0.0 || den <= 0.0) return "-";
    char buf[32];
    std::snprintf(buf, sizeof buf, "%.2fx", num / den);
    return buf;
}

// 正确性校验放在计时之外单独执行一次，避免 O(n) 校验污染计时结果
template <typename Func, typename Check>
void verify(const std::vector<int>& original, Func func, Check check, const char* label) {
    std::vector<int> arr = original;
    func(arr);
    if (!check(arr)) {
        printf("  !! %s 结果错误\n", label);
    }
}

// 任意值类型的结果校验（同样放在计时之外）
template <typename T, typename Func, typename Check>
void verify_typed(const std::vector<T>& original, Func func, Check check, const char* label) {
    std::vector<T> arr = original;
    func(arr);
    if (!check(arr)) {
        printf("  !! %s 结果错误\n", label);
    }
}

// ---------- 任意值类型的计时（用于「类型与比较器」分组） ----------
// 与 measure_us 同一套方法，只是单份拷贝更贵（可能是 std::string），
// 因此用更小的总内存预算反推允许的最大份数。
constexpr size_t TYPED_COPY_BUDGET_BYTES = size_t(8) << 20;

template <typename T, typename BenchFunc>
double measure_typed_us(const std::vector<T>& original, BenchFunc func, int runs, int warmup) {
    return measure_us(original, func, runs, warmup, TYPED_COPY_BUDGET_BYTES);
}

// ==================== 类型与比较器：被测组合 ====================
struct Record {
    int key;
    int payload;   // 原下标，用于校验稳定排序是否保持同键元素的相对顺序
};

// 按「键」构造目标类型的值。各类型的构造都保持键的相对大小（字典序与数值序一致），
// 这样同一条数据形态可以套用到所有类型上。
template <typename T>
std::vector<T> make_typed(const std::vector<int>& keys) {
    std::vector<T> out(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        if constexpr (std::is_same<T, Record>::value) {
            out[i] = Record{keys[i], (int)i};
        } else if constexpr (std::is_same<T, std::string>::value) {
            char buf[24];
            std::snprintf(buf, sizeof(buf), "%06d", keys[i]);   // 定宽补零，字典序 == 数值序
            out[i] = std::string(buf);
        } else {
            out[i] = static_cast<T>(keys[i]);
        }
    }
    return out;
}

template <typename T>
bool CheckAscending(const std::vector<T>& v) {
    return std::is_sorted(v.begin(), v.end());
}

bool CheckRecordByKey(const std::vector<Record>& v) {
    for (size_t i = 1; i < v.size(); ++i) {
        if (v[i].key < v[i - 1].key) return false;
    }
    return true;
}

bool CheckRecordStable(const std::vector<Record>& v) {
    for (size_t i = 1; i < v.size(); ++i) {
        if (v[i].key < v[i - 1].key) return false;
        if (v[i].key == v[i - 1].key && v[i].payload < v[i - 1].payload) return false;
    }
    return true;
}

// 测试数据生成器
enum class DataType {
    RANDOM, SORTED, ALMOST_SORTED, HIGHLY_SORTED, REVERSED,
    MANY_DUP, FEW_DUP, SAWTOOTH, PIPE_ORGAN,
    PERTURB_PO_01, PERTURB_PO_1
};

std::vector<int> generate_data(DataType type, int n, std::mt19937& rng) {
    std::vector<int> data(n);
    std::iota(data.begin(), data.end(), 0);

    switch (type) {
        case DataType::RANDOM:
            std::shuffle(data.begin(), data.end(), rng);
            break;
        case DataType::SORTED:
            break;  // 已经是升序（iota 生成），零扰动
        case DataType::ALMOST_SORTED: {
            std::shuffle(data.begin(), data.end(), rng);
            std::sort(data.begin(), data.end());
            int swaps = n / 100;
            for (int i = 0; i < swaps; ++i) {
                int a = std::uniform_int_distribution<>(0, n-1)(rng);
                int b = std::uniform_int_distribution<>(0, n-1)(rng);
                std::swap(data[a], data[b]);
            }
            break;
        }
        case DataType::HIGHLY_SORTED: {
            std::sort(data.begin(), data.end());
            int swaps = n / 1000;
            for (int i = 0; i < swaps; ++i) {
                int a = std::uniform_int_distribution<>(0, n-1)(rng);
                int b = std::uniform_int_distribution<>(0, n-1)(rng);
                std::swap(data[a], data[b]);
            }
            break;
        }
        case DataType::REVERSED:
            std::reverse(data.begin(), data.end());
            break;
        case DataType::MANY_DUP:
            for (auto& x : data) x = std::uniform_int_distribution<>(0, 99)(rng);
            break;
        case DataType::FEW_DUP:
            for (auto& x : data) x = std::uniform_int_distribution<>(0, 9)(rng);
            break;
        case DataType::SAWTOOTH:
            for (int i = 0; i < n; ++i) data[i] = i % 4;
            std::shuffle(data.begin(), data.end(), rng);
            break;
        case DataType::PIPE_ORGAN: {
            int mid = n / 2;
            for (int i = 0; i < mid; ++i) data[i] = i;
            for (int i = mid; i < n; ++i) data[i] = n - 1 - i;
            break;
        }
        case DataType::PERTURB_PO_01:
        case DataType::PERTURB_PO_1: {
            int mid = n / 2;
            for (int i = 0; i < mid; ++i) data[i] = i;
            for (int i = mid; i < n; ++i) data[i] = n - 1 - i;
            double perturb_rate = (type == DataType::PERTURB_PO_01) ? 0.001 : 0.01;
            int swaps = static_cast<int>(n * perturb_rate);
            for (int i = 0; i < swaps; ++i) {
                int a = std::uniform_int_distribution<>(0, n-1)(rng);
                int b = std::uniform_int_distribution<>(0, n-1)(rng);
                std::swap(data[a], data[b]);
            }
            break;
        }
    }
    return data;
}

const char* get_type_name(DataType type) {
    switch (type) {
        case DataType::RANDOM: return "完全随机";
        case DataType::SORTED: return "完全有序";
        case DataType::ALMOST_SORTED: return "几乎有序(1%交换)";
        case DataType::HIGHLY_SORTED: return "高度有序(0.1%交换)";
        case DataType::REVERSED: return "完全逆序";
        case DataType::MANY_DUP: return "大量重复(100值)";
        case DataType::FEW_DUP: return "少量重复(10值)";
        case DataType::SAWTOOTH: return "锯齿(period=4)";
        case DataType::PIPE_ORGAN: return "pipe organ";
        case DataType::PERTURB_PO_01: return "扰动pipe organ(0.1%)";
        case DataType::PERTURB_PO_1: return "扰动pipe organ(1%)";
        default: return "Unknown";
    }
}

// 全部 11 种数据形态：各分组统一使用，保证覆盖与不稳定全排序一致
inline std::vector<DataType> all_shapes() {
    return {DataType::RANDOM, DataType::SORTED, DataType::ALMOST_SORTED,
            DataType::HIGHLY_SORTED, DataType::REVERSED, DataType::MANY_DUP,
            DataType::FEW_DUP, DataType::SAWTOOTH, DataType::PIPE_ORGAN,
            DataType::PERTURB_PO_01, DataType::PERTURB_PO_1};
}

// ---------- 分组 5：不同值类型与比较器 ----------
template <typename T, typename Comp>
void run_type_combo(const char* label,
                    const std::vector<DataType>& shapes,
                    const std::vector<std::vector<int>>& keys_by_shape,
                    Comp comp, int runs, int warmup) {
    for (size_t s = 0; s < shapes.size(); ++s) {
        std::vector<T> data = make_typed<T>(keys_by_shape[s]);

        auto f_aces   = [comp](std::vector<T>& v) { aces::sort(v.begin(), v.end(), comp); };
        auto f_std    = [comp](std::vector<T>& v) { std::sort(v.begin(), v.end(), comp); };
        auto f_aces_s = [comp](std::vector<T>& v) { aces::stable_sort(v.begin(), v.end(), comp); };
        auto f_std_s  = [comp](std::vector<T>& v) { std::stable_sort(v.begin(), v.end(), comp); };

        // Record 的同键元素可区分，能直接校验稳定性；其它类型只校验有序
        // （Record 分支不比较 comp，显式 (void)comp 让捕获在两种实例化下都算作被使用）
        auto check_sort = [comp](const std::vector<T>& v) {
            if constexpr (std::is_same<T, Record>::value) {
                (void)comp;
                return CheckRecordByKey(v);
            } else {
                return std::is_sorted(v.begin(), v.end(), comp);
            }
        };
        auto check_stable = [comp](const std::vector<T>& v) {
            if constexpr (std::is_same<T, Record>::value) {
                (void)comp;
                return CheckRecordStable(v);
            } else {
                return std::is_sorted(v.begin(), v.end(), comp);
            }
        };

        verify_typed(data, f_aces,   check_sort,   "ACES sort");
        verify_typed(data, f_std,    check_sort,   "std::sort");
        verify_typed(data, f_aces_s, check_stable, "ACES stable_sort");
        verify_typed(data, f_std_s,  check_stable, "std::stable_sort");

        double ta  = measure_typed_us(data, f_aces,   runs, warmup);
        double ts  = measure_typed_us(data, f_std,    runs, warmup);
        double tas = measure_typed_us(data, f_aces_s, runs, warmup);
        double tss = measure_typed_us(data, f_std_s,  runs, warmup);

        printf("%-24s %-20s %11s %11s %11s %11s\n",
               label, get_type_name(shapes[s]),
               us_text(ta).c_str(), us_text(ts).c_str(),
               us_text(tas).c_str(), us_text(tss).c_str());
    }
}

void bench_types(int n) {
    const std::vector<DataType> shapes = all_shapes();

    std::mt19937 rng(1234);
    std::vector<std::vector<int>> keys;
    for (DataType s : shapes) keys.push_back(generate_data(s, n, rng));

    const int runs = 3;
    const int warmup = 2;

    printf("[类型与比较器] N=%d —— 不同值类型 / 比较器下 ACES 与标准库对比\n", n);
    printf("单位：微秒(us)｜取 %d 次运行的中位数｜排序结果在计时之外校验\n", runs);
    printf("%-24s %-20s %11s %11s %11s %11s\n",
           "类型 / 比较器", "场景", "sort(ACES)", "sort(std)", "stable(ACES)", "stable(std)");
    printf("--------------------------------------------------------------------------------------\n");

    run_type_combo<int>("int / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_type_combo<long long>("long long / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_type_combo<double>("double / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_type_combo<std::string>("std::string / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_type_combo<Record>("Record / 按 key 比较", shapes, keys,
                           [](const Record& a, const Record& b) { return a.key < b.key; },
                           runs, warmup);
    run_type_combo<int>("int / std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_type_combo<int>("int / 按低 8 位比较", shapes, keys,
                        [](int a, int b) { return (a & 0xFF) < (b & 0xFF); },
                        runs, warmup);
    printf("\n");
}

// ---------- 分组 7：完整矩阵（4 种类型 × 3 种比较器，时间 / 比较次数 / 峰值内存） ----------
// 每个组合都跑与主表相同的 11 种形态、5 个核心接口，并给出三组指标与倍率：
//   时间 = ACES / std（倍率 = std / ACES，越大 ACES 越快）
//   比较次数在「强制比较路径」下统计（基数排序本身不做比较，故该列反映比较路径）
//   峰值内存 = 单次执行期间新增的存活字节峰值（倍率 = std / ACES，越大 ACES 越省）

inline constexpr int METRIC_N = 50000;

template <typename Comp>
struct CountedComp {
    Comp base;
    long long* count;
    template <typename A, typename B>
    bool operator()(const A& a, const B& b) const {
        ++*count;
        return base(a, b);
    }
};

// 自定义比较器：数值按末位、字符串按末位字符（制造大量等价元素）
template <typename T>
struct KeyLess;

template <>
struct KeyLess<int> {
    bool operator()(int a, int b) const { return (a % 10) < (b % 10); }
};
template <>
struct KeyLess<long long> {
    bool operator()(long long a, long long b) const { return (a % 10) < (b % 10); }
};
template <>
struct KeyLess<double> {
    bool operator()(double a, double b) const {
        return std::fmod(a, 10.0) < std::fmod(b, 10.0);
    }
};
template <>
struct KeyLess<std::string> {
    bool operator()(const std::string& a, const std::string& b) const {
        return a.back() < b.back();   // 按末位字符，制造 10 个等价类
    }
};

struct MetricResult {
    double us = 0.0;
    long long comparisons = 0;
    long long peak_bytes = 0;
};

inline std::string mem_text(long long b) {
    char buf[32];
    if (b >= 1024LL * 1024) {
        std::snprintf(buf, sizeof buf, "%.1f MB", double(b) / 1048576.0);
    } else if (b >= 1024) {
        std::snprintf(buf, sizeof buf, "%.1f KB", double(b) / 1024.0);
    } else {
        std::snprintf(buf, sizeof buf, "%lld B", b);
    }
    return buf;
}

template <typename T, typename Comp>
bool check_sorted_by(const std::vector<T>& v, Comp comp) {
    return std::is_sorted(v.begin(), v.end(), comp);
}

template <typename T, typename Comp>
bool check_partial_by(const std::vector<T>& v, int k, Comp comp) {
    return std::is_sorted(v.begin(), v.begin() + k, comp);
}

template <typename T, typename Comp>
bool check_nth_by(const std::vector<T>& v, int nth, Comp comp) {
    if (nth < 0 || nth >= static_cast<int>(v.size())) return true;
    for (int i = 0; i < nth; ++i) {
        if (comp(v[static_cast<std::size_t>(nth)], v[static_cast<std::size_t>(i)])) return false;
    }
    for (std::size_t i = static_cast<std::size_t>(nth) + 1; i < v.size(); ++i) {
        if (comp(v[i], v[static_cast<std::size_t>(nth)])) return false;
    }
    return true;
}

// 同一算法的三组指标：时间（普通比较器）/ 比较次数（计数比较器）/ 峰值内存（普通比较器）
template <typename T, typename Comp, typename Algo, typename Verify>
MetricResult measure_algo(const std::vector<T>& data, const Algo& algo, Comp comp,
                          int runs, int warmup, Verify verify, const char* label,
                          bool aces_algo) {
    auto plain = [&algo, comp](std::vector<T>& v) { algo(v, comp); };
    const double us = measure_us(data, plain, runs, warmup);

    long long count = 0;
    {
        std::vector<T> v = data;
        algo(v, CountedComp<Comp>{comp, &count});
        if (!verify(v)) std::printf("  !! %s 结果错误\n", label);
    }

    long long peak = 0;
    {
        // ACES 的基数/归并缓冲是线程局部缓存；先释放，保证本次分配被计入峰值，
        // 否则「复用缓存」会显示成 0 字节。
        if (aces_algo) aces::release_buffer<T>();
        std::vector<T> v = data;   // 拷贝在重置峰值之前完成，不计入算法内存
        const long long base = memtrack::live_bytes.load(std::memory_order_relaxed);
        memtrack::peak_bytes.store(base, std::memory_order_relaxed);
        algo(v, comp);
        peak = memtrack::peak_delta(base);
    }
    if (aces_algo) {
        // 重新预热线程局部缓冲，避免刚释放缓存导致后续行的时间测量多算一次分配
        std::vector<T> w = data;
        algo(w, comp);
    }
    return MetricResult{us, count, peak};
}

template <typename T, typename Comp, typename AlgoA, typename AlgoS, typename Verify>
void emit_metric_row(const char* api, const char* shape,
                     const std::vector<T>& data, Comp comp,
                     AlgoA algo_a, AlgoS algo_s,
                     Verify verify_a, Verify verify_s,
                     int runs, int warmup) {
    const MetricResult ma = measure_algo(data, algo_a, comp, runs, warmup, verify_a, api, true);
    const MetricResult ms = measure_algo(data, algo_s, comp, runs, warmup, verify_s, api, false);
    std::printf("%-13s %-20s %10s %10s %7s %11lld %11lld %7s %9s %9s %7s\n",
                api, shape,
                us_text(ma.us).c_str(), us_text(ms.us).c_str(),
                ratio_text(ms.us, ma.us).c_str(),
                ma.comparisons, ms.comparisons,
                ratio_text(static_cast<double>(ms.comparisons),
                           static_cast<double>(ma.comparisons)).c_str(),
                mem_text(ma.peak_bytes).c_str(), mem_text(ms.peak_bytes).c_str(),
                ratio_text(static_cast<double>(ms.peak_bytes),
                           static_cast<double>(ma.peak_bytes)).c_str());
}

template <typename T, typename Comp>
void run_metric_combo(const char* type_label, const char* comp_label,
                      const std::vector<DataType>& shapes,
                      const std::vector<std::vector<int>>& keys_by_shape,
                      Comp comp, int runs, int warmup) {
    std::printf("[完整矩阵] %s × %s  N=%d\n", type_label, comp_label, METRIC_N);
    std::printf("%-13s %-20s %10s %10s %7s %11s %11s %7s %9s %9s %7s\n",
                "接口", "场景", "ACES时间", "std时间", "时间倍率",
                "ACES比较", "std比较", "比较倍率", "ACES内存", "std内存", "内存倍率");
    std::printf("--------------------------------------------------------------------------------------------------------------\n");

    for (std::size_t s = 0; s < shapes.size(); ++s) {
        const std::vector<T> data = make_typed<T>(keys_by_shape[s]);
        const int k = static_cast<int>(data.size()) / 1000;
        const int nth = static_cast<int>(data.size()) / 2;
        const char* shape = get_type_name(shapes[s]);

        auto verify_sorted  = [comp](const std::vector<T>& v) { return check_sorted_by(v, comp); };
        auto verify_partial = [comp, k](const std::vector<T>& v) { return check_partial_by(v, k, comp); };
        auto verify_nth     = [comp, nth](const std::vector<T>& v) { return check_nth_by(v, nth, comp); };

        emit_metric_row<T>("sort", shape, data, comp,
            [](std::vector<T>& v, auto c) { aces::sort(v.begin(), v.end(), c); },
            [](std::vector<T>& v, auto c) { std::sort(v.begin(), v.end(), c); },
            verify_sorted, verify_sorted, runs, warmup);

        emit_metric_row<T>("stable_sort", shape, data, comp,
            [](std::vector<T>& v, auto c) { aces::stable_sort(v.begin(), v.end(), c); },
            [](std::vector<T>& v, auto c) { std::stable_sort(v.begin(), v.end(), c); },
            verify_sorted, verify_sorted, runs, warmup);

        emit_metric_row<T>("stable_inplace", shape, data, comp,
            [](std::vector<T>& v, auto c) { aces::stable_sort_inplace(v.begin(), v.end(), c); },
            [](std::vector<T>& v, auto c) { std::stable_sort(v.begin(), v.end(), c); },
            verify_sorted, verify_sorted, runs, warmup);

        emit_metric_row<T>("partial_sort", shape, data, comp,
            [k](std::vector<T>& v, auto c) { aces::partial_sort(v.begin(), v.begin() + k, v.end(), c); },
            [k](std::vector<T>& v, auto c) { std::partial_sort(v.begin(), v.begin() + k, v.end(), c); },
            verify_partial, verify_partial, runs, warmup);

        emit_metric_row<T>("nth_element", shape, data, comp,
            [nth](std::vector<T>& v, auto c) { aces::nth_element(v.begin(), v.begin() + nth, v.end(), c); },
            [nth](std::vector<T>& v, auto c) { std::nth_element(v.begin(), v.begin() + nth, v.end(), c); },
            verify_nth, verify_nth, runs, warmup);
    }
    std::printf("\n");
}

void bench_metric_matrix() {
    const std::vector<DataType> shapes = all_shapes();
    std::mt19937 rng(20260101);
    std::vector<std::vector<int>> keys;
    keys.reserve(shapes.size());
    for (DataType s : shapes) keys.push_back(generate_data(s, METRIC_N, rng));

    const int runs = 2;
    const int warmup = 1;

    std::printf("==================== 完整矩阵：4 种值类型 × 3 种比较器 ====================\n");
    std::printf("每个组合都跑 11 种形态 × 5 个核心接口；比较次数在强制比较路径下统计\n");
    std::printf("自定义比较器：数值按末位、字符串按末位字符（制造大量等价元素）\n\n");

    run_metric_combo<int>("int", "std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_metric_combo<int>("int", "std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_metric_combo<int>("int", "自定义(末位)", shapes, keys, KeyLess<int>{}, runs, warmup);

    run_metric_combo<long long>("long long", "std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_metric_combo<long long>("long long", "std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_metric_combo<long long>("long long", "自定义(末位)", shapes, keys, KeyLess<long long>{}, runs, warmup);

    run_metric_combo<double>("double", "std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_metric_combo<double>("double", "std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_metric_combo<double>("double", "自定义(末位)", shapes, keys, KeyLess<double>{}, runs, warmup);

    run_metric_combo<std::string>("std::string", "std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_metric_combo<std::string>("std::string", "std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_metric_combo<std::string>("std::string", "自定义(末位字符)", shapes, keys, KeyLess<std::string>{}, runs, warmup);
}

// ---------- 分组 5b：并行接口的类型 / 比较器矩阵 ----------
// 与不稳定的类型矩阵同口径：11 种形态 × 7 种类型/比较器，同时给出并行与串行参照。
template <typename T, typename Comp>
void run_parallel_type_combo(const char* label,
                             const std::vector<DataType>& shapes,
                             const std::vector<std::vector<int>>& keys_by_shape,
                             Comp comp, int runs, int warmup) {
    for (size_t s = 0; s < shapes.size(); ++s) {
        std::vector<T> data = make_typed<T>(keys_by_shape[s]);

        auto f_par  = [comp](std::vector<T>& v) { aces::parallel_sort(v.begin(), v.end(), comp); };
        auto f_pst  = [comp](std::vector<T>& v) { aces::parallel_stable_sort(v.begin(), v.end(), comp); };
        auto f_ser  = [comp](std::vector<T>& v) { aces::sort(v.begin(), v.end(), comp); };
        auto f_sser = [comp](std::vector<T>& v) { aces::stable_sort(v.begin(), v.end(), comp); };

        auto check_sort = [comp](const std::vector<T>& v) {
            if constexpr (std::is_same<T, Record>::value) {
                (void)comp;
                return CheckRecordByKey(v);
            } else {
                return std::is_sorted(v.begin(), v.end(), comp);
            }
        };
        auto check_stable = [comp](const std::vector<T>& v) {
            if constexpr (std::is_same<T, Record>::value) {
                (void)comp;
                return CheckRecordStable(v);
            } else {
                return std::is_sorted(v.begin(), v.end(), comp);
            }
        };

        verify_typed(data, f_par,  check_sort,   "ACES parallel_sort");
        verify_typed(data, f_pst,  check_stable, "ACES parallel_stable_sort");
        verify_typed(data, f_ser,  check_sort,   "ACES sort");
        verify_typed(data, f_sser, check_stable, "ACES stable_sort");

        double tp  = measure_typed_us(data, f_par,  runs, warmup);
        double tps = measure_typed_us(data, f_pst,  runs, warmup);
        double ts  = measure_typed_us(data, f_ser,  runs, warmup);
        double tss = measure_typed_us(data, f_sser, runs, warmup);

        printf("%-24s %-20s %11s %11s %11s %11s\n",
               label, get_type_name(shapes[s]),
               us_text(tp).c_str(), us_text(tps).c_str(),
               us_text(ts).c_str(), us_text(tss).c_str());
    }
}

void bench_parallel_types(int n) {
    const std::vector<DataType> shapes = all_shapes();
    std::mt19937 rng(4321);
    std::vector<std::vector<int>> keys;
    keys.reserve(shapes.size());
    for (DataType s : shapes) keys.push_back(generate_data(s, n, rng));

    const int runs = 2;
    const int warmup = 1;

    printf("[parallel 类型与比较器] N=%d —— 并行接口在不同值类型 / 比较器下\n", n);
    printf("%-24s %-20s %11s %11s %11s %11s\n",
           "类型 / 比较器", "场景", "par sort", "par stable", "ser sort", "ser stable");
    printf("------------------------------------------------------------------------------------------\n");

    run_parallel_type_combo<int>("int / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_parallel_type_combo<long long>("long long / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_parallel_type_combo<double>("double / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_parallel_type_combo<std::string>("std::string / std::less<>", shapes, keys, std::less<>{}, runs, warmup);
    run_parallel_type_combo<Record>("Record / 按 key 比较", shapes, keys,
                                    [](const Record& a, const Record& b) { return a.key < b.key; },
                                    runs, warmup);
    run_parallel_type_combo<int>("int / std::greater<>", shapes, keys, std::greater<>{}, runs, warmup);
    run_parallel_type_combo<int>("int / 按低 8 位比较", shapes, keys,
                                 [](int a, int b) { return (a & 0xFF) < (b & 0xFF); },
                                 runs, warmup);
    printf("\n");
}

// ---------- 分组 2d：stable_sort_inplace 的缓冲预算路线 ----------
// 0 字节 = 纯旋转（零分配）、4 KB / 64 KB(默认) = 小缓冲归并、整个数组 = 一次性归并。
inline std::string bytes_text(std::size_t b) {
    char buf[32];
    if (b == 0) return "0(纯旋转)";
    if (b >= (std::size_t(1) << 20)) {
        std::snprintf(buf, sizeof buf, "%.1f MB", double(b) / 1048576.0);
    } else if (b >= 1024) {
        std::snprintf(buf, sizeof buf, "%zu KB", b / 1024);
    } else {
        std::snprintf(buf, sizeof buf, "%zu B", b);
    }
    return buf;
}

void bench_inplace_buffers() {
    const int n = 300000;
    const std::vector<DataType> shapes = {
        DataType::RANDOM, DataType::ALMOST_SORTED, DataType::MANY_DUP,
        DataType::PIPE_ORGAN, DataType::SORTED
    };
    const std::vector<std::size_t> budgets = {
        0, 4096, 65536, static_cast<std::size_t>(n) * sizeof(int)
    };
    std::mt19937 rng(2468);
    const int runs = 2;
    const int warmup = 1;

    printf("[stable_sort_inplace 缓冲预算] N=%d —— 0(纯旋转) / 4 KB / 64 KB(默认) / 整个数组\n", n);
    printf("%-22s %12s %11s %11s %9s\n", "TestCase", "缓冲", "ACES", "std", "vs std");
    printf("-----------------------------------------------------------------------\n");

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);

        auto f_std = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };
        verify(data, f_std, make_sorted_check(data), "std::stable_sort");
        double t_std = measure_us(data, f_std, runs, warmup);

        for (std::size_t bytes : budgets) {
            auto f = [bytes](std::vector<int>& v) {
                aces::stable_sort_inplace(v.begin(), v.end(), bytes);
            };
            verify(data, f, make_sorted_check(data), "ACES stable_sort_inplace");
            double t = measure_us(data, f, runs, warmup);
            printf("%-22s %12s %11s %11s %8s\n",
                   get_type_name(type), bytes_text(bytes).c_str(),
                   us_text(t).c_str(), us_text(t_std).c_str(),
                   ratio_text(t_std, t).c_str());
        }
    }
    printf("\n");
}

// ---------- 分组 3b / 4b：partial_sort 与 nth_element 的参数扫描 ----------
// partial_sort 的 k 从 1 到 n/2，nth_element 的位置从 0 到 n-1：
// 覆盖「小顶堆筛选」与「快速选择 + 前缀排序」的各个区间。
void bench_selection_sweep() {
    const int n = 1000000;
    const std::vector<DataType> shapes = {
        DataType::RANDOM, DataType::ALMOST_SORTED, DataType::MANY_DUP,
        DataType::PIPE_ORGAN, DataType::SORTED
    };
    const std::vector<int> ks = {1, n / 1000, n / 100, n / 2};
    const std::vector<int> positions = {0, n / 4, n / 2, 3 * n / 4, n - 1};
    std::mt19937 rng(9753);
    const int runs = 2;
    const int warmup = 1;

    printf("[partial_sort k 扫描] N=%d —— k = 1 / 0.1%% / 1%% / 50%%\n", n);
    printf("%-22s %10s %11s %11s %9s\n", "TestCase", "k", "ACES", "std", "vs std");
    printf("-----------------------------------------------------------------\n");

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);
        std::vector<int> reference = data;
        std::sort(reference.begin(), reference.end());

        for (int k : ks) {
            auto check_partial = [k, &reference](std::vector<int>& v) {
                return CheckPartialSorted(v, k, reference);
            };
            auto f_aces = [k](std::vector<int>& v) { aces::partial_sort(v.begin(), v.begin() + k, v.end()); };
            auto f_std  = [k](std::vector<int>& v) { std::partial_sort(v.begin(), v.begin() + k, v.end()); };

            verify(data, f_aces, check_partial, "ACES partial_sort");
            verify(data, f_std,  check_partial, "std::partial_sort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);
            printf("%-22s %10d %11s %11s %8s\n",
                   get_type_name(type), k,
                   us_text(t_aces).c_str(), us_text(t_std).c_str(),
                   ratio_text(t_std, t_aces).c_str());
        }
    }
    printf("\n");

    printf("[nth_element 位置扫描] N=%d —— 0 / n/4 / n/2 / 3n/4 / n-1\n", n);
    printf("%-22s %10s %11s %11s %9s\n", "TestCase", "nth", "ACES", "std", "vs std");
    printf("-----------------------------------------------------------------\n");

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);
        std::vector<int> reference = data;
        std::sort(reference.begin(), reference.end());

        for (int pos : positions) {
            auto check_nth = [pos, &reference](std::vector<int>& v) {
                return CheckNthElement(v, pos, reference);
            };
            auto f_aces = [pos](std::vector<int>& v) { aces::nth_element(v.begin(), v.begin() + pos, v.end()); };
            auto f_std  = [pos](std::vector<int>& v) { std::nth_element(v.begin(), v.begin() + pos, v.end()); };

            verify(data, f_aces, check_nth, "ACES nth_element");
            verify(data, f_std,  check_nth, "std::nth_element");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);
            printf("%-22s %10d %11s %11s %8s\n",
                   get_type_name(type), pos,
                   us_text(t_aces).c_str(), us_text(t_std).c_str(),
                   ratio_text(t_std, t_aces).c_str());
        }
    }
    printf("\n");
}

// ---------- 分组 6b：内部路线对比（基数 vs 比较） ----------
// stable_sort 在「整型 + 默认 std::less」下走基数排序，换成等价 lambda 即强制比较路径；
// ACES sort 本身没有基数路线，两列作为阴性对照（应当基本相等）。
void bench_route_compare() {
    const int n = 1000000;
    const std::vector<DataType> shapes = all_shapes();
    std::mt19937 rng(1357);
    const int runs = 2;
    const int warmup = 1;

    printf("[路线] 默认 std::less vs 等价自定义比较器（stable_sort 基数路径 N=%d）\n", n);
    printf("%-22s %11s %11s %9s %12s %12s %9s\n",
           "TestCase", "sort默认", "sort比较", "倍率", "stable默认", "stable比较", "倍率");
    printf("----------------------------------------------------------------------------------------------\n");

    auto custom_less = [](int a, int b) { return a < b; };

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);

        auto f_sort_radix   = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };
        auto f_sort_compare = [custom_less](std::vector<int>& v) { aces::sort(v.begin(), v.end(), custom_less); };
        auto f_stable_radix   = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };
        auto f_stable_compare = [custom_less](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end(), custom_less); };

        verify(data, f_sort_radix,      make_sorted_check(data), "ACES sort（基数）");
        verify(data, f_sort_compare,    make_sorted_check(data), "ACES sort（比较路径）");
        verify(data, f_stable_radix,    make_sorted_check(data), "ACES stable_sort（基数）");
        verify(data, f_stable_compare,  make_sorted_check(data), "ACES stable_sort（比较路径）");

        double t1 = measure_us(data, f_sort_radix,      runs, warmup);
        double t2 = measure_us(data, f_sort_compare,    runs, warmup);
        double t3 = measure_us(data, f_stable_radix,    runs, warmup);
        double t4 = measure_us(data, f_stable_compare,  runs, warmup);

        printf("%-22s %11s %11s %8s %12s %12s %8s\n",
               get_type_name(type),
               us_text(t1).c_str(), us_text(t2).c_str(), ratio_text(t2, t1).c_str(),
               us_text(t3).c_str(), us_text(t4).c_str(), ratio_text(t4, t3).c_str());
    }
    printf("\n");
}

// ---------- 分组 2e：并行线程伸缩 ----------
// 线程数 1/2/4/8 下同一份数据的耗时，1 线程即串行回落的基准点。
void bench_thread_scaling() {
    const int n = 1000000;
    const std::vector<DataType> shapes = all_shapes();
    const std::vector<std::size_t> thread_counts = {1, 2, 4, 8};
    std::mt19937 rng(8642);
    const int runs = 2;
    const int warmup = 1;

    printf("[线程伸缩] N=%d —— parallel_sort 在 1/2/4/8 线程下\n", n);
    printf("%-22s %11s %11s %11s %11s %12s\n",
           "TestCase", "1线程", "2线程", "4线程", "8线程", "8/1");
    printf("----------------------------------------------------------------------------\n");

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);
        std::vector<int> expect = data;
        std::sort(expect.begin(), expect.end());

        double t1 = 0.0;
        double t8 = 0.0;
        std::string cells[4];
        for (size_t i = 0; i < thread_counts.size(); ++i) {
            std::size_t th = thread_counts[i];
            auto f = [th](std::vector<int>& v) {
                aces::parallel_sort(v.begin(), v.end(), std::less<>{}, th);
            };
            std::vector<int> check = data;
            f(check);
            if (check != expect) printf("  !! parallel_sort 结果错误（线程=%zu）\n", th);
            double t = measure_us(data, f, runs, warmup);
            if (th == 1) t1 = t;
            if (th == 8) t8 = t;
            cells[i] = us_text(t);
        }
        printf("%-22s %11s %11s %11s %11s %12s\n",
               get_type_name(type), cells[0].c_str(), cells[1].c_str(),
               cells[2].c_str(), cells[3].c_str(), ratio_text(t1, t8).c_str());
    }
    printf("\n");

    printf("[线程伸缩] N=%d —— parallel_stable_sort 在 1/2/4/8 线程下\n", n);
    printf("%-22s %11s %11s %11s %11s %12s\n",
           "TestCase", "1线程", "2线程", "4线程", "8线程", "8/1");
    printf("----------------------------------------------------------------------------\n");

    for (DataType type : shapes) {
        auto data = generate_data(type, n, rng);
        std::vector<int> expect = data;
        std::sort(expect.begin(), expect.end());

        double t1 = 0.0;
        double t8 = 0.0;
        std::string cells[4];
        for (size_t i = 0; i < thread_counts.size(); ++i) {
            std::size_t th = thread_counts[i];
            auto f = [th](std::vector<int>& v) {
                aces::parallel_stable_sort(v.begin(), v.end(), std::less<>{}, th);
            };
            std::vector<int> check = data;
            f(check);
            if (check != expect) printf("  !! parallel_stable_sort 结果错误（线程=%zu）\n", th);
            double t = measure_us(data, f, runs, warmup);
            if (th == 1) t1 = t;
            if (th == 8) t8 = t;
            cells[i] = us_text(t);
        }
        printf("%-22s %11s %11s %11s %11s %12s\n",
               get_type_name(type), cells[0].c_str(), cells[1].c_str(),
               cells[2].c_str(), cells[3].c_str(), ratio_text(t1, t8).c_str());
    }
    printf("\n");
}

// ---------- 分组 6：antiqsort 对抗性输入 ----------
// 对手按比较现场定值，因此数据本身没有意义，规模取 2 万（足够体现 O(n²) vs O(n log n)）。
// 关键看两点：朴素快排（对照）必须显著退化，证明对手有效；ACES 必须保持 O(n log n) 且结果正确。
void bench_antiqsort() {
    const int n = 20000;

    std::vector<int> handles(n);
    std::iota(handles.begin(), handles.end(), 0);

    printf("[antiqsort] 对抗性比较序列（McIlroy 对手）—— n=%d\n", n);
    printf("参考量级：n·log2(n) ≈ %.0f｜n²/2 ≈ %.0f\n", n * std::log2((double)n), 0.5 * n * n);
    printf("%-34s %12s %15s %8s\n", "算法", "耗时(us)", "比较次数", "校验");
    printf("---------------------------------------------------------------------------\n");

    // 对照：无坏划分检测的朴素快排，只跑一次（O(n²) 很慢）
    {
        std::vector<int> v = handles;
        AntiQsortAdversary adv(n);
        auto t0 = Clock::now();
        naive_qsort::sort(v.data(), n, std::ref(adv));
        auto t1 = Clock::now();
        double us = std::chrono::duration<double, std::micro>(t1 - t0).count();
        bool ok = CheckAdversaryOrder(v, adv);
        printf("%-34s %12s %15lld %8s\n", "naive_qsort（无防护，对照）", us_text(us).c_str(),
               adv.comparisons(), ok ? "OK" : "!! 错误");
    }

    auto bench_algo = [&](const char* label, auto algo) {
        double best = 1e18;
        long long comparisons = 0;
        bool ok = true;
        for (int r = 0; r < 3; ++r) {
            std::vector<int> v = handles;
            AntiQsortAdversary adv(n);      // 每轮重置对手状态
            auto t0 = Clock::now();
            algo(v, adv);
            auto t1 = Clock::now();
            best = std::min(best, std::chrono::duration<double, std::micro>(t1 - t0).count());
            comparisons = adv.comparisons();
            if (!CheckAdversaryOrder(v, adv)) ok = false;
        }
        printf("%-34s %12s %15lld %8s\n", label, us_text(best).c_str(), comparisons,
               ok ? "OK" : "!! 错误");
    };

    bench_algo("ACES sort", [](std::vector<int>& v, AntiQsortAdversary& a) {
        aces::sort(v.begin(), v.end(), std::ref(a));
    });
    bench_algo("std::sort", [](std::vector<int>& v, AntiQsortAdversary& a) {
        std::sort(v.begin(), v.end(), std::ref(a));
    });
    bench_algo("ACES stable_sort", [](std::vector<int>& v, AntiQsortAdversary& a) {
        aces::stable_sort(v.begin(), v.end(), std::ref(a));
    });
    bench_algo("std::stable_sort", [](std::vector<int>& v, AntiQsortAdversary& a) {
        std::stable_sort(v.begin(), v.end(), std::ref(a));
    });
    printf("\n");
}

// 发行版编译（-DACES_PAUSE_ON_EXIT）：在资源管理器里双击运行时窗口会立即关闭，
// 这里等待一次按键再退出。常规构建不定义该宏，行为不变。
#if defined(_WIN32) && defined(ACES_PAUSE_ON_EXIT)
static void wait_before_exit() {
    printf("\n按任意键退出...");
    fflush(stdout);
    _getch();
}
#else
static void wait_before_exit() {}
#endif

int main(int argc, char** argv) {
    #ifdef _WIN32
        SetConsoleOutputCP(65001);
        SetConsoleCP(65001);
    #endif

    bool special_mode = (argc > 1 && std::string(argv[1]) == "-DSPECIAL");

    printf("==================================================\n");
    printf("ACES v%s - Almost-sorted optimization (run routing + ping-pong merge + adaptive pdqsort)\n",
           ACES_VERSION_STRING);
    printf("==================================================\n\n");

    std::mt19937 rng(42);

    std::vector<DataType> test_cases = {
        DataType::RANDOM, DataType::SORTED, DataType::ALMOST_SORTED,
        DataType::HIGHLY_SORTED, DataType::REVERSED,
        DataType::MANY_DUP, DataType::FEW_DUP,
        DataType::SAWTOOTH, DataType::PIPE_ORGAN,
        DataType::PERTURB_PO_01, DataType::PERTURB_PO_1
    };

    std::vector<int> sizes;
    if (special_mode) {
        sizes = {10000000};
    } else {
        sizes = {10000, 50000, 100000, 500000, 1000000, 10000000};
    }

    const int warmup = 2;
    const int runs = 3;

    for (int n : sizes) {
        // partial_sort 取前 k 小，k 随规模缩放但不小于 10
        int k = std::max(10, n / 1000);
        int nth = n / 2;

        printf("----- N=%d -----\n", n);
        printf("单位：微秒(us)｜取 %d 次运行的中位数｜数据拷贝不计入计时\n\n", runs);

        // ==================== 1. sort：四种不稳定算法横向对比 ====================
        printf("[sort] 不稳定全排序 —— ACES / std::sort / pdqsort / timsort\n");
        printf("%-22s %11s %11s %11s %11s %9s %9s\n",
               "TestCase", "ACES", "std::sort", "pdqsort", "timsort", "vs std", "vs pdq");
        printf("------------------------------------------------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            auto f_aces = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };
            auto f_std  = [](std::vector<int>& v) { std::sort(v.begin(), v.end()); };
            auto f_pdq  = [](std::vector<int>& v) { pdqsort_ref::sort(v.begin(), v.end(), std::less<int>{}); };
            auto f_tim  = [](std::vector<int>& v) { timsort_ref::sort(v.begin(), v.end(), std::less<int>{}); };

            verify(data, f_aces, make_sorted_check(data), "ACES sort");
            verify(data, f_std,  make_sorted_check(data), "std::sort");
            verify(data, f_pdq,  make_sorted_check(data), "pdqsort");
            verify(data, f_tim,  make_sorted_check(data), "timsort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);
            double t_pdq  = measure_us(data, f_pdq,  runs, warmup);
            double t_tim  = measure_us(data, f_tim,  runs, warmup);

            printf("%-22s %11s %11s %11s %11s %8s %8s\n",
                   get_type_name(type),
                   us_text(t_aces).c_str(), us_text(t_std).c_str(),
                   us_text(t_pdq).c_str(), us_text(t_tim).c_str(),
                   ratio_text(t_std, t_aces).c_str(), ratio_text(t_pdq, t_aces).c_str());
        }
        printf("\n");

        // ==================== 2. stable_sort：稳定全排序对比 ====================
        // timsort 同为稳定排序，作为「同类型对照」比 std::stable_sort 更能反映实现差异
        printf("[stable_sort] 稳定全排序 —— ACES / std::stable_sort / timsort\n");
        printf("%-22s %11s %11s %11s %9s %9s\n",
               "TestCase", "ACES", "std", "timsort", "vs std", "vs tim");
        printf("-------------------------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            auto f_aces = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };
            auto f_std  = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };
            auto f_tim  = [](std::vector<int>& v) { timsort_ref::sort(v.begin(), v.end(), std::less<int>{}); };

            verify(data, f_aces, make_sorted_check(data), "ACES stable_sort");
            verify(data, f_std,  make_sorted_check(data), "std::stable_sort");
            verify(data, f_tim,  make_sorted_check(data), "timsort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);
            double t_tim  = measure_us(data, f_tim,  runs, warmup);

            printf("%-22s %11s %11s %11s %8s %8s\n",
                   get_type_name(type),
                   us_text(t_aces).c_str(), us_text(t_std).c_str(), us_text(t_tim).c_str(),
                   ratio_text(t_std, t_aces).c_str(), ratio_text(t_tim, t_aces).c_str());
        }
        printf("\n");

        // ==================== 2b. stable_sort_inplace：小缓冲原地稳定排序 ====================
        // 默认只用一块 ≤ 64 KB 的缓冲，缓冲装不下较小的一侧时对半旋转递归。
        // 对照组 std::stable_sort 会申请 O(n) 缓冲，因此这里反映「少用内存」的代价。
        printf("[stable_sort_inplace] 原地稳定排序（默认 64 KB 小缓冲）—— ACES / std::stable_sort\n");
        printf("%-22s %11s %11s %9s\n", "TestCase", "ACES", "std", "vs std");
        printf("---------------------------------------------------------------\n");

        {
            // 原地版仍需额外移动，大规模缩减重复次数
            int ip_runs = (n > 1000000) ? 1 : runs;
            int ip_warmup = (n > 1000000) ? 0 : 1;

            for (DataType type : test_cases) {
                auto data = generate_data(type, n, rng);

                auto f_ip  = [](std::vector<int>& v) { aces::stable_sort_inplace(v.begin(), v.end()); };
                auto f_std = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };

                verify(data, f_ip,  make_sorted_check(data), "ACES stable_sort_inplace");
                verify(data, f_std, make_sorted_check(data), "std::stable_sort");

                double t_ip  = measure_us(data, f_ip,  ip_runs, ip_warmup);
                double t_std = measure_us(data, f_std, runs, warmup);

                printf("%-22s %11s %11s %8s\n",
                       get_type_name(type), us_text(t_ip).c_str(), us_text(t_std).c_str(),
                       ratio_text(t_std, t_ip).c_str());
            }
        }
        printf("\n");

        // ==================== 2c. parallel：并行 vs 并行 ====================
        // 并行接口应当与并行实现比较。参考实现优先用 GCC 的 GNU parallel mode
        // （__gnu_parallel::sort / stable_sort，需 -fopenmp）；没有时退回
        // reference_sorts.h 中的分块并行归并（各线程排好分块 + 串行归并）。
        // 倍率 = 参考并行耗时 / ACES 并行耗时，>1 表示 ACES 更快。
        {
            unsigned hw = std::thread::hardware_concurrency();
            std::size_t threads = hw ? hw : 1;

#if defined(ACES_HAVE_GNU_PARALLEL)
            omp_set_num_threads(static_cast<int>(threads));
            const char* ref_name = "GNU并行";
#else
            const char* ref_name = "参考并行";
#endif

            auto ref_sort = [threads](std::vector<int>& v) {
#if defined(ACES_HAVE_GNU_PARALLEL)
                (void)threads;
                __gnu_parallel::sort(v.begin(), v.end());
#else
                parallel_ref::sort(v, std::less<int>{}, static_cast<int>(threads));
#endif
            };
            auto ref_stable_sort = [threads](std::vector<int>& v) {
#if defined(ACES_HAVE_GNU_PARALLEL)
                (void)threads;
                __gnu_parallel::stable_sort(v.begin(), v.end());
#else
                parallel_ref::stable_sort(v, std::less<int>{}, static_cast<int>(threads));
#endif
            };

            printf("[parallel_sort] 不稳定多线程（%zu 线程）—— ACES / %s\n",
                   threads, ref_name);
            printf("%-22s %11s %11s %9s %11s\n",
                   "TestCase", "ACES并行", "参考并行", "vs 参考", "ACES串行");
            printf("--------------------------------------------------------------------------\n");

            for (DataType type : test_cases) {
                auto data = generate_data(type, n, rng);

                auto f_par = [threads](std::vector<int>& v) {
                    aces::parallel_sort(v.begin(), v.end(), std::less<>{}, threads);
                };
                auto f_ser = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };

                verify(data, f_par, make_sorted_check(data), "ACES parallel_sort");
                verify(data, ref_sort, make_sorted_check(data), "参考 parallel sort");
                verify(data, f_ser, make_sorted_check(data), "ACES sort");

                double t_par = measure_us(data, f_par, runs, warmup);
                double t_ref = measure_us(data, ref_sort, runs, warmup);
                double t_ser = measure_us(data, f_ser, runs, warmup);

                printf("%-22s %11s %11s %8s %11s\n",
                       get_type_name(type), us_text(t_par).c_str(),
                       us_text(t_ref).c_str(), ratio_text(t_ref, t_par).c_str(),
                       us_text(t_ser).c_str());
            }
            printf("\n");

            printf("[parallel_stable_sort] 稳定多线程（%zu 线程）—— ACES / %s\n",
                   threads, ref_name);
            printf("%-22s %11s %11s %9s %11s\n",
                   "TestCase", "ACES并行", "参考并行", "vs 参考", "ACES串行");
            printf("--------------------------------------------------------------------------\n");

            for (DataType type : test_cases) {
                auto data = generate_data(type, n, rng);

                auto f_par = [threads](std::vector<int>& v) {
                    aces::parallel_stable_sort(v.begin(), v.end(), std::less<>{}, threads);
                };
                auto f_ser = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };

                verify(data, f_par, make_sorted_check(data), "ACES parallel_stable_sort");
                verify(data, ref_stable_sort, make_sorted_check(data), "参考 parallel stable sort");
                verify(data, f_ser, make_sorted_check(data), "ACES stable_sort");

                double t_par = measure_us(data, f_par, runs, warmup);
                double t_ref = measure_us(data, ref_stable_sort, runs, warmup);
                double t_ser = measure_us(data, f_ser, runs, warmup);

                printf("%-22s %11s %11s %8s %11s\n",
                       get_type_name(type), us_text(t_par).c_str(),
                       us_text(t_ref).c_str(), ratio_text(t_ref, t_par).c_str(),
                       us_text(t_ser).c_str());
            }
            printf("\n");
        }

        // ==================== 3. partial_sort：前 k 小 ====================
        printf("[partial_sort] 取出前 %d 小并排序 —— ACES / std::partial_sort\n", k);
        printf("%-22s %11s %11s %9s\n", "TestCase", "ACES", "std", "vs std");
        printf("-----------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            std::vector<int> reference = data;          // 全排序参考值，计时之外计算
            std::sort(reference.begin(), reference.end());

            auto f_aces = [k](std::vector<int>& v) { aces::partial_sort(v.begin(), v.begin() + k, v.end()); };
            auto f_std  = [k](std::vector<int>& v) { std::partial_sort(v.begin(), v.begin() + k, v.end()); };

            auto check_partial = [k, &reference](std::vector<int>& v) {
                return CheckPartialSorted(v, k, reference);
            };
            verify(data, f_aces, check_partial, "ACES partial_sort");
            verify(data, f_std,  check_partial, "std::partial_sort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);

            printf("%-22s %11s %11s %8s\n",
                   get_type_name(type), us_text(t_aces).c_str(), us_text(t_std).c_str(),
                   ratio_text(t_std, t_aces).c_str());
        }
        printf("\n");

        // ==================== 4. nth_element：第 n 小 ====================
        printf("[nth_element] 定位第 %d 小 (中位数) —— ACES / std::nth_element\n", nth);
        printf("%-22s %11s %11s %9s\n", "TestCase", "ACES", "std", "vs std");
        printf("-----------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            std::vector<int> reference = data;
            std::sort(reference.begin(), reference.end());

            auto f_aces = [nth](std::vector<int>& v) { aces::nth_element(v.begin(), v.begin() + nth, v.end()); };
            auto f_std  = [nth](std::vector<int>& v) { std::nth_element(v.begin(), v.begin() + nth, v.end()); };

            auto check_nth = [nth, &reference](std::vector<int>& v) {
                return CheckNthElement(v, nth, reference);
            };
            verify(data, f_aces, check_nth, "ACES nth_element");
            verify(data, f_std,  check_nth, "std::nth_element");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);

            printf("%-22s %11s %11s %8s\n",
                   get_type_name(type), us_text(t_aces).c_str(), us_text(t_std).c_str(),
                   ratio_text(t_std, t_aces).c_str());
        }
        printf("\n");
    }

    // 附加分组与规模无关各跑一次：值类型/比较器、完整矩阵、并行类型矩阵、缓冲预算、
    // partial/nth 参数扫描、内部路线对比、线程伸缩、对抗性输入
    bench_types(100000);
    bench_metric_matrix();
    bench_parallel_types(300000);
    bench_inplace_buffers();
    bench_selection_sweep();
    bench_route_compare();
    bench_thread_scaling();
    bench_antiqsort();

    wait_before_exit();
    return 0;
}
