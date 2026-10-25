/**
 * ACES 库综合测试程序（增强调试版）
 * 编译: g++ -std=c++17 -O3 -march=native example.cpp -o example
 * 运行: ./example [--perf] [--skip-stable]
 *   --perf        : 启用性能测试（1M 整数）
 *   --skip-stable : 跳过 std::stable_sort 测试（减少内存占用）
 */
#pragma execution_character_set("utf-8")

#include "aces.h"
#include <algorithm>
#include <cassert>
#include <chrono>
#include <iostream>
#include <random>
#include <string>
#include <vector>
#include <functional>
#include <numeric>
#include <cstdlib>
#include <windows.h>

// ---- 防优化 ----
template <class T>
void DoNotOptimize(T&& val) {
#if defined(_MSC_VER)
    __noop(val);
#else
    asm volatile("" : "+r,m"(val) : : "memory");
#endif
}

// ---- 辅助函数：检查数组是否升序 ----
template <typename Iter>
bool is_sorted_custom(Iter first, Iter last) {
    return std::is_sorted(first, last);
}

// ---- 验证 nth_element ----
template <typename Iter>
bool verify_nth_element(Iter first, Iter nth, Iter last) {
    for (auto it = first; it != nth; ++it) {
        if (*it > *nth) return false;
    }
    for (auto it = nth + 1; it != last; ++it) {
        if (*it < *nth) return false;
    }
    return true;
}

// ---- 验证 partial_sort ----
template <typename Iter>
bool verify_partial_sort(Iter first, Iter middle, Iter last) {
    if (!std::is_sorted(first, middle)) return false;
    if (middle == last) return true;
    auto max_in_first = *std::max_element(first, middle);
    auto min_in_rest = *std::min_element(middle, last);
    return max_in_first <= min_in_rest;
}

// ---- 测试数据生成 ----
enum DataType { RANDOM, ALMOST_SORTED, REVERSED, MANY_DUPS };

template <typename T>
std::vector<T> generate_data(int n, DataType type, std::mt19937& rng) {
    std::vector<T> data(n);
    if constexpr (std::is_integral_v<T>) {
        std::iota(data.begin(), data.end(), 0);
        switch (type) {
            case RANDOM:
                std::shuffle(data.begin(), data.end(), rng);
                break;
            case ALMOST_SORTED: {
                std::sort(data.begin(), data.end());
                int swaps = n / 100;
                for (int i = 0; i < swaps; ++i) {
                    int a = std::uniform_int_distribution<>(0, n-1)(rng);
                    int b = std::uniform_int_distribution<>(0, n-1)(rng);
                    std::swap(data[a], data[b]);
                }
                break;
            }
            case REVERSED:
                std::reverse(data.begin(), data.end());
                break;
            case MANY_DUPS:
                for (auto& x : data) x = std::uniform_int_distribution<>(0, 9)(rng);
                break;
        }
    } else {
        // 字符串：生成随机字符串（固定长度8）
        static const char charset[] = "abcdefghijklmnopqrstuvwxyz";
        std::uniform_int_distribution<int> ch(0, 25);
        for (int i = 0; i < n; ++i) {
            data[i] = std::string(8, ' ');
            for (char& c : data[i]) c = charset[ch(rng)];
        }
        if (type == REVERSED) std::sort(data.begin(), data.end(), std::greater<>());
        else if (type == ALMOST_SORTED) {
            std::sort(data.begin(), data.end());
            int swaps = n / 100;
            for (int i = 0; i < swaps; ++i) {
                int a = std::uniform_int_distribution<>(0, n-1)(rng);
                int b = std::uniform_int_distribution<>(0, n-1)(rng);
                std::swap(data[a], data[b]);
            }
        } else if (type == MANY_DUPS) {
            std::vector<std::string> pool;
            for (int i = 0; i < 10; ++i) pool.push_back(std::string(8, 'a' + i));
            for (auto& s : data) s = pool[std::uniform_int_distribution<>(0, 9)(rng)];
        }
    }
    return data;
}

// ---- 用于稳定性测试的带索引包装 ----
template <typename T>
struct Indexed {
    T value;
    int index;
    bool operator<(const Indexed& other) const { return value < other.value; }
    bool operator==(const Indexed& other) const { return value == other.value; }
};

// ---- 稳定性验证 ----
template <typename T>
bool check_stability(const std::vector<Indexed<T>>& sorted) {
    for (size_t i = 0; i < sorted.size(); ) {
        size_t j = i + 1;
        while (j < sorted.size() && sorted[j].value == sorted[i].value) ++j;
        for (size_t k = i + 1; k < j; ++k) {
            if (sorted[k].index < sorted[k-1].index) return false;
        }
        i = j;
    }
    return true;
}

// ---- 计时器（增强异常捕获） ----
template <typename Func>
double measure_time(Func f, int runs = 3, const char* name = nullptr) {
    std::vector<double> times;
    times.reserve(runs);
    for (int i = 0; i < runs; ++i) {
        auto start = std::chrono::high_resolution_clock::now();
        try {
            f();
        } catch (const std::bad_alloc& e) {
            std::cerr << "💥 bad_alloc caught in " << (name ? name : "unknown") << std::endl;
            throw;   // 重新抛出，让外层处理
        } catch (const std::exception& e) {
            std::cerr << "💥 exception caught in " << (name ? name : "unknown") << ": " << e.what() << std::endl;
            throw;
        }
        auto end = std::chrono::high_resolution_clock::now();
        times.push_back(std::chrono::duration<double, std::milli>(end - start).count());
    }
    double sum = std::accumulate(times.begin(), times.end(), 0.0);
    return sum / runs;
}

// ---- 测试单个排序函数（正确性） ----
template <typename T, typename Func>
void test_sort_function(const std::vector<T>& original, const std::string& name, Func sort_func, bool stable = false) {
    std::vector<T> data = original;
    sort_func(data.begin(), data.end());
    if (!std::is_sorted(data.begin(), data.end())) {
        std::cerr << "❌ " << name << " 排序结果不正确（非升序）\n";
        exit(1);
    }
    if (stable) {
        // 对稳定排序，验证带索引的版本
        std::vector<Indexed<T>> indexed;
        indexed.reserve(original.size());
        for (size_t i = 0; i < original.size(); ++i) {
            indexed.push_back({original[i], static_cast<int>(i)});
        }
        sort_func(indexed.begin(), indexed.end());
        if (!check_stability(indexed)) {
            std::cerr << "❌ " << name << " 不稳定（相等元素顺序改变）\n";
            exit(1);
        }
    }
    std::cout << "✅ " << name << " 通过正确性验证\n";
}

// ---- 主函数 ----
int main(int argc, char** argv) {
	#ifdef _WIN32
        SetConsoleOutputCP(65001);
        SetConsoleCP(65001);
    #endif
    try {
        bool perf_mode = (argc > 1 && std::string(argv[1]) == "--perf");
        bool skip_stable = false;
        for (int i = 1; i < argc; ++i) {
            if (std::string(argv[i]) == "--skip-stable") skip_stable = true;
        }

        std::cout << "=== ACES 库测试（增强调试版）===" << std::endl;
        std::cout << "版本: " << aces::version() << std::endl;
        std::cout << "跳过 std::stable_sort: " << (skip_stable ? "是" : "否") << std::endl;
        std::cout << std::endl;

        std::mt19937 rng(42);
        const int N = 10000;          // 功能测试规模
        const int PERF_N = 1000000;   // 性能测试规模（1M 整数，约 4MB）

        // ---------- 1. 功能测试 ----------
        std::cout << "--- 功能测试 (N=" << N << ") ---\n";

        // 测试整数
        std::vector<int> int_data = generate_data<int>(N, RANDOM, rng);

        test_sort_function(int_data, "aces::sort (int)",
            [](auto begin, auto end) { aces::sort(begin, end); });

        test_sort_function(int_data, "aces::stable_sort (int)",
            [](auto begin, auto end) { aces::stable_sort(begin, end); }, true);

        // 测试字符串
        std::vector<std::string> str_data = generate_data<std::string>(N, RANDOM, rng);
        test_sort_function(str_data, "aces::sort (string)",
            [](auto begin, auto end) { aces::sort(begin, end); });

        test_sort_function(str_data, "aces::stable_sort (string)",
            [](auto begin, auto end) { aces::stable_sort(begin, end); }, true);

        // ---------- 2. partial_sort 测试 ----------
        {
            std::vector<int> data = int_data;
            int k = N / 4;
            aces::partial_sort(data.begin(), data.begin() + k, data.end());
            if (!verify_partial_sort(data.begin(), data.begin() + k, data.end())) {
                std::cerr << "❌ aces::partial_sort 结果不正确\n";
                exit(1);
            }
            std::cout << "✅ aces::partial_sort 通过验证\n";
        }

        // ---------- 3. nth_element 测试 ----------
        {
            std::vector<int> data = int_data;
            int pos = N / 2;
            aces::nth_element(data.begin(), data.begin() + pos, data.end());
            if (!verify_nth_element(data.begin(), data.begin() + pos, data.end())) {
                std::cerr << "❌ aces::nth_element 结果不正确\n";
                exit(1);
            }
            std::cout << "✅ aces::nth_element 通过验证\n";
        }

        // ---------- 4. release_buffer 测试 ----------
        {
            aces::release_buffer<int>();
            aces::release_buffer<std::string>();
            std::cout << "✅ release_buffer 调用正常\n";
        }

        // ---------- 5. 性能测试（仅整数，防止字符串内存过大） ----------
        if (perf_mode) {
            std::cout << "\n--- 性能测试 (整数, N=" << PERF_N << ", runs=3) ---\n";
            std::vector<DataType> types = {RANDOM, ALMOST_SORTED, REVERSED, MANY_DUPS};
            const char* type_names[] = {"Random", "AlmostSorted", "Reversed", "ManyDups"};

            for (int t = 0; t < 4; ++t) {
                // 生成一次数据，然后在每个测试函数内复制
                auto base_data = generate_data<int>(PERF_N, types[t], rng);
                std::cout << type_names[t] << ":\n";

                // ACES sort
                try {
                    double time_aces = measure_time([&]() {
                        std::vector<int> copy = base_data; // 每次复制
                        aces::sort(copy.begin(), copy.end());
                        DoNotOptimize(copy);
                    }, 3, "aces::sort");
                    std::cout << "  aces::sort: " << time_aces << " ms\n";
                } catch (const std::bad_alloc&) {
                    std::cerr << "  ❌ aces::sort 抛出 bad_alloc，跳过后续测试\n";
                    // 继续执行后续测试（但可能同样失败）
                }

                // std::sort
                try {
                    double time_std = measure_time([&]() {
                        std::vector<int> copy = base_data;
                        std::sort(copy.begin(), copy.end());
                        DoNotOptimize(copy);
                    }, 3, "std::sort");
                    std::cout << "  std::sort: " << time_std << " ms\n";
                } catch (const std::bad_alloc&) {
                    std::cerr << "  ❌ std::sort 抛出 bad_alloc，跳过后续测试\n";
                }

                // std::stable_sort (可跳过)
                if (!skip_stable) {
                    try {
                        double time_std_stable = measure_time([&]() {
                            std::vector<int> copy = base_data;
                            std::stable_sort(copy.begin(), copy.end());
                            DoNotOptimize(copy);
                        }, 3, "std::stable_sort");
                        std::cout << "  std::stable_sort: " << time_std_stable << " ms\n";
                    } catch (const std::bad_alloc&) {
                        std::cerr << "  ❌ std::stable_sort 抛出 bad_alloc\n";
                    }
                } else {
                    std::cout << "  std::stable_sort: 已跳过\n";
                }

                // 释放 ACES 内部 buffer（确保后续测试不受影响）
                aces::release_buffer<int>();
            }
        }

        std::cout << "\n=== 所有测试通过 ===" << std::endl;
        return 0;

    } catch (const std::bad_alloc& e) {
        std::cerr << "❌ 全局捕获 std::bad_alloc: " << e.what() << std::endl;
        std::cerr << "提示：尝试使用 --skip-stable 跳过 std::stable_sort 测试，或减小测试规模。\n";
        return 1;
    } catch (const std::exception& e) {
        std::cerr << "❌ 全局捕获异常: " << e.what() << std::endl;
        return 1;
    }
}