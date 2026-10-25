/**
 * ACES v1.17.0 — Almost-sorted Optimization Sorting Library
 * Header-only, C++17+, depends only on the standard library.
 *
 * Public API (namespace aces):
 *   sort(first, last [, comp])            — unstable, optimized for nearly-sorted data
 *   stable_sort(first, last [, comp])     — stable, recursive merge sort
 *   partial_sort(first, mid, last [, comp]) — heap-based, unstable
 *   nth_element(first, nth, last [, comp])  — introselect, unstable
 *   release_buffer<T>()                   — free thread-local buffer memory
 *   version()                             — version string
 *
 * sort() routing:
 *   detect_trend sampling ──┬─ 强递减 → reverse，按强递增处理
 *                           ├─ 高有序 → HIGH_ORDER path
 *                           │     ├─ pipe organ 结构 → 逆转后半段，强制归并
 *                           │     └─ run 统计 → 满足条件走 natural merge（ping-pong，2n 访存/轮）
 *                           │                   否则回落到 pdqsort
 *                           └─ 其它 → pdqsort，按重复密度选择分区方式
 *                                 ├─ 重复密集 → three_way_partition (DNF)
 *                                 └─ 低重复   → two-way partition（带 already_partitioned 早退）
 *
 * Requirements on value type T:
 *   - nothrow move constructible and assignable (enforced via static_assert)
 *   - default constructible (for pivot sampling in three_way_partition)
 *
 * Licensed under MIT.
 */

#pragma once

#include <algorithm>
#include <vector>
#include <iterator>
#include <utility>
#include <type_traits>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cmath>
#include <new>
#include <stdexcept>
#include <functional>

#if __cplusplus < 201703L
#error "aces.h requires C++17 or later"
#endif

// ==================== Version ====================
#define ACES_VERSION_MAJOR   1
#define ACES_VERSION_MINOR   17
#define ACES_VERSION_PATCH    0
#define ACES_VERSION_STRING "1.17.0"
#define ACES_BUILD_DATE      __DATE__

namespace aces {

// ==================== Public tunable constants ====================
inline constexpr int INSERTION_SORT_THRESHOLD   = 24;
inline constexpr int STABLE_INSERTION_THRESHOLD  = 24;
inline constexpr int MAX_STACK_DEPTH             = 128;
inline constexpr int BAD_PARTITION_LIMIT         = 3;
inline constexpr int NINETHER_THRESHOLD          = 128;
inline constexpr int CHECK_LIMIT                 = 200;
inline constexpr int TREND_THRESHOLD             = 50;
inline constexpr int HIGH_ORDER_THRESHOLD         = 80;

namespace detail {

// ==================== thread_local buffer management ====================
template <typename T>
std::vector<T>& get_shared_buffer() {
    thread_local std::vector<T> buffer;
    return buffer;
}

template <typename T>
T* get_or_alloc_buffer(int n) {
    if (n <= 0) return nullptr;
    auto& buffer = get_shared_buffer<T>();
    try {
        if ((int)buffer.size() < n) buffer.resize(n);
    } catch (const std::bad_alloc&) {
        return nullptr;
    } catch (const std::length_error&) {
        return nullptr;
    }
    return buffer.data();
}

// ==================== 1. Trend detection ====================
template <typename Iterator, typename Compare>
int detect_trend(Iterator data, int n, Compare comp) {
    if (n < 2) return 0;
    int sign_sum = 0;
    int limit = CHECK_LIMIT;
    int check_count = 0;

    for (int i = 1; i < n && check_count < limit; ++i, ++check_count) {
        if (comp(data[i-1], data[i])) sign_sum++;
        else if (comp(data[i], data[i-1])) sign_sum--;

        int remaining = limit - check_count;
        if (std::abs(sign_sum) + remaining < TREND_THRESHOLD) {
            return 0;
        }
    }
    return sign_sum;
}

// ==================== 2. Insertion sorts ====================
// unguarded_linear_insert: moves val left until it's in place (no sentinel check)
template <typename Iterator, typename Compare>
void unguarded_linear_insert(Iterator last, Compare comp) {
    auto val = std::move(*last);
    auto prev = last - 1;
    while (comp(val, *prev)) {
        *last = std::move(*prev);
        last = prev;
        --prev;
    }
    *last = std::move(val);
}

// binary_insertion_sort: STABLE insertion sort using upper_bound
template <typename Iterator, typename Compare>
void binary_insertion_sort(Iterator first, Iterator last, Compare comp) {
    for (auto i = first + 1; i != last; ++i) {
        auto val = std::move(*i);
        auto pos = std::upper_bound(first, i, val, comp);
        std::move_backward(pos, i, i + 1);
        *pos = std::move(val);
    }
}

// insertion_sort_with_sentinel: UNSTABLE (swaps min to front as sentinel)
template <typename Iterator, typename Compare>
void insertion_sort_with_sentinel(Iterator first, Iterator last, Compare comp) {
    if (last - first <= 1) return;
    auto min_it = first;
    for (auto it = first + 1; it != last; ++it) {
        if (comp(*it, *min_it)) min_it = it;
    }
    if (min_it != first) std::iter_swap(first, min_it);

    for (auto i = first + 2; i != last; ++i) {
        unguarded_linear_insert(i, comp);
    }
}

// ==================== 3. Adaptive merge (STABLE) ====================
// merge_two_adaptive: stable merge [first,mid) + [mid,last) into buffer, then move back
template <typename Iterator, typename Compare>
void merge_two_adaptive(Iterator first, Iterator mid, Iterator last,
                        typename std::iterator_traits<Iterator>::value_type* buffer, Compare comp) {
    if (!comp(*mid, *(mid - 1))) return;

    auto left = first;
    auto right = mid;
    auto buf_ptr = buffer;

    while (left != mid && right != last) {
        if (!comp(*right, *left)) {
            *buf_ptr++ = std::move(*left++);
        } else {
            *buf_ptr++ = std::move(*right++);
        }
    }
    while (left != mid) *buf_ptr++ = std::move(*left++);
    while (right != last) *buf_ptr++ = std::move(*right++);

    std::move(buffer, buffer + (last - first), first);
}

// ==================== 3b. Natural merge sort (UNSTABLE: run reversal) ====================
// run_ends 由调用方（try_natural_merge_run_path）预先算好并传入，避免重复的 O(n) 扫描。
// 相邻两轮在「原数组」与「临时缓冲」之间乒乓，每轮只做 2n 次访存（而非 3n），
// 末轮若落在缓冲里再整体搬回一次。
template <typename Iterator, typename Compare>
void natural_merge_sort(Iterator first, Iterator last, Compare comp,
                        typename std::iterator_traits<Iterator>::value_type* buffer,
                        std::vector<int>& run_ends) {
    int n = last - first;
    if (n <= INSERTION_SORT_THRESHOLD) {
        insertion_sort_with_sentinel(first, last, comp);
        return;
    }

    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    ValueType* src = &*first;
    ValueType* dst = buffer;
    bool in_place = true;

    while (run_ends.size() > 1) {
        std::vector<int> new_ends;
        new_ends.reserve(run_ends.size() / 2 + 1);
        for (size_t i = 0; i < run_ends.size(); i += 2) {
            int start = (i == 0) ? 0 : run_ends[i - 1];
            int mid = run_ends[i];
            int end = (i + 1 < run_ends.size()) ? run_ends[i + 1] : n;

            int left = start, right = mid, out = start;
            while (left < mid && right < end) {
                if (comp(src[right], src[left])) dst[out++] = std::move(src[right++]);
                else                             dst[out++] = std::move(src[left++]);
            }
            while (left < mid) dst[out++] = std::move(src[left++]);
            while (right < end) dst[out++] = std::move(src[right++]);

            new_ends.push_back(end);
        }
        run_ends = std::move(new_ends);
        std::swap(src, dst);
        in_place = !in_place;
    }

    if (!in_place) std::move(src, src + n, &*first);
}

// ==================== 4. Three-way partition (DNF, UNSTABLE) ====================
template <typename Iterator, typename Compare>
std::pair<Iterator, Iterator> three_way_partition(Iterator first, Iterator last, Compare comp) {
    int n = last - first;
    if (n < 2) return {first, last};

    using ValueType = typename std::iterator_traits<Iterator>::value_type;

    auto pivot = first[n / 2];
    if (n >= NINETHER_THRESHOLD) {
        int step = (n - 1) / 8;
        ValueType samples[9];
        for (int i = 0; i < 9; ++i) samples[i] = *(first + i * step);
        std::sort(samples, samples + 9, comp);
        pivot = samples[4];
    } else if (n > 16) {
        auto a = *first, b = first[n/2], c = *(last-1);
        if (comp(b, a)) std::swap(a, b);
        if (comp(c, b)) std::swap(b, c);
        if (comp(b, a)) std::swap(a, b);
        pivot = b;
    }

    auto low = first, mid = first, high = last;
    while (mid != high) {
        if (comp(*mid, pivot)) {
            std::iter_swap(low++, mid++);
        } else if (comp(pivot, *mid)) {
            std::iter_swap(mid, --high);
        } else {
            ++mid;
        }
    }
    return {low, high};
}

// ==================== 4b. Partial insertion sort (UNSTABLE) ====================
template <typename Iterator, typename Compare>
bool partial_insertion_sort(Iterator begin, Iterator end, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    if (begin == end) return true;
    int limit = 0;
    for (Iterator cur = begin + 1; cur != end; ++cur) {
        Iterator sift = cur, sift_1 = cur - 1;
        if (comp(*sift, *sift_1)) {
            T tmp = std::move(*sift);
            do { *sift-- = std::move(*sift_1); }
            while (sift != begin && comp(tmp, *--sift_1));
            *sift = std::move(tmp);
            limit += (int)(cur - sift);
        }
        if (limit > 8) return false;
    }
    return true;
}

// ==================== 5. Heap sort (UNSTABLE, fallback) ====================
template <typename Iterator, typename Compare>
void heap_sort(Iterator first, Iterator last, Compare comp) {
    std::make_heap(first, last, comp);
    std::sort_heap(first, last, comp);
}

// ==================== 6. pdqsort (UNSTABLE) ====================
template <typename Iterator, typename Compare>
void pdqsort(Iterator first, Iterator last, Compare comp) {
    struct StackFrame {
        Iterator first, last;
        int depth;
        int bad_run;
    };
    StackFrame stack[MAX_STACK_DEPTH];
    int top = 0;
    stack[top++] = {first, last, 0, 0};

    while (top > 0) {
        auto frame = stack[--top];
        auto f = frame.first, l = frame.last;
        int depth = frame.depth;
        int bad_run = frame.bad_run;
        int n = l - f;

        if (n <= INSERTION_SORT_THRESHOLD) {
            insertion_sort_with_sentinel(f, l, comp);
            continue;
        }

        if (depth >= MAX_STACK_DEPTH) {
            heap_sort(f, l, comp);
            continue;
        }

        auto [eq_low, eq_high] = three_way_partition(f, l, comp);
        int eq_size = eq_high - eq_low;

        if (eq_size > n / 4) {
            bad_run = 0;
        } else {
            int left_size = eq_low - f;
            int right_size = l - eq_high;
            if (left_size < n / 8 || right_size < n / 8) {
                ++bad_run;
            } else {
                bad_run = 0;
            }
        }

        if (bad_run >= BAD_PARTITION_LIMIT) {
            heap_sort(f, l, comp);
            continue;
        }

        int left_size = eq_low - f;
        int right_size = l - eq_high;
        int new_depth = depth + 1;

        bool left_done = (left_size <= 1) || partial_insertion_sort(f, eq_low, comp);
        bool right_done = (right_size <= 1) || partial_insertion_sort(eq_high, l, comp);

        if (left_size > right_size) {
            if (!left_done) stack[top++] = {f, eq_low, new_depth, bad_run};
            if (!right_done) stack[top++] = {eq_high, l, new_depth, bad_run};
        } else {
            if (!right_done) stack[top++] = {eq_high, l, new_depth, bad_run};
            if (!left_done) stack[top++] = {f, eq_low, new_depth, bad_run};
        }
    }
}

// ==================== 6b. Two-way partition pdqsort (UNSTABLE) ====================
// 与 DNF 版互补：DNF 擅长重复值密集的数据，2 路版凭借 already_partitioned 早退，
// 在「近有序」「低重复」数据上远优于 DNF（实测 N=1e7 高度有序：52ms vs 205ms）。
template <typename Iterator, typename Compare>
void sort3_iter(Iterator a, Iterator b, Iterator c, Compare comp) {
    if (comp(*b, *a)) std::iter_swap(a, b);
    if (comp(*c, *b)) {
        std::iter_swap(b, c);
        if (comp(*b, *a)) std::iter_swap(a, b);
    }
}

// 返回 {pivot 最终位置, 该区间是否本来就已按 pivot 分好}
template <typename Iterator, typename Compare>
std::pair<Iterator, bool> partition_two_way(Iterator begin, Iterator end, Compare comp) {
    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    ValueType pivot = std::move(*begin);
    Iterator first = begin, last = end;

    while (comp(*++first, pivot));
    if (first - 1 == begin) {
        while (first < last && !comp(*--last, pivot));
    } else {
        while (!comp(*--last, pivot));
    }
    bool already_partitioned = first >= last;

    while (first < last) {
        std::iter_swap(first, last);
        while (comp(*++first, pivot));
        while (!comp(*--last, pivot));
    }

    Iterator pivot_pos = first - 1;
    *begin = std::move(*pivot_pos);
    *pivot_pos = std::move(pivot);
    return {pivot_pos, already_partitioned};
}

template <typename Iterator, typename Compare>
void pdqsort_two_way(Iterator first, Iterator last, Compare comp) {
    struct Frame {
        Iterator first, last;
        int bad_allowed;
    };
    int depth_limit = 0;
    for (auto t = last - first; t > 0; t >>= 1) ++depth_limit;

    Frame stack[MAX_STACK_DEPTH];
    int top = 0;
    stack[top++] = {first, last, depth_limit};

    while (top > 0) {
        Frame frame = stack[--top];
        Iterator f = frame.first, l = frame.last;
        int bad = frame.bad_allowed;
        int n = l - f;

        if (n <= INSERTION_SORT_THRESHOLD) {
            insertion_sort_with_sentinel(f, l, comp);
            continue;
        }
        if (bad == 0 || top >= MAX_STACK_DEPTH - 2) {
            heap_sort(f, l, comp);
            continue;
        }

        int s2 = n / 2;
        if (n >= NINETHER_THRESHOLD) {
            sort3_iter(f, f + s2 / 2, f + s2, comp);
            sort3_iter(f + s2 + 1, f + s2 + (n - s2) / 2, l - 1, comp);
            sort3_iter(f + s2, f + s2 / 2, f + s2 + (n - s2) / 2, comp);
            std::iter_swap(f, f + s2);
        } else {
            sort3_iter(f + s2, f, l - 1, comp);
        }

        auto [pivot_pos, already_partitioned] = partition_two_way(f, l, comp);
        int left_size = pivot_pos - f;
        int right_size = l - (pivot_pos + 1);

        if (already_partitioned
            && partial_insertion_sort(f, pivot_pos, comp)
            && partial_insertion_sort(pivot_pos + 1, l, comp)) {
            continue;
        }

        if (left_size < n / 8 || right_size < n / 8) --bad;

        if (left_size > 1)  stack[top++] = {f, pivot_pos, bad};
        if (right_size > 1) stack[top++] = {pivot_pos + 1, l, bad};
    }
}

// ==================== 6c. 重复密度采样 ====================
// 用于在 DNF 与 2 路分区之间路由：等距采样 64 个元素排序后统计相邻相等对数。
template <typename Iterator, typename Compare>
bool likely_many_duplicates(Iterator first, Iterator last, Compare comp) {
    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    int n = last - first;
    if (n < 1024) return false;

    const int S = 64;
    ValueType samples[S];
    int step = (n - 1) / (S - 1);
    for (int i = 0; i < S; ++i) samples[i] = *(first + i * step);
    std::sort(samples, samples + S, comp);

    int equal_pairs = 0;
    for (int i = 1; i < S; ++i) {
        if (!comp(samples[i - 1], samples[i]) && !comp(samples[i], samples[i - 1])) ++equal_pairs;
    }
    return equal_pairs >= 8;
}

// ==================== 7. HIGH_ORDER path (UNSTABLE: pipe organ reverse) ====================

// Run statistics + natural merge. All exception handling is confined to this helper so
// that try_high_order_path stays free of EH code and remains fully inlinable.
template <typename Iterator, typename Compare>
bool try_natural_merge_run_path(Iterator first, Iterator last, Compare comp,
                                typename std::iterator_traits<Iterator>::value_type* buffer,
                                bool prefer_merge) {
    int n = last - first;
    try {
        std::vector<int> run_ends;
        run_ends.reserve(n / 4);
        int longest_run = 0;
        auto it = first;
        while (it != last) {
            auto run_start = it;
            ++it;
            while (it != last && !comp(*it, *(it - 1))) ++it;
            run_ends.push_back(it - first);
            if (it - run_start > longest_run) longest_run = (int)(it - run_start);
        }
        int runs = (int)run_ends.size();

        if (runs == 1) return true;              // already sorted

        // 归并优于快排的情形：已识别为 pipe organ 结构、run 很少、或存在超长 run。
        // 其余碎 run 情形实测交给 pdqsort 更快。
        if (prefer_merge || runs <= n / 1000 || longest_run >= n / 16) {
            natural_merge_sort(first, last, comp, buffer, run_ends);
            return true;
        }
        return false;
    } catch (const std::bad_alloc&) {
        return false;
    } catch (const std::length_error&) {
        return false;
    }
}

template <typename Iterator, typename Compare>
bool try_high_order_path(Iterator first, Iterator last, Compare comp) {
    int n = last - first;
    using ValueType = typename std::iterator_traits<Iterator>::value_type;

    ValueType* buffer = get_or_alloc_buffer<ValueType>(n);
    if (!buffer) return false;

    // Pipe Organ detection
    int mid_idx = n / 2;
    int dec_count = 0, total_check = 0;
    for (auto i = first + mid_idx + 1; i != last && total_check < CHECK_LIMIT; ++i, ++total_check) {
        if (comp(*i, *(i - 1))) dec_count++;
    }
    bool pipe_organ = total_check > 0 && (double)dec_count / total_check > 0.6;
    if (pipe_organ) std::reverse(first + mid_idx, last);

    return try_natural_merge_run_path(first, last, comp, buffer, pipe_organ);
}

// ==================== 8. Unstable sort router ====================
// pdqsort 的两套分区互补：重复值密集走 DNF，低重复走 2 路（后者有 already_partitioned 早退）。
template <typename Iterator, typename Compare>
void pdqsort_adaptive(Iterator first, Iterator last, Compare comp) {
    if (likely_many_duplicates(first, last, comp)) {
        pdqsort(first, last, comp);
    } else {
        pdqsort_two_way(first, last, comp);
    }
}

template <typename Iterator, typename Compare>
void sort_impl(Iterator first, Iterator last, Compare comp) {
    int n = last - first;
    if (n <= 1) return;
    if (n <= INSERTION_SORT_THRESHOLD) {
        insertion_sort_with_sentinel(first, last, comp);
        return;
    }

    int trend = detect_trend(first, n, comp);

    if (trend < -TREND_THRESHOLD) {
        std::reverse(first, last);
        trend = -trend;
    }

    if (trend >= HIGH_ORDER_THRESHOLD) {
        if (try_high_order_path(first, last, comp)) return;
    }

    pdqsort_adaptive(first, last, comp);
}

// ==================== 9. partial_sort_impl (UNSTABLE, heap-based) ====================
template <typename Iterator, typename Compare>
void partial_sort_impl(Iterator first, Iterator middle, Iterator last, Compare comp) {
    if (first == middle || first == last) return;

    using T = typename std::iterator_traits<Iterator>::value_type;

    // [first, middle) as max-heap using comp directly
    std::make_heap(first, middle, comp);

    for (auto it = middle; it != last; ++it) {
        if (comp(*it, *first)) {
            std::pop_heap(first, middle, comp);
            T saved = std::move(*(middle - 1));  // 保存被弹出的最大元素
            *(middle - 1) = std::move(*it);      // 用较小元素替换堆顶
            *it = std::move(saved);              // 将弹出元素写回 it 位置
            std::push_heap(first, middle, comp); // 将新元素推入堆
        }
    }
    std::sort_heap(first, middle, comp);
}

// ==================== 10. nth_element_impl (UNSTABLE, introselect) ====================
template <typename Iterator, typename Compare>
void nth_element_impl(Iterator first, Iterator nth, Iterator last, Compare comp) {
    int depth_limit = 2 * (int)std::log2((double)(last - first) + 1) + 1;

    while (last - first > INSERTION_SORT_THRESHOLD) {
        if (--depth_limit <= 0) {
            heap_sort(first, last, comp);
            return;
        }

        auto [eq_low, eq_high] = three_way_partition(first, last, comp);

        if (nth < eq_low) {
            last = eq_low;
        } else if (nth >= eq_high) {
            first = eq_high;
        } else {
            return;  // nth falls in equal region
        }
    }
    insertion_sort_with_sentinel(first, last, comp);
}

// ==================== 11. Stable sort (NEW: recursive merge + binary insertion) ====================

// already_sorted: O(n) check, stable early exit
template <typename Iterator, typename Compare>
bool already_sorted(Iterator first, Iterator last, Compare comp) {
    for (auto it = first + 1; it != last; ++it) {
        if (comp(*it, *(it - 1))) return false;
    }
    return true;
}

// stable_merge_sort_rec: recursive merge sort, STABLE
template <typename Iterator, typename Compare>
void stable_merge_sort_rec(Iterator first, Iterator last, Compare comp,
                           typename std::iterator_traits<Iterator>::value_type* buffer) {
    int n = last - first;
    if (n <= 1) return;
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);  // stable
        return;
    }

    Iterator mid = first + n / 2;
    stable_merge_sort_rec(first, mid, comp, buffer);
    stable_merge_sort_rec(mid, last, comp, buffer);
    merge_two_adaptive(first, mid, last, buffer, comp);  // stable merge
}

// stable_sort_impl: stable router
template <typename Iterator, typename Compare>
void stable_sort_impl(Iterator first, Iterator last, Compare comp) {
    int n = last - first;
    if (n <= 1) return;
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);
        return;
    }

    if (already_sorted(first, last, comp)) return;

    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    ValueType* buffer = get_or_alloc_buffer<ValueType>(n);
    if (!buffer) {
        std::stable_sort(first, last, comp);  // bad_alloc fallback
        return;
    }

    stable_merge_sort_rec(first, last, comp, buffer);
}

} // namespace detail

// ==================== Public API ====================

// --- sort (unstable) ---
template <typename Iterator, typename Compare>
void sort(Iterator first, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::sort requires nothrow-move-assignable T");
    detail::sort_impl(first, last, comp);
}

template <typename Iterator>
void sort(Iterator first, Iterator last) {
    aces::sort(first, last, std::less<>{});
}

// --- stable_sort (stable) ---
template <typename Iterator, typename Compare>
void stable_sort(Iterator first, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::stable_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::stable_sort requires nothrow-move-assignable T");
    detail::stable_sort_impl(first, last, comp);
}

template <typename Iterator>
void stable_sort(Iterator first, Iterator last) {
    aces::stable_sort(first, last, std::less<>{});
}

// --- partial_sort (unstable, heap-based) ---
template <typename Iterator, typename Compare>
void partial_sort(Iterator first, Iterator middle, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::partial_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::partial_sort requires nothrow-move-assignable T");
    detail::partial_sort_impl(first, middle, last, comp);
}

template <typename Iterator>
void partial_sort(Iterator first, Iterator middle, Iterator last) {
    aces::partial_sort(first, middle, last, std::less<>{});
}

// --- nth_element (unstable, introselect) ---
template <typename Iterator, typename Compare>
void nth_element(Iterator first, Iterator nth, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::nth_element requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::nth_element requires nothrow-move-assignable T");
    detail::nth_element_impl(first, nth, last, comp);
}

template <typename Iterator>
void nth_element(Iterator first, Iterator nth, Iterator last) {
    aces::nth_element(first, nth, last, std::less<>{});
}

// --- release_buffer ---
template <typename T>
void release_buffer() {
    auto& buf = detail::get_shared_buffer<T>();
    std::vector<T>().swap(buf);  // guarantees the memory is returned to the allocator
}

// --- version ---
inline const char* version() {
    return ACES_VERSION_STRING;
}

} // namespace aces
