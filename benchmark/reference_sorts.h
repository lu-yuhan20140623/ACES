#pragma once
// 参考算法：pdqsort / timsort / naive_qsort / 分块并行归并
// 仅供基准与对抗性测试使用，不属于 ACES 库本体。

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <thread>
#include <utility>
#include <vector>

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
        // 必须用 upper_bound：lower_bound 会把新元素插到相等元素之前，稳定排序立刻失效
        Iter pos = std::upper_bound(begin, cur, val, comp);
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

// ==================== 参考算法：无防护的朴素快排（对抗性测试对照） ====================
// 以首元素为枢轴、Lomuto 划分、递归较小一侧。没有任何坏划分检测，
// 用来验证 antiqsort 对手确实构造出了最坏情况：若该对照未显著退化，
// 说明对手无效，ACES 在其上的表现也就说明不了什么。
namespace naive_qsort {

template <class T, class Comp>
int lomuto_partition(T* a, int n, Comp comp) {
    int k = 0;
    for (int i = 1; i < n; ++i) {
        if (comp(a[i], a[0])) {
            ++k;
            std::swap(a[k], a[i]);
        }
    }
    std::swap(a[0], a[k]);
    return k;
}

// 只递归较小一侧，避免极端划分导致栈溢出（时间仍是 O(n²)）
template <class T, class Comp>
void sort(T* a, int n, Comp comp) {
    while (n > 1) {
        int k = lomuto_partition(a, n, comp);
        if (k < n - 1 - k) {
            sort(a, k, comp);
            a += k + 1;
            n -= k + 1;
        } else {
            sort(a + k + 1, n - k - 1, comp);
            n = k;
        }
    }
}

} // namespace naive_qsort

// ==================== 参考算法：分块并行归并（仅基准用） ====================
// 编译器不提供 GNU parallel mode（<parallel/algorithm> + OpenMP）时的并行对照。
// 代表最常见的「手写并行排序」：各线程用串行参考实现排好自己的分块，再逐层串行两两归并。
// 并行度只存在于分块排序阶段，归并阶段是单线程的——ACES 的并行归并树正是为了消掉这部分。
namespace parallel_ref {

inline int default_threads() {
    unsigned hw = std::thread::hardware_concurrency();
    return hw ? static_cast<int>(hw) : 1;
}

template <class T, class SerialSort>
void sort_with(std::vector<T>& v, int threads, SerialSort serial_sort) {
    const int n = static_cast<int>(v.size());
    if (n < 2) return;
    if (threads <= 1 || n < (1 << 16)) {
        serial_sort(v.begin(), v.end());
        return;
    }

    const int chunk = (n + threads - 1) / threads;

    // 分块排序：主线程做第 0 块，其余块交给工作线程
    std::vector<std::thread> pool;
    try {
        for (int w = 1; w < threads; ++w) {
            const int lo = w * chunk;
            const int hi = std::min(n, lo + chunk);
            if (lo >= hi) break;
            pool.emplace_back([&v, lo, hi, serial_sort] {
                serial_sort(v.begin() + lo, v.begin() + hi);
            });
        }
    } catch (...) {
        // 线程创建失败：已启动的块仍会执行，剩余块由主线程补完
    }
    serial_sort(v.begin(), v.begin() + std::min(n, chunk));
    for (auto& t : pool) t.join();
    for (int w = static_cast<int>(pool.size()) + 1; w < threads; ++w) {
        const int lo = w * chunk;
        const int hi = std::min(n, lo + chunk);
        if (lo >= hi) break;
        serial_sort(v.begin() + lo, v.begin() + hi);
    }

    // 串行的自底向上两两归并（std::merge 对相等元素先取左段，稳定）
    std::vector<T> buffer(v.size());
    T* src = v.data();
    T* dst = buffer.data();
    for (int width = chunk; width < n; width *= 2) {
        for (int lo = 0; lo < n; lo += 2 * width) {
            const int mid = std::min(n, lo + width);
            const int hi  = std::min(n, lo + 2 * width);
            std::merge(src + lo, src + mid, src + mid, src + hi, dst + lo);
        }
        std::swap(src, dst);
    }
    if (src != v.data()) std::copy(src, src + n, v.begin());
}

template <class T, class Compare>
void sort(std::vector<T>& v, Compare comp, int threads = 0) {
    if (threads <= 0) threads = default_threads();
    sort_with(v, threads, [comp](auto first, auto last) { pdqsort_ref::sort(first, last, comp); });
}

template <class T, class Compare>
void stable_sort(std::vector<T>& v, Compare comp, int threads = 0) {
    if (threads <= 0) threads = default_threads();
    sort_with(v, threads, [comp](auto first, auto last) { timsort_ref::sort(first, last, comp); });
}

} // namespace parallel_ref
