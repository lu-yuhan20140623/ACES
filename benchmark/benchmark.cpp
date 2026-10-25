#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif
#include "../aces.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <vector>
#include <random>
#include <cmath>
#include <functional>
#include <string>

// ==================== 平台兼容与防优化宏 ====================
#ifdef _WIN32
    #include <windows.h>
#endif

#if defined(_MSC_VER)
    #include <intrin.h>
    #pragma intrinsic(__noop)
    template <class T>
    __forceinline void DoNotOptimize(T&& val) {
        __noop(val);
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

// ==================== 参考算法：pdqsort (orlp/pdqsort 简化版) ====================
// Pattern-defeating quicksort，用于与 ACES 对比。基于 Orson Peters 的 pdqsort.h (MIT)
namespace pdqsort_ref {
constexpr int PDQ_INSERTION_THRESHOLD = 24;
constexpr int PDQ_NINTHER_THRESHOLD = 128;
constexpr int PDQ_PARTIAL_INS_LIMIT = 8;

template<class Iter, class Compare>
inline void insertion_sort(Iter begin, Iter end, Compare comp) {
    using T = typename std::iterator_traits<Iter>::value_type;
    if (begin == end) return;
    for (Iter cur = begin + 1; cur != end; ++cur) {
        Iter sift = cur, sift_1 = cur - 1;
        if (comp(*sift, *sift_1)) {
            T tmp = std::move(*sift);
            do { *sift-- = std::move(*sift_1); }
            while (sift != begin && comp(tmp, *--sift_1));
            *sift = std::move(tmp);
        }
    }
}

template<class Iter, class Compare>
inline bool partial_insertion_sort(Iter begin, Iter end, Compare comp) {
    using T = typename std::iterator_traits<Iter>::value_type;
    if (begin == end) return true;
    std::size_t limit = 0;
    for (Iter cur = begin + 1; cur != end; ++cur) {
        Iter sift = cur, sift_1 = cur - 1;
        if (comp(*sift, *sift_1)) {
            T tmp = std::move(*sift);
            do { *sift-- = std::move(*sift_1); }
            while (sift != begin && comp(tmp, *--sift_1));
            *sift = std::move(tmp);
            limit += cur - sift;
        }
        if (limit > PDQ_PARTIAL_INS_LIMIT) return false;
    }
    return true;
}

template<class Iter, class Compare>
inline void sort3(Iter a, Iter b, Iter c, Compare comp) {
    if (comp(*b, *a)) std::iter_swap(a, b);
    if (comp(*c, *b)) std::iter_swap(b, c);
    if (comp(*b, *a)) std::iter_swap(a, b);
}

template<class Iter, class Compare>
inline std::pair<Iter, bool> partition_right(Iter begin, Iter end, Compare comp) {
    using T = typename std::iterator_traits<Iter>::value_type;
    T pivot = std::move(*begin);
    Iter first = begin, last = end;
    while (comp(*++first, pivot));
    if (first - 1 == begin) while (first < last && !comp(*--last, pivot));
    else                    while (!comp(*--last, pivot));
    bool already_partitioned = first >= last;
    while (first < last) {
        std::iter_swap(first, last);
        while (comp(*++first, pivot));
        while (!comp(*--last, pivot));
    }
    Iter pivot_pos = first - 1;
    *begin = std::move(*pivot_pos);
    *pivot_pos = std::move(pivot);
    return {pivot_pos, already_partitioned};
}

template<class T>
inline int pdq_log2(T n) { int l = 0; while (n >>= 1) ++l; return l; }

template<class Iter, class Compare>
void pdqsort_loop(Iter begin, Iter end, Compare comp, int bad_allowed, bool leftmost = true) {
    while (true) {
        auto size = end - begin;
        if (size <= PDQ_INSERTION_THRESHOLD) {
            // 无论 leftmost 与否都必须完成排序：insertion_sort 自带 begin 边界保护，
            // 直接调用即可。原实现写成 if (leftmost) 会漏排非最左子区间。
            insertion_sort(begin, end, comp);
            return;
        }
        auto s2 = size / 2;
        if (size >= PDQ_NINTHER_THRESHOLD) {
            sort3(begin, begin + s2 / 2, begin + s2, comp);
            sort3(begin + s2 + 1, begin + s2 + (size - s2) / 2, end - 1, comp);
            sort3(begin + s2, begin + s2 / 2, begin + s2 + (size - s2) / 2, comp);
            std::iter_swap(begin, begin + s2);
        } else {
            sort3(begin + s2, begin, end - 1, comp);
        }

        auto [pivot_pos, already_partitioned] = partition_right(begin, end, comp);

        auto l_size = pivot_pos - begin;
        auto r_size = end - (pivot_pos + 1);
        bool bad = l_size < size / 8 || r_size < size / 8;

        if (already_partitioned && partial_insertion_sort(begin, pivot_pos, comp)
            && partial_insertion_sort(pivot_pos + 1, end, comp)) {
            return;
        }

        if (bad) {
            --bad_allowed;
            if (bad_allowed == 0) {
                std::make_heap(begin, end, comp);
                std::sort_heap(begin, end, comp);
                return;
            }
            if (l_size >= PDQ_INSERTION_THRESHOLD) {
                std::iter_swap(begin, begin + l_size / 4);
                std::iter_swap(pivot_pos - 1, pivot_pos - l_size / 6);
                if (l_size > PDQ_NINTHER_THRESHOLD)
                    std::iter_swap(begin + 1, begin + l_size / 10);
            }
            if (r_size >= PDQ_INSERTION_THRESHOLD) {
                std::iter_swap(pivot_pos + 1, pivot_pos + r_size / 4);
                std::iter_swap(end - 1, end - r_size / 6);
                if (r_size > PDQ_NINTHER_THRESHOLD)
                    std::iter_swap(end - 2, end - r_size / 10);
            }
        }

        if (l_size < r_size) {
            pdqsort_loop(begin, pivot_pos, comp, bad_allowed, leftmost);
            begin = pivot_pos + 1;
            leftmost = false;
        } else {
            pdqsort_loop(pivot_pos + 1, end, comp, bad_allowed, false);
            end = pivot_pos;
        }
    }
}

template<class Iter, class Compare>
void sort(Iter begin, Iter end, Compare comp) {
    if (begin < end) pdqsort_loop(begin, end, comp, pdq_log2(end - begin) + 1);
}
} // namespace pdqsort_ref

// ==================== 参考算法：timsort (简化版) ====================
// 基于 Tim Peters 的 timsort 设计，用于与 ACES 对比
namespace timsort_ref {
constexpr int TIM_MIN_MERGE = 32;

template<class Iter, class Compare>
int count_run(Iter begin, Iter end, Compare comp) {
    auto n = end - begin;
    if (n < 2) return n;
    int run = 2;
    // 分支判断必须与延伸条件一致：首对降序才走降序分支并 reverse。
    // 原实现把两支写反，导致近有序数据里被误判成超长升序 run 而未排序。
    if (comp(*(begin + 1), *begin)) {
        while (run < n && comp(*(begin + run), *(begin + run - 1))) ++run;
        std::reverse(begin, begin + run);
    } else {
        while (run < n && !comp(*(begin + run), *(begin + run - 1))) ++run;
    }
    return run;
}

template<class Iter, class Compare>
void binary_insertion(Iter begin, Iter end, Compare comp) {
    using T = typename std::iterator_traits<Iter>::value_type;
    for (Iter cur = begin + 1; cur != end; ++cur) {
        T val = std::move(*cur);
        Iter pos = std::lower_bound(begin, cur, val, comp);
        for (Iter p = cur; p > pos; --p) *p = std::move(*(p - 1));
        *pos = std::move(val);
    }
}

template<class Iter, class Compare>
void merge_lo(Iter first, Iter mid, Iter last,
              typename std::iterator_traits<Iter>::value_type* buf, Compare comp) {
    auto l_len = mid - first;
    std::move(first, mid, buf);
    auto l = buf, l_end = buf + l_len;
    auto r = mid;
    Iter dst = first;
    while (l < l_end && r != last) {
        if (!comp(*r, *l)) *dst++ = std::move(*l++);
        else *dst++ = std::move(*r++);
    }
    while (l < l_end) *dst++ = std::move(*l++);
}

template<class Iter, class Compare>
void sort(Iter begin, Iter end, Compare comp) {
    using T = typename std::iterator_traits<Iter>::value_type;
    auto n = end - begin;
    if (n < 2) return;

    int minrun = TIM_MIN_MERGE;
    int r = (int)n;
    while (r > 64) { r = (r >> 1) | (r & 1); minrun = r; }

    std::vector<T> buffer(n);
    std::vector<std::pair<Iter, Iter>> stack;
    stack.reserve(64);

    Iter cur = begin;
    while (cur < end) {
        int run = count_run(cur, end, comp);
        if (run < minrun) {
            auto force = std::min((ptrdiff_t)minrun, end - cur);
            binary_insertion(cur, cur + force, comp);
            run = (int)force;
        }

        stack.push_back({cur, cur + run});
        cur += run;

        while (stack.size() >= 2) {
            int sz = (int)stack.size();
            bool merged = false;

            if (sz >= 3) {
                auto& A = stack[sz-3];
                auto& B = stack[sz-2];
                auto& C = stack[sz-1];
                auto A_len = A.second - A.first;
                auto B_len = B.second - B.first;
                auto C_len = C.second - C.first;
                if (A_len <= B_len + C_len) {
                    if (A_len < C_len) {
                        merge_lo(A.first, B.first, B.second, buffer.data(), comp);
                        A.second = B.second;
                        stack.erase(stack.begin() + sz - 2);
                    } else {
                        merge_lo(B.first, C.first, C.second, buffer.data(), comp);
                        B.second = C.second;
                        stack.erase(stack.begin() + sz - 1);
                    }
                    merged = true;
                }
            }

            if (!merged && sz >= 2) {
                auto& B = stack[sz-2];
                auto& C = stack[sz-1];
                auto B_len = B.second - B.first;
                auto C_len = C.second - C.first;
                if (B_len <= C_len) {
                    merge_lo(B.first, C.first, C.second, buffer.data(), comp);
                    B.second = C.second;
                    stack.pop_back();
                    merged = true;
                }
            }

            if (!merged) break;
        }
    }

    while (stack.size() > 1) {
        int sz = (int)stack.size();
        auto& A = stack[sz-2];
        auto& B = stack[sz-1];
        merge_lo(A.first, B.first, B.second, buffer.data(), comp);
        A.second = B.second;
        stack.pop_back();
    }
}
} // namespace timsort_ref

// ==================== Benchmark 测试框架 ====================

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
// 单次操作耗时下限目标：低于该值时串行执行多份独立拷贝并取平均，
// 避免短操作落进时钟分辨率/调度抖动里被读成 0.0（小规模常见）。
constexpr double MIN_MEASURE_US = 2000.0;
constexpr size_t MAX_COPIES     = 64;

// 返回微秒。拷贝发生在计时区间之外，仅测量算法本身；取 runs 次中的最快值。
template <typename BenchFunc>
double measure_us(const std::vector<int>& original, BenchFunc func, int runs, int warmup) {
    // 预热
    {
        std::vector<int> arr = original;
        for (int i = 0; i < warmup; ++i) {
            arr = original;
            func(arr);
        }
    }

    // 第一遍：单份测量
    double single = 1e18;
    for (int i = 0; i < runs; ++i) {
        std::vector<int> arr = original;       // 拷贝不计入
        auto start = Clock::now();
        func(arr);
        DoNotOptimize(arr.data());             // O(1) 屏障，防止排序被整体优化掉
        auto end = Clock::now();
        double us = std::chrono::duration<double, std::micro>(end - start).count();
        if (us < single) single = us;
    }
    if (single >= MIN_MEASURE_US) return single;

    // 第二遍：单份过短，串行多份后取平均
    size_t copies = (single > 0.0)
                  ? (size_t)std::min<double>(MAX_COPIES, std::ceil(MIN_MEASURE_US / single))
                  : MAX_COPIES;
    if (copies < 2) copies = 2;

    double best = 1e18;
    for (int i = 0; i < runs; ++i) {
        std::vector<std::vector<int>> pool(copies, original);   // 拷贝在计时之外
        auto start = Clock::now();
        for (auto& v : pool) {
            func(v);
            DoNotOptimize(v.data());
        }
        auto end = Clock::now();
        double us = std::chrono::duration<double, std::micro>(end - start).count() / (double)copies;
        if (us < best) best = us;
    }
    return best;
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
        printf("单位：微秒(us)｜取 %d 次运行的最快值｜数据拷贝不计入计时\n\n", runs);

        // ==================== 1. sort：四种不稳定算法横向对比 ====================
        printf("[sort] 不稳定全排序 —— ACES / std::sort / pdqsort / timsort\n");
        printf("%-22s %11s %11s %11s %11s %9s\n",
               "TestCase", "ACES", "std::sort", "pdqsort", "timsort", "vs std");
        printf("-----------------------------------------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            auto f_aces = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };
            auto f_std  = [](std::vector<int>& v) { std::sort(v.begin(), v.end()); };
            auto f_pdq  = [](std::vector<int>& v) { pdqsort_ref::sort(v.begin(), v.end(), std::less<int>{}); };
            auto f_tim  = [](std::vector<int>& v) { timsort_ref::sort(v.begin(), v.end(), std::less<int>{}); };

            verify(data, f_aces, CheckSorted, "ACES sort");
            verify(data, f_std,  CheckSorted, "std::sort");
            verify(data, f_pdq,  CheckSorted, "pdqsort");
            verify(data, f_tim,  CheckSorted, "timsort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);
            double t_pdq  = measure_us(data, f_pdq,  runs, warmup);
            double t_tim  = measure_us(data, f_tim,  runs, warmup);

            printf("%-22s %11.1f %11.1f %11.1f %11.1f %8.2fx\n",
                   get_type_name(type), t_aces, t_std, t_pdq, t_tim, t_std / t_aces);
        }
        printf("\n");

        // ==================== 2. stable_sort：稳定全排序对比 ====================
        printf("[stable_sort] 稳定全排序 —— ACES / std::stable_sort\n");
        printf("%-22s %11s %11s %9s\n", "TestCase", "ACES", "std", "vs std");
        printf("-----------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            auto f_aces = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };
            auto f_std  = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };

            verify(data, f_aces, CheckSorted, "ACES stable_sort");
            verify(data, f_std,  CheckSorted, "std::stable_sort");

            double t_aces = measure_us(data, f_aces, runs, warmup);
            double t_std  = measure_us(data, f_std,  runs, warmup);

            printf("%-22s %11.1f %11.1f %8.2fx\n",
                   get_type_name(type), t_aces, t_std, t_std / t_aces);
        }
        printf("\n");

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

            printf("%-22s %11.1f %11.1f %8.2fx\n",
                   get_type_name(type), t_aces, t_std, t_std / t_aces);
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

            printf("%-22s %11.1f %11.1f %8.2fx\n",
                   get_type_name(type), t_aces, t_std, t_std / t_aces);
        }
        printf("\n");
    }

    return 0;
}
