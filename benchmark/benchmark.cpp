#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif
#include "aces.h"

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
    template <class T>
    inline void DoNotOptimize(T&& val) {
        asm volatile("" : "+r,m"(val) : : "memory");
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
            if (leftmost) insertion_sort(begin, end, comp);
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
    if (!comp(*begin, *(begin + 1))) {
        while (run < n && !comp(*(begin + run), *(begin + run - 1))) ++run;
    } else {
        while (run < n && comp(*(begin + run), *(begin + run - 1))) ++run;
        std::reverse(begin, begin + run);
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

// 验证排序结果 + 消费结果，双重防优化
template <typename T>
bool CheckSorted(const std::vector<T>& arr) {
    for (size_t i = 1; i < arr.size(); ++i) {
        if (arr[i] < arr[i-1]) return false;
    }
    DoNotOptimize(arr.data());
    return true;
}

template <typename SortFunc>
double measure_time(std::vector<int>& original, SortFunc sort_func, int runs, int warmup) {
    std::vector<int> arr;

    for (int i = 0; i < warmup; ++i) {
        arr = original;
        sort_func(arr.begin(), arr.end());
        DoNotOptimize(arr);
        CheckSorted(arr);
    }

    auto start = std::chrono::high_resolution_clock::now();
    for (int i = 0; i < runs; ++i) {
        arr = original;
        sort_func(arr.begin(), arr.end());
        DoNotOptimize(arr);
        CheckSorted(arr);
    }
    auto end = std::chrono::high_resolution_clock::now();

    auto total_us = std::chrono::duration_cast<std::chrono::microseconds>(end - start).count();
    return static_cast<double>(total_us) / runs / 1000.0;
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

    int warmup = 2;
    int runs = 3;

    for (int n : sizes) {
        printf("Multi-N scan, runs=%d warmup=%d\n\n", runs, warmup);
        printf("----- N=%d -----\n", n);
        printf("%-20s %8s %8s %8s %8s\n", "TestCase", "ACES", "std", "pdqsort", "timsort");
        printf("------------------------------------------------------------------------\n");

        for (DataType type : test_cases) {
            auto data = generate_data(type, n, rng);

            double aces_time = measure_time(data, [](std::vector<int>::iterator begin, std::vector<int>::iterator end) {
                aces::sort(begin, end);
            }, runs, warmup);

            double std_time = measure_time(data, [](std::vector<int>::iterator begin, std::vector<int>::iterator end) {
                std::sort(begin, end);
            }, runs, warmup);

            double pdq_time = measure_time(data, [](std::vector<int>::iterator begin, std::vector<int>::iterator end) {
                pdqsort_ref::sort(begin, end, std::less<int>{});
            }, runs, warmup);

            double tim_time = measure_time(data, [](std::vector<int>::iterator begin, std::vector<int>::iterator end) {
                timsort_ref::sort(begin, end, std::less<int>{});
            }, runs, warmup);

            printf("%-20s %8.3fms %8.3fms %8.3fms %8.3fms\n",
                   get_type_name(type), aces_time, std_time, pdq_time, tim_time);
        }
        printf("\n");
    }

    return 0;
}
