// ACES 正确性测试：断言式，失败返回非 0。可直接交给 CTest。
//
// 编译：
//   g++ tests/test_aces.cpp -I. -o aces_tests -std=c++17 -O2
//   或使用 CMake：cmake -B build && ctest --test-dir build

#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif

#include "../aces.h"
#include "../benchmark/antiqsort.h"
#if defined(ACES_TEST_C_API)
#include "../dll/aces_dll.h"
#endif

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <iostream>
#include <limits>
#include <memory_resource>
#include <new>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
    #include <conio.h>
#endif

// 发行版编译（-DACES_PAUSE_ON_EXIT）：双击运行时等一次按键再退出
#if defined(_WIN32) && defined(ACES_PAUSE_ON_EXIT)
static void wait_before_exit() {
    std::cout << "\n按任意键退出..." << std::flush;
    _getch();
}
#else
static void wait_before_exit() {}
#endif

// ==================== 堆分配计数（用于断言原地接口零分配） ====================
// 替换全局 operator new：只计数，仍转交 malloc。operator delete 必须一并替换，
// 保证分配与释放走同一套底层实现。
// g_fail_allocs > 0 时按次数注入 std::bad_alloc（SIZE_MAX 表示此后一直失败），
// 用于验证库在内存耗尽时仍能正确排序。
// 计数必须是原子的：并行接口会在工作线程里分配缓冲，非原子自增属于数据竞争
static std::atomic<std::size_t> g_alloc_count{0};
static std::size_t g_fail_allocs = 0;
static const std::size_t FAIL_ALWAYS = (std::numeric_limits<std::size_t>::max)();

static void* alloc_or_throw(std::size_t size) {
    if (g_fail_allocs > 0) {
        if (g_fail_allocs != FAIL_ALWAYS) --g_fail_allocs;
        throw std::bad_alloc();
    }
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}

// 全局替换 new/delete 后，new 走 malloc、delete 走 free 是完全合法的一对，
// 但 GCC/Clang 的 -Wmismatched-new-delete 会把「new 配 free」当成不匹配告警，
// 在 vector 等内联的分配/释放点刷屏。这里对整个替换块局部关闭该告警。
#if defined(__GNUC__)
    #pragma GCC diagnostic push
    #pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

void* operator new(std::size_t size) {
    ++g_alloc_count;
    return alloc_or_throw(size);
}
void* operator new[](std::size_t size) {
    ++g_alloc_count;
    return alloc_or_throw(size);
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

#if defined(__GNUC__)
    #pragma GCC diagnostic pop
#endif

namespace {

int g_failed = 0;
int g_checks = 0;

void check(bool ok, const std::string& what) {
    ++g_checks;
    if (!ok) {
        ++g_failed;
        std::cout << "  [FAIL] " << what << '\n';
    }
}

template <typename T>
bool sorted(const std::vector<T>& v) {
    return std::is_sorted(v.begin(), v.end());
}

// 验证稳定排序：key 相同的元素，原下标必须递增
bool stable_sorted(const std::vector<std::pair<int, int>>& v) {
    for (size_t i = 1; i < v.size(); ++i) {
        if (v[i - 1].first > v[i].first) return false;
        if (v[i - 1].first == v[i].first && v[i - 1].second > v[i].second) return false;
    }
    return true;
}

// 按模式生成键序列：0 随机 / 1 近有序 1% / 2 重复 10 值 / 3 完全逆序 / 4 pipe organ
// / 5 锯齿 4 值 / 6 高度有序 0.1%
std::vector<int> make_shape_keys(int mode, int n, std::mt19937& rng, int domain = 1000000) {
    std::vector<int> keys(static_cast<std::size_t>(n));
    switch (mode) {
        case 0:
            for (auto& x : keys) x = static_cast<int>(rng() % static_cast<unsigned>(domain));
            break;
        case 1:
            std::iota(keys.begin(), keys.end(), 0);
            for (int k = 0; n > 1 && k < n / 100; ++k) {
                std::swap(keys[rng() % keys.size()], keys[rng() % keys.size()]);
            }
            break;
        case 2:
            for (auto& x : keys) x = static_cast<int>(rng() % 10);
            break;
        case 3:
            std::iota(keys.rbegin(), keys.rend(), 0);
            break;
        case 4:
            for (int i = 0; i < n; ++i) keys[i] = (i < n / 2) ? i : (n - 1 - i);
            break;
        case 5:
            for (int i = 0; i < n; ++i) keys[i] = i % 4;
            break;
        default:
            std::iota(keys.begin(), keys.end(), 0);
            for (int k = 0; n > 1 && k < n / 1000; ++k) {
                std::swap(keys[rng() % keys.size()], keys[rng() % keys.size()]);
            }
            break;
    }
    return keys;
}

// 元素集合不变量：std::is_permutation 在重复值密集时是 O(n²)（实测 20 万元素约 2.8 s），
// 大规模用例改用「两边各自按 comp 排序后逐位判断等价」的 O(n log n) 版本。
template <typename T, typename Comp>
bool same_multiset(const std::vector<T>& a, const std::vector<T>& b, Comp comp) {
    if (a.size() != b.size()) return false;
    std::vector<T> x = a;
    std::vector<T> y = b;
    std::sort(x.begin(), x.end(), comp);
    std::sort(y.begin(), y.end(), comp);
    for (std::size_t i = 0; i < x.size(); ++i) {
        if (comp(x[i], y[i]) || comp(y[i], x[i])) return false;
    }
    return true;
}

// 默认 less 的排列检查（要求 T 可比较；int / pair 等）
template <typename T>
bool permutation_of(const std::vector<T>& a, const std::vector<T>& b) {
    return same_multiset(a, b, std::less<>{});
}

void test_edges() {
    std::cout << "边界情况\n";

    std::vector<int> empty;
    aces::sort(empty.begin(), empty.end());
    check(empty.empty(), "空区间不崩溃");

    std::vector<int> one{42};
    aces::sort(one.begin(), one.end());
    check(one[0] == 42, "单元素");

    std::vector<int> eq(1000, 7);
    aces::sort(eq.begin(), eq.end());
    check(sorted(eq), "全部相等");

    std::vector<int> sorted_input(1000);
    std::iota(sorted_input.begin(), sorted_input.end(), 0);
    aces::sort(sorted_input.begin(), sorted_input.end());
    check(sorted(sorted_input), "已有序");

    std::vector<int> reversed(1000);
    std::iota(reversed.rbegin(), reversed.rend(), 0);
    aces::sort(reversed.begin(), reversed.end());
    check(sorted(reversed), "完全逆序");

    std::vector<int> dup{3, 1, 3, 1, 2, 2, 3, 1};
    aces::sort(dup.begin(), dup.end());
    check(sorted(dup), "重复值");

    // 代理迭代器：*it 是右值代理，入口必须回落 std 实现而不是编译失败
    {
        std::vector<bool> v{true, false, true, false, true, false, true, false};
        aces::sort(v.begin(), v.end());
        check(!v[0] && v[7], "vector<bool>：sort 回落 std 后结果正确");
        std::vector<bool> w = v;
        aces::stable_sort(w.begin(), w.end());
        check(w == v, "vector<bool>：stable_sort 结果正确");
        aces::stable_sort_inplace(w.begin(), w.end());
        check(w == v, "vector<bool>：stable_sort_inplace 结果正确");
        aces::parallel_sort(w.begin(), w.end());
        check(w == v, "vector<bool>：parallel_sort 结果正确");
        aces::nth_element(w.begin(), w.begin() + 3, w.end());
        check(!w[3], "vector<bool>：nth_element 结果正确");
    }

    // 插入排序阈值（24）附近与并行门槛以下的小规模：五个全排序接口逐一核对
    for (int n : {0, 1, 2, 3, 8, 16, 23, 24, 25, 40}) {
        std::vector<int> v(static_cast<std::size_t>(n));
        for (int i = 0; i < n; ++i) v[i] = (i * 37) % 11;
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());
        const std::string tag = " (n=" + std::to_string(n) + ")";

        std::vector<int> a = v;
        aces::sort(a.begin(), a.end());
        check(a == expect, "sort 小规模" + tag);

        std::vector<int> b = v;
        aces::stable_sort(b.begin(), b.end());
        check(b == expect, "stable_sort 小规模" + tag);

        std::vector<int> c = v;
        aces::stable_sort_inplace(c.begin(), c.end());
        check(c == expect, "stable_sort_inplace 小规模" + tag);

        std::vector<int> d = v;
        aces::parallel_sort(d.begin(), d.end());
        check(d == expect, "parallel_sort 小规模" + tag);

        std::vector<int> e = v;
        aces::parallel_stable_sort(e.begin(), e.end());
        check(e == expect, "parallel_stable_sort 小规模" + tag);
    }

    // 缓冲回收：release_buffer 之后再次排序仍正确（缓冲会按需重建）
    {
        std::vector<int> v(20000);
        for (int i = 0; i < 20000; ++i) v[i] = (i * 7919) % 20000;
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());

        aces::stable_sort(v.begin(), v.end());
        check(v == expect, "stable_sort 首次排序（建立缓冲）");
        aces::release_buffer<int>();
        v = expect;
        std::reverse(v.begin(), v.end());
        aces::stable_sort(v.begin(), v.end());
        check(v == expect, "release_buffer 后再次稳定排序仍正确");
    }
}

void test_stability() {
    std::cout << "稳定性\n";

    // 回归点：曾因 binary_insertion_sort 用 lower_bound 导致相等元素顺序反转
    std::vector<std::pair<int, int>> v;
    for (int i = 0; i < 1000; ++i) v.emplace_back(i % 10, i);

    aces::stable_sort(v.begin(), v.end(),
                      [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                          return a.first < b.first;
                      });
    check(stable_sorted(v), "stable_sort 保持相等元素相对顺序（1000 元素 / 10 组）");

    std::vector<std::string> s{"bb", "aa", "bb", "cc", "aa", "bb"};
    aces::stable_sort(s.begin(), s.end());
    check(sorted(s), "stable_sort 处理字符串");
    check(s[0] == "aa" && s[1] == "aa" && s[2] == "bb", "字符串相等元素顺序正确");
}

void test_selection() {
    std::cout << "选择类接口（partial_sort / nth_element）\n";
    std::mt19937 rng(20261210);

    auto reference = [](const std::vector<int>& v) {
        std::vector<int> e = v;
        std::sort(e.begin(), e.end());
        return e;
    };

    // 规模 × 形态 × k 的矩阵
    for (int n : {0, 1, 2, 16, 257, 3000}) {
        for (int mode = 0; mode < 5; ++mode) {
            std::vector<int> keys = make_shape_keys(mode, n, rng, 1000);
            std::vector<int> expect = reference(keys);
            const std::string tag =
                " (n=" + std::to_string(n) + ", shape=" + std::to_string(mode) + ")";

            for (int k : {0, 1, n / 2, n - 1, n}) {
                if (k < 0 || k > n) continue;
                const std::string ktag = tag + " k=" + std::to_string(k);

                std::vector<int> v = keys;
                aces::partial_sort(v.begin(), v.begin() + k, v.end());
                check(std::is_sorted(v.begin(), v.begin() + k), "partial_sort 前 k 个有序" + ktag);

                bool k_smallest = true;
                for (int i = 0; i < k && k_smallest; ++i) {
                    if (v[i] != expect[i]) k_smallest = false;
                }
                check(k_smallest, "partial_sort 取出最小的 k 个" + ktag);
                check(permutation_of(v, keys), "partial_sort 保持元素集合" + ktag);
            }

            if (n > 0) {
                const int mid = n / 2;
                std::vector<int> v = keys;
                aces::nth_element(v.begin(), v.begin() + mid, v.end());
                check(v[mid] == expect[mid], "nth_element 第 n/2 小就位" + tag);
                bool part = true;
                for (int i = 0; i < mid; ++i) {
                    if (v[i] > v[mid]) part = false;
                }
                for (int i = mid + 1; i < n; ++i) {
                    if (v[i] < v[mid]) part = false;
                }
                check(part, "nth_element 左右分区正确" + tag);
                check(permutation_of(v, keys), "nth_element 保持元素集合" + tag);
            }
        }
    }

    // 降序比较器
    {
        std::vector<int> keys = make_shape_keys(0, 2000, rng, 100000);
        std::vector<int> expect = keys;
        std::sort(expect.begin(), expect.end(), std::greater<>{});

        std::vector<int> v = keys;
        aces::partial_sort(v.begin(), v.begin() + 200, v.end(), std::greater<>{});
        check(std::is_sorted(v.begin(), v.begin() + 200, std::greater<>{}),
              "partial_sort 降序前 k 个有序");
        bool same = true;
        for (int i = 0; i < 200; ++i) {
            if (v[i] != expect[i]) same = false;
        }
        check(same, "partial_sort 降序取到最大的 k 个");

        std::vector<int> w = keys;
        aces::nth_element(w.begin(), w.begin() + 1000, w.end(), std::greater<>{});
        check(w[1000] == expect[1000], "nth_element 降序第 n/2 位正确");
    }

    // 非整型值类型
    {
        std::vector<std::string> v;
        v.reserve(800);
        for (int i = 0; i < 800; ++i) {
            v.push_back(std::string(static_cast<std::size_t>(1 + i % 4), char('a' + i % 7)));
        }
        std::vector<std::string> expect = v;
        std::sort(expect.begin(), expect.end());

        std::vector<std::string> got = v;
        aces::partial_sort(got.begin(), got.begin() + 40, got.end());
        check(std::is_sorted(got.begin(), got.begin() + 40), "partial_sort 处理 std::string 前缀有序");
        check(std::equal(got.begin(), got.begin() + 40, expect.begin()),
              "partial_sort 处理 std::string 取到最小 40 个");

        std::vector<std::string> w = v;
        aces::nth_element(w.begin(), w.begin() + 400, w.end());
        check(w[400] == expect[400], "nth_element 处理 std::string");
    }

    // 非连续区间（deque）：这两个接口只要求随机访问
    {
        std::deque<int> d(2000);
        for (auto& x : d) x = static_cast<int>(rng() % 1000);
        std::vector<int> ref(d.begin(), d.end());
        std::sort(ref.begin(), ref.end());

        aces::partial_sort(d.begin(), d.begin() + 100, d.end());
        check(std::is_sorted(d.begin(), d.begin() + 100), "partial_sort deque 前 100 有序");
        check(std::equal(d.begin(), d.begin() + 100, ref.begin()), "partial_sort deque 取到最小 100 个");

        std::deque<int> d2(d);
        std::shuffle(d2.begin(), d2.end(), rng);
        aces::nth_element(d2.begin(), d2.begin() + 1000, d2.end());
        check(d2[1000] == ref[1000], "nth_element deque 中位数就位");
    }
}

// 稳定排序的整型基数路径：覆盖负数、无符号、64 位、值域极窄
template <typename T>
void test_radix_type(const std::string& name) {
    std::mt19937 rng(20261025);
    const int n = 5000;   // 超过 STABLE_RADIX_MIN_N，确保走基数路径

    std::vector<T> v(n);
    for (auto& x : v) {
        // 用全范围随机数：T 若为有符号型必然出现负数，可检验符号位翻转是否正确
        x = static_cast<T>(static_cast<unsigned long long>(rng()) *
                           static_cast<unsigned long long>(rng()));
    }
    std::vector<T> expect = v;
    aces::stable_sort(v.begin(), v.end());
    std::sort(expect.begin(), expect.end());
    check(v == expect, "stable_sort 基数路径（" + name + "，全范围随机）");

    // 值域极窄：多趟应被跳过；同时验证相等元素密集时结果仍正确
    std::fill(v.begin(), v.end(), static_cast<T>(7));
    expect = v;
    aces::stable_sort(v.begin(), v.end());
    check(v == expect, "stable_sort 基数路径（" + name + "，全部相等）");

    // 已排好序 / 严格逆序，检验两条快路径（窄类型放不下 5000 个不同值，跳过）
    if constexpr (static_cast<long long>(std::numeric_limits<T>::max()) >= n - 1) {
        for (int i = 0; i < n; ++i) v[i] = static_cast<T>(i);
        expect = v;
        aces::stable_sort(v.begin(), v.end());
        check(v == expect, "stable_sort 基数路径（" + name + "，已升序）");

        std::reverse(v.begin(), v.end());
        aces::stable_sort(v.begin(), v.end());
        check(v == expect, "stable_sort 基数路径（" + name + "，严格逆序）");
    }
}

void test_stable_radix() {
    std::cout << "稳定排序基数路径\n";
    test_radix_type<int>("int");
    test_radix_type<long long>("long long");
    test_radix_type<unsigned int>("unsigned int");
    test_radix_type<unsigned long long>("unsigned long long");
    test_radix_type<short>("short");
    test_radix_type<signed char>("signed char");

    // 整型但带自定义比较器 → 必须回落到归并路径，且结果仍正确
    std::vector<int> v(5000);
    std::mt19937 rng(7);
    for (auto& x : v) x = static_cast<int>(rng() % 1000) - 500;
    std::vector<int> expect = v;
    aces::stable_sort(v.begin(), v.end(), std::greater<>{});
    std::sort(expect.begin(), expect.end(), std::greater<>{});
    check(v == expect, "stable_sort 自定义比较器（整型）结果正确");
}

// ==================== 对抗性输入（antiqsort） ====================
// 对手在比较现场给元素定值，构造出专门针对比较排序的最坏情况全序。
// 排序结果必须始终与对手的最终键值一致；比较次数不得退化成 O(n²)。
void test_antiqsort() {
    std::cout << "对抗性输入（antiqsort）\n";

    for (int n : {2, 3, 100, 5000}) {
        std::vector<int> handles(n);
        std::iota(handles.begin(), handles.end(), 0);
        const std::string tag = " (n=" + std::to_string(n) + ")";

        AntiQsortAdversary adv(n);
        std::vector<int> v = handles;
        aces::sort(v.begin(), v.end(), std::ref(adv));
        check(CheckAdversaryOrder(v, adv), "sort 在 antiqsort 下结果正确" + tag);

        // 上限按 n·log2(n) 的几十倍给出：只拦截平方级退化，不追求精确计数
        double limit = 30.0 * n * std::log2((double)std::max(n, 2)) + 1000.0;
        check((double)adv.comparisons() <= limit,
              "sort 在 antiqsort 下比较次数未退化" + tag + "（实际 " +
                  std::to_string(adv.comparisons()) + "，上限 " + std::to_string((long long)limit) + "）");

        AntiQsortAdversary adv2(n);
        std::vector<int> s = handles;
        aces::stable_sort(s.begin(), s.end(), std::ref(adv2));
        check(CheckAdversaryOrder(s, adv2), "stable_sort 在 antiqsort 下结果正确" + tag);
    }
}

// ==================== 值类型与比较器 ====================
struct Record {
    int key;
    int payload;   // 原下标，用于校验稳定排序

    bool operator==(const Record& o) const { return key == o.key && payload == o.payload; }
};

// 按 key 构造目标类型，各类型的构造都保持 key 的相对大小
template <typename T>
std::vector<T> build_typed(const std::vector<int>& keys) {
    std::vector<T> out(keys.size());
    for (size_t i = 0; i < keys.size(); ++i) {
        if constexpr (std::is_same<T, Record>::value) {
            out[i] = Record{keys[i], (int)i};
        } else if constexpr (std::is_same<T, std::string>::value) {
            char buf[24];
            std::snprintf(buf, sizeof(buf), "%06d", keys[i]);   // 字典序 == 数值序
            out[i] = buf;
        } else {
            out[i] = static_cast<T>(keys[i]);
        }
    }
    return out;
}

// 校验一个排序结果：必须是原输入的排列，且按 comp 有序。
// 比较器可能把不同元素判为等价（如「按低 8 位比较」），因此不能用「与 std 结果逐元素相同」
// 来判定，改用排列 + 有序两个不变量。
template <typename T, typename Comp>
void check_sorted_result(const std::vector<T>& got, const std::vector<T>& input,
                         Comp comp, const std::string& label) {
    check(std::is_sorted(got.begin(), got.end(), comp), label + " 有序");
    check(got.size() == input.size(), label + " 元素数量不变");
    if (got.size() <= 20000) {
        check(std::is_permutation(got.begin(), got.end(), input.begin()),
              label + " 是原输入的排列");
    } else {
        check(same_multiset(got, input, comp), label + " 是原输入的排列（多重集一致）");
    }
}

// 稳定结果校验：有序 + 是原输入的排列 +（Record）同键元素保持原下标顺序
template <typename T, typename Comp>
void check_stable_result(const std::vector<T>& got, const std::vector<T>& input,
                         Comp comp, const std::string& label) {
    check_sorted_result(got, input, comp, label);
    if constexpr (std::is_same<T, Record>::value) {
        bool stable = true;
        for (std::size_t i = 1; i < got.size(); ++i) {
            if (got[i].key == got[i - 1].key && got[i].payload < got[i - 1].payload) {
                stable = false;
                break;
            }
        }
        check(stable, label + " 保持同键元素相对顺序");
    }
}

template <typename T, typename Comp>
void run_type_case(const std::vector<int>& keys, Comp comp, const std::string& label) {
    std::vector<T> input = build_typed<T>(keys);

    std::vector<T> a = input;
    aces::sort(a.begin(), a.end(), comp);
    check_sorted_result(a, input, comp, label + " sort");

    std::vector<T> s = input;
    aces::stable_sort(s.begin(), s.end(), comp);
    check_sorted_result(s, input, comp, label + " stable_sort");

    if constexpr (std::is_same<T, Record>::value) {
        bool stable = true;
        for (size_t i = 1; i < s.size(); ++i) {
            if (s[i].key == s[i - 1].key && s[i].payload < s[i - 1].payload) stable = false;
        }
        check(stable, label + " stable_sort 保持同键元素相对顺序");
    }
}

void test_types_and_comparators() {
    std::cout << "值类型与比较器\n";
    std::mt19937 rng(20261026);
    const int n = 3000;

    std::vector<std::vector<int>> key_sets;
    for (int mode = 0; mode < 5; ++mode) {
        std::vector<int> keys(n);
        switch (mode) {
            case 0:  // 完全随机
                for (auto& x : keys) x = static_cast<int>(rng() % 100000);
                break;
            case 1:  // 近有序
                std::iota(keys.begin(), keys.end(), 0);
                for (int k = 0; k < n / 50; ++k) std::swap(keys[rng() % n], keys[rng() % n]);
                break;
            case 2:  // 重复值密集
                for (auto& x : keys) x = static_cast<int>(rng() % 10);
                break;
            case 3:  // 完全逆序
                std::iota(keys.rbegin(), keys.rend(), 0);
                break;
            default: // pipe organ
                for (int i = 0; i < n; ++i) keys[i] = (i < n / 2) ? i : (n - 1 - i);
                break;
        }
        key_sets.push_back(std::move(keys));
    }

    auto record_comp = [](const Record& a, const Record& b) { return a.key < b.key; };
    auto low_byte_comp = [](int a, int b) { return (a & 0xFF) < (b & 0xFF); };

    for (size_t m = 0; m < key_sets.size(); ++m) {
        const std::string shape = " shape=" + std::to_string(m);
        run_type_case<int>(key_sets[m], std::less<>{}, "int/less" + shape);
        run_type_case<long long>(key_sets[m], std::less<>{}, "long long/less" + shape);
        run_type_case<double>(key_sets[m], std::less<>{}, "double/less" + shape);
        run_type_case<std::string>(key_sets[m], std::less<>{}, "string/less" + shape);
        run_type_case<Record>(key_sets[m], record_comp, "Record/按key" + shape);
        run_type_case<int>(key_sets[m], std::greater<>{}, "int/greater" + shape);
        run_type_case<int>(key_sets[m], low_byte_comp, "int/低8位" + shape);
    }
}

// 稳定排序三条实现（基数 / run 归并 / 原地小缓冲）共用同一套「形态 × 类型」矩阵。
// 小规模时整型默认 less 走基数排序；大规模（> STABLE_RADIX_SMALL_N）有结构的数据走 run 归并。
template <typename T, typename Comp>
void run_stable_type_case(const std::vector<int>& keys, Comp comp, const std::string& label) {
    std::vector<T> input = build_typed<T>(keys);

    std::vector<T> s = input;
    aces::stable_sort(s.begin(), s.end(), comp);
    check_stable_result(s, input, comp, label + " stable_sort");

    std::vector<T> ip = input;
    aces::stable_sort_inplace(ip.begin(), ip.end(), comp);
    check_stable_result(ip, input, comp, label + " stable_sort_inplace");
}

void test_stable_matrix() {
    std::cout << "稳定排序矩阵（形态 × 类型）\n";
    std::mt19937 rng(20261208);
    auto record_comp = [](const Record& a, const Record& b) { return a.key < b.key; };
    auto low_byte_comp = [](int a, int b) { return (a & 0xFF) < (b & 0xFF); };

    for (int size : {5000, 120000}) {
        for (int mode = 0; mode < 5; ++mode) {
            const std::vector<int> keys = make_shape_keys(mode, size, rng, size < 10000 ? 1000 : 1000000);
            const std::string shape =
                " size=" + std::to_string(size) + " shape=" + std::to_string(mode);
            run_stable_type_case<int>(keys, std::less<>{}, "int/less" + shape);
            run_stable_type_case<long long>(keys, std::less<>{}, "long long/less" + shape);
            run_stable_type_case<double>(keys, std::less<>{}, "double/less" + shape);
            run_stable_type_case<std::string>(keys, std::less<>{}, "string/less" + shape);
            run_stable_type_case<Record>(keys, record_comp, "Record/按key" + shape);
            run_stable_type_case<int>(keys, std::greater<>{}, "int/greater" + shape);
            run_stable_type_case<int>(keys, low_byte_comp, "int/低8位" + shape);
        }
    }
}

// 稳定排序的各条路线：基数快路径、run 归并（galloping 开/关）、阈值两侧、降级链
void test_stable_routes() {
    std::cout << "稳定排序路线\n";
    std::mt19937 rng(20261209);

    auto expect_of = [](const std::vector<int>& v) {
        std::vector<int> e = v;
        std::sort(e.begin(), e.end());
        return e;
    };

    // 1) 基数路径的两条快路径：已升序（早退）与严格逆序（整体 reverse）
    for (int n : {5000, 400000}) {
        std::vector<int> asc(static_cast<std::size_t>(n));
        std::iota(asc.begin(), asc.end(), 0);
        std::vector<int> v = asc;
        aces::stable_sort(v.begin(), v.end());
        check(v == asc, "stable_sort 已升序直接返回 (n=" + std::to_string(n) + ")");
        v = asc;
        aces::stable_sort_inplace(v.begin(), v.end());
        check(v == asc, "stable_sort_inplace 已升序直接返回 (n=" + std::to_string(n) + ")");

        std::vector<int> desc = asc;
        std::reverse(desc.begin(), desc.end());
        v = desc;
        aces::stable_sort(v.begin(), v.end());
        check(v == asc, "stable_sort 严格逆序整体翻转 (n=" + std::to_string(n) + ")");
        v = desc;
        aces::stable_sort_inplace(v.begin(), v.end());
        check(v == asc, "stable_sort_inplace 严格逆序整体翻转 (n=" + std::to_string(n) + ")");
    }

    // 2) 跨 STABLE_RADIX_SMALL_N 阈值两侧：小规模结构化数据仍走基数，大规模改走 run 归并
    for (int n : {65535, 65536, 65537}) {
        for (int mode : {0, 1, 4}) {
            const std::vector<int> base = make_shape_keys(mode, n, rng, 1000000);
            std::vector<int> expect = expect_of(base);
            const std::string tag =
                " (n=" + std::to_string(n) + ", shape=" + std::to_string(mode) + ")";
            std::vector<int> v = base;
            aces::stable_sort(v.begin(), v.end());
            check(v == expect, "stable_sort 阈值两侧" + tag);
            v = base;
            aces::stable_sort_inplace(v.begin(), v.end());
            check(v == expect, "stable_sort_inplace 阈值两侧" + tag);
        }
    }

    // 3) 大规模七种形态：随机/近有序/高度有序/重复/逆序/pipe organ/锯齿
    {
        const int n = 400000;
        for (int mode = 0; mode < 7; ++mode) {
            const std::vector<int> base = make_shape_keys(mode, n, rng, 1000000);
            std::vector<int> expect = expect_of(base);
            const std::string tag = " (shape=" + std::to_string(mode) + ")";
            std::vector<int> v = base;
            aces::stable_sort(v.begin(), v.end());
            check(v == expect, "stable_sort 大规模" + tag);
            v = base;
            aces::stable_sort_inplace(v.begin(), v.end());
            check(v == expect, "stable_sort_inplace 大规模" + tag);
        }
    }

    // 4) 窄值域（10 个取值）：基数排序的高位趟应被整趟跳过，结果仍正确
    {
        std::vector<int> v(400000);
        for (auto& x : v) x = static_cast<int>(rng() % 10);
        std::vector<int> expect = expect_of(v);
        aces::stable_sort(v.begin(), v.end());
        check(v == expect, "stable_sort 窄值域（10 值，跳过高位趟）");
    }

    // 5) 大规模分配失败：必须降级到零分配路径，不抛异常且结果正确稳定
    {
        auto cmp_key = [](const Record& a, const Record& b) { return a.key < b.key; };
        std::vector<Record> v(200000);
        for (int i = 0; i < 200000; ++i) v[i] = Record{static_cast<int>(rng() % 500), i};
        std::vector<Record> expect = v;
        std::stable_sort(expect.begin(), expect.end(), cmp_key);

        g_fail_allocs = FAIL_ALWAYS;
        bool threw = false;
        try { aces::stable_sort(v.begin(), v.end(), cmp_key); } catch (...) { threw = true; }
        g_fail_allocs = 0;

        check(!threw, "stable_sort 大规模分配失败时不向调用方抛异常");
        check(v == expect, "stable_sort 大规模分配失败后仍稳定且正确（降级到零分配路径）");
    }

    // 6) 大规模稳定语义：近有序与重复值数据必须保持相等元素的原下标顺序
    {
        const int n = 300000;
        for (int mode : {1, 2, 4}) {
            std::vector<std::pair<int, int>> v;
            v.reserve(static_cast<std::size_t>(n));
            const std::vector<int> keys = make_shape_keys(mode, n, rng, 64);
            for (int i = 0; i < n; ++i) v.emplace_back(keys[static_cast<std::size_t>(i)], i);
            aces::stable_sort(v.begin(), v.end(),
                              [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                                  return a.first < b.first;
                              });
            check(stable_sorted(v), "stable_sort 大规模稳定 (shape=" + std::to_string(mode) + ")");
        }
    }
}

// ==================== 原地稳定排序（stable_sort_inplace） ====================
// 语义与 stable_sort 相同（稳定、结果与 std::stable_sort 逐元素一致）。
// 默认允许一块上限 64 KB 的堆缓冲（比较/移动 O(n log n)）；
// 显式传 buffer_bytes = 0 时全程零堆分配（纯旋转版，O(n log²n)）。
void test_stable_inplace() {
    std::cout << "原地稳定排序\n";

    // 边界规模：0/1/2 与分治阈值（16）附近
    for (int n : {0, 1, 2, 3, 8, 16, 17, 33, 64, 65, 100, 1000, 5000}) {
        std::mt19937 rng(20261030u + static_cast<unsigned>(n));
        std::vector<int> v(n);
        for (auto& x : v) x = static_cast<int>(rng() % 1000);
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());
        std::vector<int> got = v;
        aces::stable_sort_inplace(got.begin(), got.end());
        check(got == expect, "stable_sort_inplace 结果与 std::sort 一致 (n=" + std::to_string(n) + ")");
    }

    // 稳定性：同键元素的载荷必须保持原相对顺序；逐元素结果须与 std::stable_sort 完全相同
    auto comp_key = [](const Record& a, const Record& b) { return a.key < b.key; };
    const char* mode_name[] = {"随机", "已升序", "完全逆序", "成簇重复(4 值)",
                               "pipe organ", "近有序(2%交换)"};
    for (int mode = 0; mode < 6; ++mode) {
        const int n = 3000;
        std::mt19937 rng(20261031u + static_cast<unsigned>(mode));
        std::vector<Record> v(n);
        for (int i = 0; i < n; ++i) {
            int key = 0;
            switch (mode) {
                case 0: key = static_cast<int>(rng() % 1000); break;
                case 1: key = i; break;
                case 2: key = n - i; break;
                case 3: key = static_cast<int>(rng() % 4); break;
                case 4: key = (i < n / 2) ? i : (n - 1 - i); break;
                default: key = i; break;
            }
            v[i] = Record{key, i};
        }
        if (mode == 5) {
            for (int k = 0; k < n / 50; ++k) std::swap(v[rng() % n], v[rng() % n]);
        }

        std::vector<Record> expect = v;
        std::stable_sort(expect.begin(), expect.end(), comp_key);
        std::vector<Record> got = v;
        aces::stable_sort_inplace(got.begin(), got.end(), comp_key);
        check(got == expect, std::string("stable_sort_inplace 稳定且与 std::stable_sort 一致（") +
                                 mode_name[mode] + "）");
    }

    // 自定义比较器（降序）：稳定性同样要保持
    {
        std::mt19937 rng(20261101);
        std::vector<Record> v(2000);
        for (int i = 0; i < 2000; ++i) v[i] = Record{static_cast<int>(rng() % 50), i};
        auto desc = [](const Record& a, const Record& b) { return a.key > b.key; };
        std::vector<Record> expect = v;
        std::stable_sort(expect.begin(), expect.end(), desc);
        aces::stable_sort_inplace(v.begin(), v.end(), desc);
        check(v == expect, "stable_sort_inplace 自定义比较器（降序）稳定且结果正确");
    }

    // 非整型值类型（走不到基数排序，纯比较路径）
    {
        std::vector<std::string> s;
        for (int i = 0; i < 600; ++i) {
            s.push_back(std::string(1 + i % 3, static_cast<char>('a' + i % 5)));
        }
        std::vector<std::string> expect = s;
        std::stable_sort(expect.begin(), expect.end());
        aces::stable_sort_inplace(s.begin(), s.end());
        check(s == expect, "stable_sort_inplace 处理 std::string 结果正确");
    }

    // 零堆分配：显式传 buffer_bytes = 0，整个调用期间不得出现任何 operator new
    {
        std::mt19937 rng(777);
        std::vector<int> v(4000);
        for (auto& x : v) x = static_cast<int>(rng() % 1000);
        std::size_t before = g_alloc_count;
        aces::stable_sort_inplace(v.begin(), v.end(), std::size_t{0});
        std::size_t after = g_alloc_count;
        check(after == before, "buffer_bytes = 0 时全程零堆分配（int, n=4000）");
        check(std::is_sorted(v.begin(), v.end()), "零分配情形下结果有序");
    }
    {
        std::vector<Record> v(4000);
        for (int i = 0; i < 4000; ++i) v[i] = Record{static_cast<int>((i * 7919) % 4000), i};
        std::size_t before = g_alloc_count;
        aces::stable_sort_inplace(v.begin(), v.end(), comp_key, 0);
        std::size_t after = g_alloc_count;
        check(after == before, "buffer_bytes = 0 时全程零堆分配（Record, n=4000）");
        bool ok = true;
        for (int i = 1; i < 4000; ++i) {
            if (v[i - 1].key > v[i].key) ok = false;
            if (v[i - 1].key == v[i].key && v[i - 1].payload > v[i].payload) ok = false;
        }
        check(ok, "零分配情形下结果有序且稳定");
    }

    // 默认路径只允许申请这一块小缓冲：额外分配次数不超过 1
    {
        std::mt19937 rng(778);
        std::vector<int> v(4000);
        for (auto& x : v) x = static_cast<int>(rng() % 1000);
        std::size_t before = g_alloc_count;
        aces::stable_sort_inplace(v.begin(), v.end());
        std::size_t after = g_alloc_count;
        check(after - before <= 1, "默认路径最多只申请一块小缓冲（n=4000）");
        check(std::is_sorted(v.begin(), v.end()), "默认路径结果有序");
    }

    // 极小预算（16 字节 ⇒ 4 个 int）也要正确且稳定
    for (std::size_t bytes : {std::size_t{0}, std::size_t{16}, std::size_t{256},
                              aces::STABLE_INPLACE_BUFFER_BYTES}) {
        std::mt19937 rng(20261103u + static_cast<unsigned>(bytes));
        std::vector<Record> v(3000);
        for (int i = 0; i < 3000; ++i) v[i] = Record{static_cast<int>(rng() % 30), i};
        std::vector<Record> expect = v;
        std::stable_sort(expect.begin(), expect.end(), comp_key);
        std::vector<Record> got = v;
        aces::stable_sort_inplace(got.begin(), got.end(), comp_key, bytes);
        check(got == expect, "不同缓冲预算下稳定且与 std::stable_sort 一致 (bytes=" +
                                 std::to_string(bytes) + ")");
    }

    // 随机模糊：多种形态、多种规模
    std::mt19937 frng(20261102);
    for (int iter = 0; iter < 120; ++iter) {
        int n = static_cast<int>(frng() % 2000);
        int mode = static_cast<int>(frng() % 5);
        std::vector<int> v(n);
        switch (mode) {
            case 0: for (auto& x : v) x = static_cast<int>(frng() % 100000); break;
            case 1: std::iota(v.begin(), v.end(), 0);
                    for (int k = 0; k < n / 50; ++k) std::swap(v[frng() % n], v[frng() % n]);
                    break;
            case 2: for (auto& x : v) x = static_cast<int>(frng() % 8); break;
            case 3: std::iota(v.rbegin(), v.rend(), 0); break;
            default: for (int i = 0; i < n; ++i) v[i] = (i < n / 2) ? i : (n - 1 - i); break;
        }
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());
        std::vector<int> got = v;
        aces::stable_sort_inplace(got.begin(), got.end());
        check(got == expect, "stable_sort_inplace 模糊测试与 std::sort 一致 (iter=" +
                                 std::to_string(iter) + ", mode=" + std::to_string(mode) + ")");
    }
}

// 与 std::sort 结果逐元素比对，覆盖大量随机形态
void test_fuzz() {
    std::cout << "随机模糊测试\n";
    std::mt19937 rng(20260825);

    for (int iter = 0; iter < 300; ++iter) {
        int n = static_cast<int>(rng() % 3000);
        int mode = static_cast<int>(rng() % 5);

        std::vector<int> v(n);
        switch (mode) {
            case 0:  // 随机
                for (auto& x : v) x = static_cast<int>(rng() % 100000);
                break;
            case 1:  // 近有序
                std::iota(v.begin(), v.end(), 0);
                for (int k = 0; k < n / 50 && n > 0; ++k) {
                    std::swap(v[rng() % n], v[rng() % n]);
                }
                break;
            case 2:  // 重复值密集
                for (auto& x : v) x = static_cast<int>(rng() % 8);
                break;
            case 3:  // 完全逆序
                std::iota(v.rbegin(), v.rend(), 0);
                break;
            default: // pipe organ 形态
                for (int i = 0; i < n; ++i) v[i] = (i < n / 2) ? i : (n - 1 - i);
                break;
        }

        std::vector<int> expect = v;

        std::vector<int> a = v;
        aces::sort(a.begin(), a.end());
        std::sort(expect.begin(), expect.end());
        check(a == expect, "sort 结果与 std::sort 一致 (iter=" + std::to_string(iter) +
                               ", mode=" + std::to_string(mode) + ")");

        std::vector<int> b = v;
        aces::stable_sort(b.begin(), b.end());
        check(b == expect, "stable_sort 结果与 std::sort 一致 (iter=" + std::to_string(iter) + ")");
    }
}

// ==================== 鲁棒性：分配失败 / 抛出比较器 / 重入 / 非连续区间 ====================
// 这些是「工业级」契约里最容易静默出错的部分：内存耗尽、用户比较器抛异常、
// 比较器内再次调用排序、容器内存不连续。验证结果始终正确、异常始终传播。
void test_robustness() {
    std::cout << "鲁棒性（分配失败、抛出比较器、重入、非连续区间）\n";

    auto cmp_key = [](const Record& a, const Record& b) { return a.key < b.key; };
    std::mt19937 rng(20261105);

    // ---- 1. 注入 std::bad_alloc：库必须自己降级，不把异常抛给调用方，结果仍正确稳定 ----
    {
        std::vector<Record> v(4000);
        for (int i = 0; i < 4000; ++i) v[i] = Record{static_cast<int>(rng() % 500), i};
        std::vector<Record> expect = v;
        std::stable_sort(expect.begin(), expect.end(), cmp_key);

        std::vector<Record> a = v, b = v;
        g_fail_allocs = FAIL_ALWAYS;
        bool threw_a = false, threw_b = false;
        try { aces::stable_sort(a.begin(), a.end(), cmp_key); } catch (...) { threw_a = true; }
        try { aces::stable_sort_inplace(b.begin(), b.end(), cmp_key); } catch (...) { threw_b = true; }
        g_fail_allocs = 0;

        check(!threw_a, "stable_sort：O(n) 缓冲分配失败时不向调用方抛异常");
        check(!threw_b, "stable_sort_inplace：小缓冲分配失败时不向调用方抛异常");
        check(a == expect, "stable_sort：分配失败后结果仍正确且稳定（走 O(n) 兜底链）");
        check(b == expect, "stable_sort_inplace：分配失败后结果仍正确且稳定（走零分配兜底）");
    }
    {
        // sort 的高有序路径会申请缓冲；分配失败必须退回 pdqsort 而不是崩溃
        std::vector<int> v(4000);
        std::iota(v.begin(), v.end(), 0);
        for (int k = 0; k < 20; ++k) std::swap(v[rng() % 4000], v[rng() % 4000]);
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());

        g_fail_allocs = FAIL_ALWAYS;
        bool threw = false;
        try { aces::sort(v.begin(), v.end()); } catch (...) { threw = true; }
        g_fail_allocs = 0;

        check(!threw, "sort：缓冲分配失败时不向调用方抛异常");
        check(v == expect, "sort：缓冲分配失败后仍正确排序（退回 pdqsort）");
    }

    // ---- 2. 用户比较器抛出异常：异常原样传播，元素仍只是被重排（不丢失、不重复）----
    {
        std::vector<int> v(2000);
        for (auto& x : v) x = static_cast<int>(rng() % 1000);
        const std::vector<int> original = v;

        int budget = 400;
        auto boom = [&budget](int a, int b) {
            if (budget-- <= 0) throw std::runtime_error("comparator boom");
            return a < b;
        };
        bool threw = false;
        try { aces::sort(v.begin(), v.end(), boom); }
        catch (const std::runtime_error&) { threw = true; }

        check(threw, "sort：比较器抛出的异常传播到调用方");
        check(std::is_permutation(v.begin(), v.end(), original.begin(), original.end()),
              "sort：异常后元素集合不变（仍是原数据的排列）");
    }
    {
        std::vector<Record> v(2000);
        for (int i = 0; i < 2000; ++i) v[i] = Record{static_cast<int>(rng() % 500), i};
        const std::vector<Record> original = v;

        int budget = 600;
        auto boom = [&budget](const Record& a, const Record& b) {
            if (budget-- <= 0) throw std::runtime_error("comparator boom");
            return a.key < b.key;
        };
        bool threw = false;
        try { aces::stable_sort(v.begin(), v.end(), boom); }
        catch (const std::runtime_error&) { threw = true; }

        check(threw, "stable_sort：比较器抛出的异常传播到调用方");
        check(std::is_permutation(v.begin(), v.end(), original.begin(), original.end(),
                                  [](const Record& a, const Record& b) { return a == b; }),
              "stable_sort：异常后元素集合不变（仍是原数据的排列）");
    }

    // ---- 3. 比较器内重入 aces::sort：内层必须回落 std 实现，不得复用外层缓冲 ----
    // 外层走高有序路径（持有 n=4000 的 thread_local 缓冲），比较器在比较期间
    // 内层再排一个 6000 元素的近有序数组——若内层复用缓冲，它会被扩容，外层指针随之失效。
    {
        std::vector<int> v(4000);
        std::iota(v.begin(), v.end(), 0);
        for (int k = 0; k < 40; ++k) std::swap(v[rng() % 4000], v[rng() % 4000]);
        std::vector<int> expect = v;
        std::sort(expect.begin(), expect.end());

        std::vector<int> scratch(6000);
        std::iota(scratch.begin(), scratch.end(), 0);
        int reentries = 4;
        auto reentrant = [&](int a, int b) {
            if (reentries > 0) {
                --reentries;
                std::swap(scratch[0], scratch[5999]);   // 让内层真的需要重新排序
                aces::sort(scratch.begin(), scratch.end());
            }
            return a < b;
        };
        aces::sort(v.begin(), v.end(), reentrant);
        check(v == expect, "重入：比较器内再次调用 aces::sort 不影响外层结果");
        check(std::is_sorted(scratch.begin(), scratch.end()), "重入：内层排序自身结果正确");
    }

    // ---- 4. 非连续区间（std::deque）：入口回落 std 实现，不产生指针算术 UB ----
    {
        std::deque<int> d(3000);
        for (auto& x : d) x = static_cast<int>(rng() % 1000);
        std::deque<int> expect = d;
        std::sort(expect.begin(), expect.end());

        aces::sort(d.begin(), d.end());
        check(std::equal(d.begin(), d.end(), expect.begin()),
              "deque（非连续）sort 回落 std::sort 且结果正确");
    }
    {
        std::deque<Record> d(3000);
        for (int i = 0; i < 3000; ++i) d[i] = Record{static_cast<int>(rng() % 100), i};
        std::deque<Record> expect = d;
        std::stable_sort(expect.begin(), expect.end(), cmp_key);

        aces::stable_sort(d.begin(), d.end(), cmp_key);
        check(std::equal(d.begin(), d.end(), expect.begin(), expect.end()),
              "deque（非连续）stable_sort 回落 std::stable_sort 且结果稳定");

        std::deque<Record> d2 = d;
        aces::stable_sort_inplace(d2.begin(), d2.end(), cmp_key);
        check(std::equal(d2.begin(), d2.end(), expect.begin(), expect.end()),
              "deque（非连续）stable_sort_inplace 回落 std::stable_sort 且结果稳定");
    }
}

// 并行接口的「形态 × 类型」矩阵：不稳定与稳定两条路线都要覆盖
template <typename T, typename Comp>
void run_parallel_type_case(const std::vector<int>& keys, Comp comp, const std::string& label) {
    std::vector<T> input = build_typed<T>(keys);

    std::vector<T> a = input;
    aces::parallel_sort(a.begin(), a.end(), comp);
    check_sorted_result(a, input, comp, label + " parallel_sort");

    std::vector<T> s = input;
    aces::parallel_stable_sort(s.begin(), s.end(), comp);
    check_stable_result(s, input, comp, label + " parallel_stable_sort");
}

// ==================== 并行接口：parallel_sort / parallel_stable_sort ====================
// 覆盖：分块排序 + 归并树的正确性、稳定语义、线程数收敛、小数组串行回落、
// 非连续区间回落、分配失败降级、比较器异常从工作线程传播回调用方。
void test_parallel() {
    std::cout << "并行接口（分块排序 + 归并树）\n";

    std::mt19937 rng(20261205);
    const int n = 300000;   // 远高于 PARALLEL_MIN_SIZE，确认真走并行路径

    auto make_random = [&](int size) {
        std::vector<int> v(size);
        for (auto& x : v) x = static_cast<int>(rng() % 1000000);
        return v;
    };
    auto reference = [](const std::vector<int>& v) {
        std::vector<int> e = v;
        std::sort(e.begin(), e.end());
        return e;
    };

    // ---- 1. 不同线程数：1（串行）、2（小并行）、0（自动）结果一致 ----
    {
        std::vector<int> data = make_random(n);
        std::vector<int> expect = reference(data);
        for (std::size_t threads : {std::size_t(1), std::size_t(2), std::size_t(0)}) {
            std::vector<int> v = data;
            aces::parallel_sort(v.begin(), v.end(), std::less<>{}, threads);
            check(v == expect, "parallel_sort 随机数据（threads=" + std::to_string(threads) + "）");

            v = data;
            aces::parallel_stable_sort(v.begin(), v.end(), std::less<>{}, threads);
            check(v == expect, "parallel_stable_sort 随机数据（threads=" + std::to_string(threads) + "）");
        }
    }

    // ---- 2. 典型形态：已升序 / 严格逆序 / 近有序 1% / 大量重复 ----
    {
        std::vector<int> sorted_data(n);
        std::iota(sorted_data.begin(), sorted_data.end(), 0);

        std::vector<int> v = sorted_data;
        aces::parallel_sort(v.begin(), v.end());
        check(v == sorted_data, "parallel_sort 已升序");
        v = sorted_data;
        aces::parallel_stable_sort(v.begin(), v.end());
        check(v == sorted_data, "parallel_stable_sort 已升序");

        std::vector<int> reversed = sorted_data;
        std::reverse(reversed.begin(), reversed.end());
        v = reversed;
        aces::parallel_sort(v.begin(), v.end());
        check(v == sorted_data, "parallel_sort 完全逆序");
        v = reversed;
        aces::parallel_stable_sort(v.begin(), v.end());
        check(v == sorted_data, "parallel_stable_sort 完全逆序");

        std::vector<int> almost = sorted_data;
        for (int k = 0; k < n / 100; ++k) {
            std::swap(almost[rng() % n], almost[rng() % n]);
        }
        std::vector<int> expect = reference(almost);
        v = almost;
        aces::parallel_sort(v.begin(), v.end());
        check(v == expect, "parallel_sort 近有序（1% 交换）");
        v = almost;
        aces::parallel_stable_sort(v.begin(), v.end());
        check(v == expect, "parallel_stable_sort 近有序（1% 交换）");

        std::vector<int> dup(n);
        for (auto& x : dup) x = static_cast<int>(rng() % 10);
        expect = reference(dup);
        v = dup;
        aces::parallel_sort(v.begin(), v.end());
        check(v == expect, "parallel_sort 大量重复（10 值）");
        v = dup;
        aces::parallel_stable_sort(v.begin(), v.end());
        check(v == expect, "parallel_stable_sort 大量重复（10 值）");
    }

    // ---- 2b. pipe organ：2 个超长 run，走自然 run 列表并行归并（长 run 不被切开） ----
    {
        const int m = n / 2;
        std::vector<int> po(n);
        for (int i = 0; i < m; ++i) po[i] = i;
        for (int i = m; i < n; ++i) po[i] = n - 1 - i;
        std::vector<int> expect2 = reference(po);

        std::vector<int> v2 = po;
        aces::parallel_sort(v2.begin(), v2.end());
        check(v2 == expect2, "parallel_sort pipe organ（自然 run 并行归并）");

        v2 = po;
        aces::parallel_stable_sort(v2.begin(), v2.end());
        check(v2 == expect2, "parallel_stable_sort pipe organ（自然 run 并行归并）");

        // 两个 run 的键区间重叠且存在相等键：run1 的非降序键必须排在 run2 的同键之前
        std::vector<std::pair<int, int>> pv;
        pv.reserve(n);
        int idx = 0;
        for (int i = 0; i < m; ++i) pv.emplace_back(i / 2, idx++);          // 非降序 run1
        for (int i = 0; i < n - m; ++i) pv.emplace_back(75000 - i, idx++);  // 严格递减 run2
        aces::parallel_stable_sort(pv.begin(), pv.end(),
                                   [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
                                       return a.first < b.first;
                                   });
        check(stable_sorted(pv), "parallel_stable_sort pipe organ 形状下保持稳定（键区间重叠）");
    }

    // ---- 3. 稳定语义：key 相同的元素必须保持原下标顺序 ----
    {
        const int m = 200000;
        std::vector<std::pair<int, int>> v;
        v.reserve(m);
        for (int i = 0; i < m; ++i) v.emplace_back(static_cast<int>(rng() % 64), i);

        auto by_first = [](const std::pair<int, int>& a, const std::pair<int, int>& b) {
            return a.first < b.first;
        };
        aces::parallel_stable_sort(v.begin(), v.end(), by_first);
        check(stable_sorted(v), "parallel_stable_sort 保持相等元素相对顺序（20 万元素 / 64 组）");

        aces::parallel_sort(v.begin(), v.end(), by_first);
        bool ordered = true;
        for (int i = 1; i < m; ++i) {
            if (v[i - 1].first > v[i].first) ordered = false;
        }
        check(ordered, "parallel_sort 自定义比较器（按 first 排序）");
    }

    // ---- 4. 非整型值类型与降序比较器 ----
    {
        std::vector<std::string> v(60000);
        for (auto& s : v) s = std::to_string(rng() % 1000);
        std::vector<std::string> expect = v;
        std::sort(expect.begin(), expect.end());
        aces::parallel_sort(v.begin(), v.end());
        check(v == expect, "parallel_sort 字符串");
        aces::parallel_stable_sort(v.begin(), v.end());
        check(v == expect, "parallel_stable_sort 字符串");

        std::vector<int> w = make_random(n);
        std::vector<int> w_expect = w;
        std::sort(w_expect.begin(), w_expect.end(), std::greater<>{});
        aces::parallel_sort(w.begin(), w.end(), std::greater<>{});
        check(w == w_expect, "parallel_sort greater<>");
        w = make_random(n);
        w_expect = w;
        std::sort(w_expect.begin(), w_expect.end(), std::greater<>{});
        aces::parallel_stable_sort(w.begin(), w.end(), std::greater<>{});
        check(w == w_expect, "parallel_stable_sort greater<>");
    }

    // ---- 5. 小数组 / 线程数超过数据量：回落串行后仍正确 ----
    {
        std::vector<int> small = make_random(1000);
        std::vector<int> expect = reference(small);
        aces::parallel_sort(small.begin(), small.end());
        check(small == expect, "parallel_sort 小数组（低于并行门槛）走串行");
        aces::parallel_stable_sort(small.begin(), small.end());
        check(small == expect, "parallel_stable_sort 小数组走串行");

        std::vector<int> v = make_random(40000);
        expect = reference(v);
        aces::parallel_sort(v.begin(), v.end(), std::less<>{}, std::size_t(1000));
        check(v == expect, "parallel_sort 请求线程数远超数据量时被收敛");
    }

    // ---- 6. 非连续区间（deque）：入口回落 std 实现 ----
    {
        std::deque<int> d(20000);
        for (auto& x : d) x = static_cast<int>(rng() % 1000);
        std::deque<int> expect = d;
        std::sort(expect.begin(), expect.end());
        aces::parallel_sort(d.begin(), d.end());
        check(std::equal(d.begin(), d.end(), expect.begin()), "deque（非连续）parallel_sort 回落 std::sort");
        aces::parallel_stable_sort(d.begin(), d.end());
        check(std::equal(d.begin(), d.end(), expect.begin()), "deque（非连续）parallel_stable_sort 回落 std::stable_sort");
    }

    // ---- 7. 分配失败：并行缓冲申请不到时静默降级，不向调用方抛异常 ----
    {
        std::vector<int> v = make_random(40000);
        std::vector<int> expect = reference(v);
        g_fail_allocs = FAIL_ALWAYS;
        bool threw = false;
        try { aces::parallel_stable_sort(v.begin(), v.end()); } catch (...) { threw = true; }
        g_fail_allocs = 0;
        check(!threw, "parallel_stable_sort：缓冲分配失败时不抛异常（降级到串行原地路径）");
        check(v == expect, "parallel_stable_sort：分配失败后结果仍正确");
    }

    // ---- 8. 比较器抛异常：必须从工作线程传播回调用方，元素集合不变 ----
    {
        std::vector<int> v = make_random(200000);
        const std::vector<int> original = v;
        int budget = 20000;   // 足够让多个分块开始比较后再抛
        auto boom = [&budget](int a, int b) {
            if (budget-- <= 0) throw std::runtime_error("comparator boom");
            return a < b;
        };
        bool threw = false;
        try { aces::parallel_sort(v.begin(), v.end(), boom); }
        catch (const std::runtime_error&) { threw = true; }
        check(threw, "parallel_sort：工作线程中抛出的比较器异常传播到调用方");
        check(permutation_of(v, original), "parallel_sort：异常后元素集合不变");
    }
    {
        std::vector<int> v = make_random(200000);
        const std::vector<int> original = v;
        int budget = 20000;
        auto boom = [&budget](int a, int b) {
            if (budget-- <= 0) throw std::runtime_error("comparator boom");
            return a < b;
        };
        bool threw = false;
        try { aces::parallel_stable_sort(v.begin(), v.end(), boom); }
        catch (const std::runtime_error&) { threw = true; }
        check(threw, "parallel_stable_sort：工作线程中抛出的比较器异常传播到调用方");
        check(permutation_of(v, original), "parallel_stable_sort：异常后元素集合不变");
    }

    // ---- 9. 形态 × 类型矩阵：并行基数、分块归并、自然 run 归并三条路线都走到 ----
    {
        auto record_comp = [](const Record& a, const Record& b) { return a.key < b.key; };
        auto low_byte_comp = [](int a, int b) { return (a & 0xFF) < (b & 0xFF); };

        for (int mode = 0; mode < 5; ++mode) {
            const std::vector<int> keys = make_shape_keys(mode, n, rng, 1000000);
            const std::string shape = " shape=" + std::to_string(mode);
            run_parallel_type_case<int>(keys, std::less<>{}, "int/less" + shape);
            run_parallel_type_case<long long>(keys, std::less<>{}, "long long/less" + shape);
            run_parallel_type_case<double>(keys, std::less<>{}, "double/less" + shape);
            run_parallel_type_case<std::string>(keys, std::less<>{}, "string/less" + shape);
            run_parallel_type_case<Record>(keys, record_comp, "Record/按key" + shape);
            run_parallel_type_case<int>(keys, std::greater<>{}, "int/greater" + shape);
            run_parallel_type_case<int>(keys, low_byte_comp, "int/低8位" + shape);
        }
    }

    // ---- 10. 自然 run 路线专项：显式线程数、缓冲分配失败、比较器异常 ----
    {
        const int m = n / 2;
        std::vector<int> po(n);
        for (int i = 0; i < m; ++i) po[i] = i;
        for (int i = m; i < n; ++i) po[i] = n - 1 - i;
        const std::vector<int> expect = reference(po);

        for (std::size_t th : {std::size_t(3), std::size_t(7)}) {
            std::vector<int> v = po;
            aces::parallel_sort(v.begin(), v.end(), std::less<>{}, th);
            check(v == expect, "parallel_sort pipe organ（threads=" + std::to_string(th) + "）");
            v = po;
            aces::parallel_stable_sort(v.begin(), v.end(), std::less<>{}, th);
            check(v == expect, "parallel_stable_sort pipe organ（threads=" + std::to_string(th) + "）");
        }

        // 归并缓冲申请不到：回落串行，不向调用方抛异常
        for (int api = 0; api < 2; ++api) {
            std::vector<int> v = po;
            g_fail_allocs = FAIL_ALWAYS;
            bool threw = false;
            try {
                if (api == 0) aces::parallel_sort(v.begin(), v.end());
                else          aces::parallel_stable_sort(v.begin(), v.end());
            } catch (...) { threw = true; }
            g_fail_allocs = 0;
            check(!threw, std::string("pipe organ 分配失败不抛异常（") +
                              (api == 0 ? "parallel_sort" : "parallel_stable_sort") + "）");
            check(v == expect, std::string("pipe organ 分配失败后结果正确（") +
                                   (api == 0 ? "parallel_sort" : "parallel_stable_sort") + "）");
        }

        // 自然 run 归并过程中比较器抛异常：必须传播回调用方，元素集合不变
        {
            std::vector<int> v = po;
            const std::vector<int> original = v;
            int budget = 5000;
            auto boom = [&budget](int a, int b) {
                if (budget-- <= 0) throw std::runtime_error("comparator boom");
                return a < b;
            };
            bool threw = false;
            try { aces::parallel_stable_sort(v.begin(), v.end(), boom); }
            catch (const std::runtime_error&) { threw = true; }
            check(threw, "pipe organ：比较器异常从工作线程传播到调用方");
            check(permutation_of(v, original), "pipe organ：异常后元素集合不变");
        }
    }

    // ---- 11. 基数路线专项：缓冲分配失败时降级到串行，不抛异常 ----
    {
        std::vector<int> v = make_random(n);
        const std::vector<int> expect = reference(v);
        g_fail_allocs = FAIL_ALWAYS;
        bool threw = false;
        try { aces::parallel_sort(v.begin(), v.end()); } catch (...) { threw = true; }
        g_fail_allocs = 0;
        check(!threw, "parallel_sort（基数路线）：缓冲分配失败不抛异常");
        check(v == expect, "parallel_sort（基数路线）：分配失败后结果正确");
    }

    // ---- 12. 其余形态：高度有序 0.1% / 锯齿 / 扰动 pipe organ ----
    {
        for (int mode : {5, 6}) {
            const std::vector<int> base = make_shape_keys(mode, n, rng, 1000000);
            const std::vector<int> expect = reference(base);
            const std::string tag = " (shape=" + std::to_string(mode) + ")";
            std::vector<int> v = base;
            aces::parallel_sort(v.begin(), v.end());
            check(v == expect, "parallel_sort" + tag);
            v = base;
            aces::parallel_stable_sort(v.begin(), v.end());
            check(v == expect, "parallel_stable_sort" + tag);
        }

        const int m = n / 2;
        std::vector<int> base(n);
        for (int i = 0; i < m; ++i) base[i] = i;
        for (int i = m; i < n; ++i) base[i] = n - 1 - i;
        for (int swaps : {n / 1000, n / 100}) {
            std::vector<int> po = base;
            for (int k = 0; k < swaps; ++k) {
                std::swap(po[rng() % po.size()], po[rng() % po.size()]);
            }
            std::vector<int> expect = reference(po);
            std::vector<int> v = po;
            aces::parallel_sort(v.begin(), v.end());
            check(v == expect, "parallel_sort 扰动 pipe organ（" + std::to_string(swaps) + " 次交换）");
            v = po;
            aces::parallel_stable_sort(v.begin(), v.end());
            check(v == expect, "parallel_stable_sort 扰动 pipe organ（" + std::to_string(swaps) + " 次交换）");
        }
    }

    // ---- 13. 空区间 / 单元素 / 极短区间：入口不得解引用空指针 ----
    {
        for (int size : {0, 1, 2, 3, 16, 17}) {
            const std::vector<int> base = make_random(size);
            const std::vector<int> expect = reference(base);
            const std::string tag = " (n=" + std::to_string(size) + ")";
            std::vector<int> v = base;
            aces::parallel_sort(v.begin(), v.end());
            check(v == expect, "parallel_sort 空/极短区间" + tag);
            v = base;
            aces::parallel_stable_sort(v.begin(), v.end());
            check(v == expect, "parallel_stable_sort 空/极短区间" + tag);
        }
    }
}

// ==================== C++20 ranges / 投影 + std::pmr ====================
// pmr 部分在 C++17 下即可测试；ranges 重载只在 C++20 下参与编译。
struct counting_resource : std::pmr::memory_resource {
    std::size_t allocated = 0;
    std::size_t deallocated = 0;

    void* do_allocate(std::size_t bytes, std::size_t align) override {
        allocated += bytes;
        return std::pmr::new_delete_resource()->allocate(bytes, align);
    }
    void do_deallocate(void* p, std::size_t bytes, std::size_t align) override {
        deallocated += bytes;
        std::pmr::new_delete_resource()->deallocate(p, bytes, align);
    }
    bool do_is_equal(const std::pmr::memory_resource& other) const noexcept override {
        return this == &other;
    }
};

void test_ranges_and_pmr() {
    std::cout << "ranges / pmr\n";
    std::mt19937 rng(20261106);
    auto key_cmp = [](const Record& a, const Record& b) { return a.key < b.key; };

    // pmr：缓冲必须来自调用方给定的资源，结果与 std::stable_sort 逐元素一致
    {
        std::vector<Record> orig(3000);
        for (int i = 0; i < 3000; ++i) orig[i] = Record{static_cast<int>(rng() % 100), i};
        std::vector<Record> expect = orig;
        std::stable_sort(expect.begin(), expect.end(), key_cmp);

        counting_resource res;
        std::vector<Record> got = orig;
        aces::stable_sort_inplace(got.begin(), got.end(), key_cmp,
                                  aces::STABLE_INPLACE_BUFFER_BYTES, &res);
        check(got == expect, "pmr：结果与 std::stable_sort 一致且稳定");
        check(res.allocated > 0, "pmr：小缓冲确实来自调用方提供的 resource");

        counting_resource res0;
        std::vector<Record> got0 = orig;
        aces::stable_sort_inplace(got0.begin(), got0.end(), key_cmp, std::size_t{0}, &res0);
        check(got0 == expect, "pmr：buffer_bytes = 0 时结果仍正确");
        check(res0.allocated == 0, "pmr：buffer_bytes = 0 时不向 resource 申请内存");

        std::vector<Record> got2 = orig;
        aces::stable_sort_inplace(got2.begin(), got2.end(), key_cmp,
                                  aces::STABLE_INPLACE_BUFFER_BYTES, nullptr);
        check(got2 == expect, "pmr：mr 为空指针时回落 std::stable_sort 且结果正确");
    }

#if ACES_CPLUSPLUS >= 202002L
    // 恒等投影必须直通迭代器重载，否则整型 stable_sort 会丢失 LSD 基数路径
    check(aces::detail::ranges_pass_through_v<
              std::vector<int>&, std::less<>, std::identity>,
          "ranges：identity + less<> 直通迭代器重载（保留基数路径）");
    check(!aces::detail::ranges_pass_through_v<
              std::vector<int>&, decltype(key_cmp), decltype(&Record::key)>,
          "ranges：真实投影仍走 projected_compare");

    // ranges + 投影：直接按成员排，不必在比较器里写字段
    {
        std::vector<int> a(2000);
        for (auto& x : a) x = static_cast<int>(rng() % 1000);
        std::vector<int> e = a;
        std::sort(e.begin(), e.end());
        aces::sort(a);
        check(a == e, "ranges：sort(range) 结果正确");

        std::vector<Record> orig(2000);
        for (int i = 0; i < 2000; ++i) orig[i] = Record{static_cast<int>(rng() % 50), i};
        std::vector<Record> expect = orig;
        std::stable_sort(expect.begin(), expect.end(), key_cmp);

        std::vector<Record> v = orig;
        aces::stable_sort(v, std::less<>{}, &Record::key);
        check(v == expect, "ranges：stable_sort(range, comp, proj) 稳定且正确");

        std::vector<Record> v2 = orig;
        aces::stable_sort_inplace(v2, std::less<>{}, &Record::key);
        check(v2 == expect, "ranges：stable_sort_inplace(range, comp, proj) 稳定且正确");

        std::vector<int> b(2000);
        for (auto& x : b) x = static_cast<int>(rng() % 1000);
        std::vector<int> eb = b;
        std::sort(eb.begin(), eb.end());
        aces::stable_sort_inplace(b, std::size_t{0});
        check(b == eb, "ranges：stable_sort_inplace(range, buffer_bytes) 正确");

        // 其余 ranges 重载：默认排序、降序、默认原地
        std::vector<int> c(2000);
        for (auto& x : c) x = static_cast<int>(rng() % 1000);
        std::vector<int> ec = c;
        std::sort(ec.begin(), ec.end(), std::greater<>{});
        aces::sort(c, std::greater<>{});
        check(c == ec, "ranges：sort(range, greater<>) 正确");

        std::vector<int> d(2000);
        for (auto& x : d) x = static_cast<int>(rng() % 1000);
        std::vector<int> ed = d;
        std::sort(ed.begin(), ed.end());
        aces::stable_sort(d);
        check(d == ed, "ranges：stable_sort(range) 使用默认比较器");

        std::vector<int> f = ed;
        std::reverse(f.begin(), f.end());
        aces::stable_sort_inplace(f);
        check(f == ed, "ranges：stable_sort_inplace(range) 正确");
    }
#endif

    std::cout << "  (ranges 重载" << (ACES_CPLUSPLUS >= 202002L ? "已启用)\n" : "未启用：需要 C++20)\n");
}

#if defined(ACES_TEST_C_API)
int cmp_i32_asc(const int32_t* a, const int32_t* b) { return *a < *b; }
int cmp_i32_desc(const int32_t* a, const int32_t* b) { return *a > *b; }
int cmp_i32_throw(const int32_t*, const int32_t*) { throw std::runtime_error("C++ exception"); }
int cmp_f64_asc(const double* a, const double* b) { return *a < *b; }

void test_c_api() {
    std::cout << "C API（静态链接）\n";
    check(std::string(aces_version()) == aces::version(), "C API：version()");

    int32_t a[] = {5, 3, 9, 1, 3, 7};
    const int32_t expect[] = {1, 3, 3, 5, 7, 9};
    aces_sort_i32(a, 6, nullptr);
    check(std::equal(a, a + 6, expect), "C API：sort 默认升序");

    int32_t b[] = {1, 2, 3, 4};
    aces_stable_sort_inplace_i32(b, 4, cmp_i32_desc, 0);
    check(b[0] == 4 && b[1] == 3 && b[2] == 2 && b[3] == 1,
          "C API：stable_sort_inplace 自定义比较器 + 零缓冲");

    int32_t c[] = {9, 1, 5, 3, 7};
    aces_partial_sort_i32(c, 3, 5, nullptr);
    check(c[0] == 1 && c[1] == 3 && c[2] == 5, "C API：partial_sort 前 k 小");

    int32_t d[] = {9, 1, 5, 3, 7};
    aces_nth_element_i32(d, 2, 5, cmp_i32_asc);
    check(d[2] == 5, "C API：nth_element 自定义比较器");

    double e[] = {2.5, -1.0, 3.0};
    aces_stable_sort_f64(e, 3, cmp_f64_asc);
    check(e[0] == -1.0 && e[1] == 2.5 && e[2] == 3.0, "C API：浮点类型排序");

    int32_t guard[] = {3, 1, 2};
    const int32_t before[] = {3, 1, 2};
    aces_sort_i32(nullptr, 3, nullptr);
    aces_sort_i32(guard, 1, nullptr);
    aces_partial_sort_i32(guard, 10, 3, nullptr);
    aces_nth_element_i32(guard, 3, 3, nullptr);
    check(std::equal(guard, guard + 3, before), "C API：非法参数不改变数组");

    int32_t thrown[] = {4, 2, 1};
    aces_sort_i32(thrown, 3, cmp_i32_throw);   // 异常不得跨越 C ABI 边界
    check(true, "C API：比较器异常被 C ABI 边界捕获");
}
#endif

} // namespace

int main() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);  // 控制台按 UTF-8 解释输出，避免中文乱码
#endif

    std::cout << "ACES 测试，版本 " << aces::version() << "\n\n";

    test_edges();
    test_stability();
    test_stable_inplace();
    test_stable_radix();
    test_types_and_comparators();
    test_stable_matrix();
    test_stable_routes();
    test_antiqsort();
    test_selection();
    test_fuzz();
    test_robustness();
    test_parallel();
    test_ranges_and_pmr();
#if defined(ACES_TEST_C_API)
    test_c_api();
#endif

    std::cout << "\n共 " << g_checks << " 项检查，失败 " << g_failed << " 项\n";
    if (g_failed == 0) {
        std::cout << "=== 全部通过 ===\n";
    } else {
        std::cout << "=== 存在失败 ===\n";
    }
    wait_before_exit();
    return g_failed == 0 ? 0 : 1;
}
