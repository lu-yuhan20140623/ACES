// ACES 正确性测试：断言式，失败返回非 0。可直接交给 CTest。
//
// 编译：
//   g++ tests/test_aces.cpp -I. -o aces_tests -std=c++17 -O2
//   或使用 CMake：cmake -B build && ctest --test-dir build

#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif

#include "aces.h"
#include "../benchmark/antiqsort.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <new>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
#endif

// ==================== 堆分配计数（用于断言原地接口零分配） ====================
// 替换全局 operator new：只计数，仍转交 malloc。operator delete 必须一并替换，
// 保证分配与释放走同一套底层实现。
static std::size_t g_alloc_count = 0;

void* operator new(std::size_t size) {
    ++g_alloc_count;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* operator new[](std::size_t size) {
    ++g_alloc_count;
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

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
    std::cout << "选择类接口\n";

    std::vector<int> v{5, 3, 8, 1, 9, 2, 7, 4, 6, 0};

    std::vector<int> p = v;
    aces::partial_sort(p.begin(), p.begin() + 3, p.end());
    check(std::is_sorted(p.begin(), p.begin() + 3), "partial_sort 前 k 个有序");
    check(p[0] == 0 && p[1] == 1 && p[2] == 2, "partial_sort 取到最小的 k 个");

    std::vector<int> n = v;
    aces::nth_element(n.begin(), n.begin() + 4, n.end());
    check(n[4] == 4, "nth_element 第 5 小元素就位");
    bool partitioned = std::all_of(n.begin(), n.begin() + 4,
                                   [&](int x) { return x <= n[4]; }) &&
                       std::all_of(n.begin() + 5, n.end(),
                                   [&](int x) { return x > n[4]; });
    check(partitioned, "nth_element 左侧不大于、右侧大于该元素");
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
    check(got.size() == input.size() && std::is_permutation(got.begin(), got.end(), input.begin()),
          label + " 是原输入的排列");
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
    test_antiqsort();
    test_selection();
    test_fuzz();

    std::cout << "\n共 " << g_checks << " 项检查，失败 " << g_failed << " 项\n";
    if (g_failed == 0) {
        std::cout << "=== 全部通过 ===\n";
        return 0;
    }
    std::cout << "=== 存在失败 ===\n";
    return 1;
}
