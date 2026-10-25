// ACES 正确性测试：断言式，失败返回非 0。可直接交给 CTest。
//
// 编译：
//   g++ tests/test_aces.cpp -I. -o aces_tests -std=c++17 -O2
//   或使用 CMake：cmake -B build && ctest --test-dir build

#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif

#include "aces.h"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <limits>
#include <numeric>
#include <random>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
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
    test_stable_radix();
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
