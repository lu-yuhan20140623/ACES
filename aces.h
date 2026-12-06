/**
 * ACES v1.24.6 — Almost-sorted Optimization Sorting Library
 * Header-only, C++17+, depends only on the standard library.
 *
 * Public API (namespace aces):
 *   sort(first, last [, comp])            — unstable, optimized for nearly-sorted data
 *   stable_sort(first, last [, comp])     — stable; 整型+默认 less 走 LSD 基数排序，
 *                                           其余走自然 run 归并（ping-pong 缓冲 + galloping）
 *   stable_sort_inplace(first, last [,comp]) — stable, 小缓冲原地归并（可传 0 退回零分配）
 *                                           另有 std::pmr::memory_resource* 版本（缓冲来自该资源）
 *   partial_sort(first, mid, last [, comp]) — heap-based, unstable
 *   nth_element(first, nth, last [, comp])  — introselect, unstable
 *   parallel_sort(first, last [, comp [, threads]])        — 多线程不稳定排序
 *   parallel_stable_sort(first, last [, comp [, threads]]) — 多线程稳定排序
 *   release_buffer<T>()                   — free thread-local buffer memory
 *   version()                             — version string
 *
 * C++20（ACES_CPLUSPLUS >= 202002L）另提供 ranges 重载，支持投影：
 *   sort(range [, comp] [, proj]) / stable_sort(range [, comp] [, proj]) /
 *   stable_sort_inplace(range [, comp] [, proj] [, buffer_bytes])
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
 * stable_sort() routing:
 *   已升序 → 返回 ｜ 严格递减 → reverse
 *   整型 + 默认 less：规模 ≤ 65536 或数据无结构（随机/重复密集/锯齿）→ LSD 基数排序
 *   其余（大数组且有结构 / 自定义比较器 / 非整型）→ 自然 run 归并 + ping-pong
 *   galloping 只在这一趟数据「有结构」时启用（逆序占比低或 run 数少）
 *   O(n) 缓冲分配失败 → stable_sort_inplace（小缓冲，仍失败则零分配）兜底
 *
 * stable_sort_inplace():
 *   默认最多 64 KB 小缓冲：任一侧能整段装进缓冲就线性归并，否则对半旋转递归；
 *   显式传 buffer_bytes = 0 时不分配内存，退化为纯旋转版（O(n log²n)）
 *
 * parallel_sort() / parallel_stable_sort() routing:
 *   规模 < PARALLEL_MIN_SIZE(256K) 或线程数收敛到 1 → 串行实现
 *   已升序 → 返回 ｜ 严格递减 → reverse
 *   pipe organ 类长 run 结构（采样 + run 计数确认）→ 自然 run 列表并行归并（长 run 不切开，
 *                                           碎 run 就地补齐，单对 run 内部按二分切分任务）
 *   无结构 + 整型默认 less → 并行 LSD 基数排序（每趟分片统计 + 分片散射）
 *   其余 → 分块各自串行排序 + 并行归并树（⌈log₂p⌉ 轮，ping-pong）
 *
 * Requirements on value type T:
 *   - random-access iterators (enforced via static_assert)
 *   - nothrow move constructible and assignable (enforced via static_assert)
 *   - sort / nth_element: copy constructible and assignable + default constructible
 *     (pivot sampling copies elements)
 *   - stable_sort: default constructible (temporary buffer)
 *   - contiguous storage. 非连续区间（如 std::deque）或长度超过 INT_MAX，
 *     以及比较器内重入 aces 调用时，入口自动回落到 std::sort / std::stable_sort。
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
#include <climits>
#include <memory>
#include <memory_resource>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include <new>
#include <stdexcept>
#include <functional>
#include <thread>
#include <mutex>
#include <exception>

// MSVC 默认把 __cplusplus 报成 199711L，即使实际使用 C++17/20；_MSVC_LANG
// 才是可靠的语言版本宏。统一成 ACES_CPLUSPLUS 供本头文件与测试代码使用。
#if defined(_MSVC_LANG)
#define ACES_CPLUSPLUS _MSVC_LANG
#else
#define ACES_CPLUSPLUS __cplusplus
#endif

#if ACES_CPLUSPLUS >= 202002L
#include <ranges>
#endif

#if ACES_CPLUSPLUS < 201703L
#error "aces.h requires C++17 or later"
#endif

// ==================== Version ====================
#define ACES_VERSION_MAJOR   1
#define ACES_VERSION_MINOR   24
#define ACES_VERSION_PATCH    6
#define ACES_VERSION_STRING "1.24.6"
#define ACES_BUILD_DATE      __DATE__

namespace aces {

// ==================== Public tunable constants ====================
inline constexpr int INSERTION_SORT_THRESHOLD   = 24;
inline constexpr int STABLE_INSERTION_THRESHOLD  = 16;
inline constexpr int STABLE_RADIX_MIN_N          = 1024;
inline constexpr int STABLE_RADIX_SMALL_N        = 65536;
inline constexpr std::size_t STABLE_INPLACE_BUFFER_BYTES = 64 * 1024;
inline constexpr int MAX_STACK_DEPTH             = 128;
inline constexpr int BAD_PARTITION_LIMIT         = 3;
inline constexpr int NINETHER_THRESHOLD          = 128;
inline constexpr int CHECK_LIMIT                 = 200;
inline constexpr int TREND_THRESHOLD             = 50;
inline constexpr int HIGH_ORDER_THRESHOLD         = 80;

// stable_sort 的结构判定阈值
inline constexpr double STABLE_NEAR_DESCENT_LIMIT  = 0.125;  // 近有序：逆序相邻对占比
inline constexpr double STABLE_GALLOP_DESCENT_LIMIT = 0.30;  // 归并时启用 galloping 的上限
inline constexpr int STABLE_RUN_GATE_DIVISOR       = 16;     // run 数上限 = n / 16

// 并行接口的规模门槛：低于 PARALLEL_MIN_SIZE 直接走串行实现（线程创建与归并树
// 的固定开销在小数组上得不偿失）；每个工作线程至少分到 PARALLEL_MIN_CHUNK 个元素，
// 线程数随规模收敛，避免「线程创建 2 ms、排序 1 ms」的倒挂。
inline constexpr int PARALLEL_MIN_SIZE            = 1 << 18;
inline constexpr int PARALLEL_MIN_CHUNK           = 1 << 17;
inline constexpr int PARALLEL_MAX_THREADS         = 64;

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

// ==================== 入口契约检查 ====================
// has_contiguous_reference: 内部的基数排序、ping-pong 归并、DNF 划分都直接对
// &*first 做指针运算，因此要求 *it 是真正的 T&。std::deque 虽然解引用为 T&，
// 但存储分段；std::vector<bool> 解引用为右值代理，取地址甚至无法编译。
// 两类情况都在入口用 if constexpr 回流到 std 实现，不再实例化内部模板。
template <typename Iterator>
struct has_contiguous_reference {
    using T = typename std::iterator_traits<Iterator>::value_type;
    using Ref = typename std::iterator_traits<Iterator>::reference;
    static constexpr bool value =
        std::is_lvalue_reference<Ref>::value
        && std::is_same<typename std::remove_cv<
                            typename std::remove_reference<Ref>::type>::type,
                        typename std::remove_cv<T>::type>::value;
};

template <typename Iterator>
inline constexpr bool has_contiguous_reference_v = has_contiguous_reference<Iterator>::value;

// is_contiguous: 在 has_contiguous_reference 已保证「能取 T*」的前提下，
// 再判断 [first, last) 是不是一段连续内存（排除 std::deque）。
template <typename Iterator>
bool is_contiguous(Iterator first, Iterator last) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    const std::ptrdiff_t n = last - first;
    if (n <= 1) return true;   // 空区间或单元素不取地址
    const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(std::addressof(*first));
    const std::uintptr_t hi = reinterpret_cast<std::uintptr_t>(std::addressof(*(last - 1)));
    return (hi - lo) == static_cast<std::uintptr_t>(
        (n - 1) * static_cast<std::ptrdiff_t>(sizeof(T)));
}

// 可重入保护：缓冲是 thread_local 的。若用户在比较器里再次调用 aces::sort /
// aces::stable_sort，内层会复用（甚至扩容）同一块缓冲，使外层持有的指针失效。
// 入口用 depth 计数记录「本线程是否已在 aces 调用中」，嵌套调用一律回落 std 实现。
inline int& sort_depth() {
    thread_local int depth = 0;
    return depth;
}

struct sort_depth_guard {
    sort_depth_guard() noexcept  { ++sort_depth(); }
    ~sort_depth_guard() noexcept { --sort_depth(); }
    sort_depth_guard(const sort_depth_guard&) = delete;
    sort_depth_guard& operator=(const sort_depth_guard&) = delete;
};

#if ACES_CPLUSPLUS >= 202002L
// ranges 重载把「比较器 + 投影」包装成一个普通二元比较器，供内部实现复用。
template <typename Compare, typename Proj>
struct projected_compare {
    Compare comp;
    Proj proj;
    template <typename A, typename B>
    bool operator()(const A& a, const B& b) {
        return comp(std::invoke(proj, a), std::invoke(proj, b));
    }
};

// 恒等投影 + 默认 less 时无需包装比较器：直接调用迭代器重载才能保留
// use_stable_radix<Compare> 的整型 LSD 快路径。包装后比较器类型变成
// projected_compare，即使语义完全相同也会被基数判据拒绝。
template <typename Range, typename Compare, typename Proj>
inline constexpr bool ranges_pass_through_v =
    std::is_same<std::decay_t<Proj>, std::identity>::value
    && (std::is_same<std::decay_t<Compare>, std::less<>>::value
        || std::is_same<std::decay_t<Compare>,
                        std::less<std::ranges::range_value_t<Range>>>::value);

template <typename Range, typename Compare, typename Proj>
auto make_range_compare(Compare comp, Proj proj) {
    if constexpr (ranges_pass_through_v<Range, Compare, Proj>) {
        return comp;   // 保留 std::less<> 原类型，让基数路由生效
    } else {
        return projected_compare<Compare, Proj>{comp, proj};
    }
}
#endif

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

// insertion_sort_bounded: 带左端边界检查的插入排序（区间最左块使用）
template <typename Iterator, typename Compare>
void insertion_sort_bounded(Iterator first, Iterator last, Compare comp) {
    if (last - first <= 1) return;
    for (auto cur = first + 1; cur != last; ++cur) {
        auto sift = cur, sift_1 = cur - 1;
        if (comp(*sift, *sift_1)) {
            auto tmp = std::move(*sift);
            do { *sift-- = std::move(*sift_1); }
            while (sift != first && comp(tmp, *--sift_1));
            *sift = std::move(tmp);
        }
    }
}

// unguarded_insertion_sort: 无哨兵插入排序。
// 前提：first 左侧紧邻处存在一个不大于区间内所有元素的哨兵。pdqsort 的划分保证：
// 右侧区间的左邻是 pivot，左侧区间的左邻继承父区间的哨兵，故只有最左块需要边界检查。
template <typename Iterator, typename Compare>
void unguarded_insertion_sort(Iterator first, Iterator last, Compare comp) {
    if (last - first <= 1) return;
    for (auto cur = first + 1; cur != last; ++cur) {
        unguarded_linear_insert(cur, comp);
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

// 控制流采用「小的递归、大的循环」（尾递归消除）：递归只走较小的一侧，
// 深度不超过 log2(n)，无需显式栈；最左块用带边界插入，其余块用无哨兵插入。
template <typename Iterator, typename Compare>
void pdqsort_two_way_loop(Iterator begin, Iterator end, Compare comp,
                          int bad_allowed, bool leftmost) {
    while (true) {
        int n = (int)(end - begin);
        if (n <= INSERTION_SORT_THRESHOLD) {
            if (leftmost) insertion_sort_bounded(begin, end, comp);
            else          unguarded_insertion_sort(begin, end, comp);
            return;
        }

        int s2 = n / 2;
        if (n >= NINETHER_THRESHOLD) {
            sort3_iter(begin, begin + s2 / 2, begin + s2, comp);
            sort3_iter(begin + s2 + 1, begin + s2 + (n - s2) / 2, end - 1, comp);
            sort3_iter(begin + s2, begin + s2 / 2, begin + s2 + (n - s2) / 2, comp);
            std::iter_swap(begin, begin + s2);
        } else {
            sort3_iter(begin + s2, begin, end - 1, comp);
        }

        auto [pivot_pos, already_partitioned] = partition_two_way(begin, end, comp);
        int left_size = (int)(pivot_pos - begin);
        int right_size = (int)(end - (pivot_pos + 1));

        if (already_partitioned
            && partial_insertion_sort(begin, pivot_pos, comp)
            && partial_insertion_sort(pivot_pos + 1, end, comp)) {
            return;
        }

        if (left_size < n / 8 || right_size < n / 8) {
            if (--bad_allowed == 0) {
                heap_sort(begin, end, comp);
                return;
            }
            // 坏划分后打乱采样位置，避免下次仍取到同样差的 pivot
            if (left_size >= INSERTION_SORT_THRESHOLD) {
                std::iter_swap(begin, begin + left_size / 4);
                std::iter_swap(pivot_pos - 1, pivot_pos - left_size / 6);
                if (left_size > NINETHER_THRESHOLD)
                    std::iter_swap(begin + 1, begin + left_size / 10);
            }
            if (right_size >= INSERTION_SORT_THRESHOLD) {
                std::iter_swap(pivot_pos + 1, pivot_pos + 1 + right_size / 4);
                std::iter_swap(end - 1, end - 1 - right_size / 6);
                if (right_size > NINETHER_THRESHOLD)
                    std::iter_swap(end - 2, end - 2 - right_size / 10);
            }
        }

        if (left_size < right_size) {
            pdqsort_two_way_loop(begin, pivot_pos, comp, bad_allowed, leftmost);
            begin = pivot_pos + 1;
            leftmost = false;
        } else {
            pdqsort_two_way_loop(pivot_pos + 1, end, comp, bad_allowed, false);
            end = pivot_pos;
        }
    }
}

template <typename Iterator, typename Compare>
void pdqsort_two_way(Iterator first, Iterator last, Compare comp) {
    int n = (int)(last - first);
    if (n <= 1) return;
    int bad_allowed = 0;
    for (int t = n; t > 0; t >>= 1) ++bad_allowed;
    pdqsort_two_way_loop(first, last, comp, bad_allowed, true);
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

// ==================== 11. Stable sort (bottom-up merge + ping-pong) ====================
//
// 设计要点（与原「递归 + 每次搬回」实现相比）：
//   1. 自底向上归并，无递归调用开销；
//   2. ping-pong：相邻两轮在「主数组」与「缓冲」之间交替，每轮访存 2n（原实现每层 3n：
//      写缓冲 + 读缓冲 + 写回原数组），末轮若落在缓冲才整体搬回一次；
//   3. 两块若已整体就序（左块最大 <= 右块最小）直接搬运，不做逐个比较；
//   4. 严格递减数据整体 reverse —— 稳定排序语义安全的前提是「无相等元素」，扫描时判定。

// already_sorted: O(n) 升序检查，可被向量化（单一 OR 归约），是快路径的关键
template <typename Iterator, typename Compare>
bool already_sorted(Iterator first, Iterator last, Compare comp) {
    for (auto it = first + 1; it != last; ++it) {
        if (comp(*it, *(it - 1))) return false;
    }
    return true;
}

// strictly_descending: O(n) 严格递减检查（无相等元素，故整体 reverse 保持稳定语义）
template <typename Iterator, typename Compare>
bool strictly_descending(Iterator first, Iterator last, Compare comp) {
    for (auto it = first + 1; it != last; ++it) {
        if (!comp(*it, *(it - 1))) return false;
    }
    return true;
}

// merge_run: 稳定归并 [first,mid) 与 [mid,last)，结果写入 dest（不搬回）
// 连续从一侧取走 MIN_GALLOP 个元素后切换为 galloping 模式：用一次二分查出
// 「这一侧还有多少元素可以连续取走」，整段搬运。超长有序段（pipe organ 的上升段、
// 近有序数据的空隙）因此从逐元素比较降为 O(log n)，这是相对 timsort 的关键补齐。
inline constexpr int MERGE_MIN_GALLOP = 7;

template <typename ValueType, typename Compare>
void merge_run(ValueType* first, ValueType* mid, ValueType* last,
               ValueType* dest, bool gallop, Compare comp) {
    if (!comp(*mid, *(mid - 1))) {          // 左块最大 <= 右块最小，整体已就序
        std::move(first, last, dest);
        return;
    }
    ValueType* left  = first;
    ValueType* right = mid;

    const int len1 = (int)(mid - first);
    const int len2 = (int)(last - mid);
    if (!gallop && len1 <= 3 * len2 && len2 <= 3 * len1) {
        while (left != mid && right != last) {
            if (!comp(*right, *left)) *dest++ = std::move(*left++);   // 相等先取左，保稳定
            else                      *dest++ = std::move(*right++);
        }
        if (left  != mid)  std::move(left,  mid,  dest);
        if (right != last) std::move(right, last, dest);
        return;
    }

    int left_wins  = 0;
    int right_wins = 0;

    while (left != mid && right != last) {
        if (!comp(*right, *left)) {
            // 相等时先取左块，保证稳定性
            *dest++ = std::move(*left++);
            ++left_wins;
            right_wins = 0;
            if (left_wins >= MERGE_MIN_GALLOP) {
                // 左块中所有 <= 右块当前元素的都该先输出（相等也取左）
                ValueType* stop = std::upper_bound(left, mid, *right, comp);
                std::move(left, stop, dest);
                dest += stop - left;
                left  = stop;
                left_wins = 0;
            }
        } else {
            *dest++ = std::move(*right++);
            ++right_wins;
            left_wins = 0;
            if (right_wins >= MERGE_MIN_GALLOP) {
                // 右块中所有 < 左块当前元素的都该先输出（相等仍取左）
                ValueType* stop = std::lower_bound(right, last, *left, comp);
                std::move(right, stop, dest);
                dest += stop - right;
                right  = stop;
                right_wins = 0;
            }
        }
    }
    if (left  != mid)  std::move(left,  mid,  dest);
    if (right != last) std::move(right, last, dest);
}

// ==================== 11a. Stable run detection + ping-pong merge ====================
// 旧实现按固定块宽（24）两两归并，与数据形态无关：pipe organ 这种「两个超长 run」
// 也要做 log2(n/24) ≈ 17 轮全量搬运。改为先扫出自然 run，再按 run 两两归并，
// 上面那种数据只剩 1 轮，近有序数据也会因为 run 变长而大幅减少轮数。
//
// 稳定性：升序 run 允许相等元素直接保留；只有「严格递减」的 run 才整体 reverse，
// 此时 run 内不存在相等元素，反转不会交换任何等价元素的相对次序。

// detect_stable_runs: 扫描出自然 run；短于 MIN_RUN 的用二分插入补齐（已有序的前缀
// 不会做多余移动）。run_ends 预先 reserve，避免扫描中途分配失败。
template <typename ValueType, typename Compare>
void detect_stable_runs(ValueType* base, int n, std::vector<int>& run_ends, Compare comp) {
    const int min_run = STABLE_INSERTION_THRESHOLD;
    int i = 0;
    while (i < n) {
        int j = i + 1;
        if (j < n) {
            if (comp(base[j], base[i])) {
                while (j < n && comp(base[j], base[j - 1])) ++j;   // 严格递减
                std::reverse(base + i, base + j);
            } else {
                while (j < n && !comp(base[j], base[j - 1])) ++j;  // 非降序（相等不断）
            }
        }
        if (j - i < min_run) {
            int e = (i + min_run < n) ? i + min_run : n;
            if (e - i > 1) binary_insertion_sort(base + i, base + e, comp);
            j = e;
        }
        run_ends.push_back(j);
        i = j;
    }
}

// stable_merge_runs: 相邻 run 两两归并，方向在 base / buffer 之间交替（每轮 2n 访存）
template <typename ValueType, typename Compare>
void stable_merge_runs(ValueType* base, int n, ValueType* buffer,
                       std::vector<int>& run_ends, bool gallop, Compare comp) {
    ValueType* src = base;
    ValueType* dst = buffer;
    bool in_place = true;

    std::vector<int> next;
    next.reserve(run_ends.size() / 2 + 1);

    while (run_ends.size() > 1) {
        next.clear();
        for (size_t k = 0; k < run_ends.size(); k += 2) {
            int start = (k == 0) ? 0 : run_ends[k - 1];
            int mid   = run_ends[k];
            int end   = (k + 1 < run_ends.size()) ? run_ends[k + 1] : n;
            if (mid >= end) std::move(src + start, src + end, dst + start);   // 奇数尾块
            else            merge_run(src + start, src + mid, src + end, dst + start, gallop, comp);
            next.push_back(end);
        }
        run_ends.swap(next);
        std::swap(src, dst);
        in_place = !in_place;
    }
    if (!in_place) std::move(src, src + n, base);   // 结果落在缓冲，搬回
}

// ==================== 11b. Stable radix sort (LSD, integral keys only) ====================
//
// 仅用于「整型 + 默认 less」：LSD 基数排序是稳定的（同键保持原始相对顺序），
// 且整数键只需少数几趟「计数 → 前缀和 → 散射」，没有比较分支，实测远快于归并。
//
// 两处关键优化：
//   1. 11 位数字（32 位键只需 3 趟，而非 8 位的 4 趟）；
//   2. 一趟读把「所有趟」的桶计数都统计好，省掉后几趟的独立计数读；
//   3. 某趟若全部键落在同一个桶（值域很窄，如只有 10 种取值），该趟是恒等变换，跳过。

// 整型的「数值序 ⇒ 无符号二进制序」映射：signed 需翻转最高位，负数才排在正数之前
template <typename T>
inline auto radix_key(T value) {
    using U = typename std::make_unsigned<T>::type;
    U key = static_cast<U>(value);
    if constexpr (std::is_signed<T>::value) {
        key ^= static_cast<U>(U(1) << (sizeof(T) * 8 - 1));
    }
    return key;
}

template <typename T>
void radix_sort_stable(T* base, int n, T* buffer) {
    constexpr int TOTAL_BITS = sizeof(T) * 8;
    constexpr int RADIX_BITS = (TOTAL_BITS <= 32) ? 11 : 8;
    constexpr int RADIX_SIZE = 1 << RADIX_BITS;
    constexpr int MASK       = RADIX_SIZE - 1;
    constexpr int PASSES     = (TOTAL_BITS + RADIX_BITS - 1) / RADIX_BITS;

    int counts[PASSES][RADIX_SIZE];
    std::memset(counts, 0, sizeof(counts));

    for (int i = 0; i < n; ++i) {           // 单趟读，统计全部趟
        auto key = radix_key(base[i]);
        for (int d = 0; d < PASSES; ++d) {
            ++counts[d][(key >> (d * RADIX_BITS)) & MASK];
        }
    }

    T* src = base;
    T* dst = buffer;
    for (int d = 0; d < PASSES; ++d) {
        int* c = counts[d];
        int occupied = 0;
        for (int b = 0; b < RADIX_SIZE; ++b) occupied += (c[b] != 0);
        if (occupied <= 1) continue;        // 该位无区分度，跳过这一趟

        int sum = 0;
        for (int b = 0; b < RADIX_SIZE; ++b) {
            int t = c[b];
            c[b] = sum;
            sum += t;
        }
        const int shift = d * RADIX_BITS;
        for (int i = 0; i < n; ++i) {       // 从左到右散射 ⇒ 稳定
            dst[c[(radix_key(src[i]) >> shift) & MASK]++] = src[i];
        }
        std::swap(src, dst);                 // ping-pong
    }
    if (src != base) std::move(src, src + n, base);
}

// 基数路径的启用条件：整型（bool 除外）+ 默认 less
template <typename T, typename Compare>
struct use_stable_radix
    : std::integral_constant<bool,
          std::is_integral<T>::value
          && !std::is_same<T, bool>::value
          && (std::is_same<Compare, std::less<>>::value
              || std::is_same<Compare, std::less<T>>::value)> {};

// ==================== 11c. Stable routing heuristics ====================
//
// 基数排序的成本与数据形态无关（固定几趟），而归并在「有结构」的数据上（近有序、
// pipe organ 这类长单调段）显著更快；所以先用极低成本采样判断要不要走归并。
//
// sampled_descent_ratio: 均匀采样 1024 个相邻对，估计「逆序相邻对」占比。
//   近有序数据极低（1% 交换 ≈ 2%，0.1% 交换 ≈ 0.2%），随机/重复/锯齿 ≈ 37%~50%。
template <typename Iterator, typename Compare>
double sampled_descent_ratio(Iterator first, int n, Compare comp) {
    int samples = 1024;
    if (samples > n - 1) samples = n - 1;
    if (samples < 1) return 0.0;

    int stride = (n - 1) / samples;   // >= 1
    int descents = 0;
    for (int s = 0; s < samples; ++s) {
        int i = 1 + s * stride;
        if (i >= n) break;
        if (comp(first[i], first[i - 1])) ++descents;
    }
    return (double)descents / samples;
}

// near_sorted_verified: 采样判为近有序后，做一次全量复核，逆序对比例一旦超过阈值
// 立即返回 false。这是对抗「只修改采样点」的关键——把采样点逐个修成升序的随机数据
// 在前几百个元素内就会因前缀逆序比例超限而失败；真实近有序数据才会走完整段扫描，
// 其成本与随后的归并同量级。
template <typename Iterator, typename Compare>
bool near_sorted_verified(Iterator first, int n, Compare comp, double limit) {
    // 逐前缀判定：一旦当前前缀的逆序比例明确超限即返回 false。
    // 旧写法只在 descents > limit*n 时才退出，随机数据要扫过约 25% 的数组才失败，
    // 对抗场景下凭空多出一段可观的扫描开销；改为按比例随下标收紧后，
    // 随机数据在几百个元素内就会被拒绝。余量 +64 用于吸收小样本波动，
    // 保证真实近有序数据（逆序比例远低于 limit）不会被前缀判定误杀。
    int descents = 0;
    for (int i = 1; i < n; ++i) {
        if (comp(first[i], first[i - 1])) {
            ++descents;
            if ((double)descents > limit * (double)i + 64.0) return false;
        }
    }
    return true;
}

// looks_like_pipe_organ: 中点之后的 200 个相邻对里下降占比 > 0.6。与 sort 路径同一判据，
// 但这里只作为「候选」——真正决定走不走归并由随后的 run 统计确认（见 stable_merge_attempt）。
template <typename Iterator, typename Compare>
bool looks_like_pipe_organ(Iterator first, int n, Compare comp) {
    int total = 0, dec = 0;
    for (int i = n / 2 + 1; i < n && total < CHECK_LIMIT; ++i, ++total) {
        if (comp(first[i], first[i - 1])) ++dec;
    }
    return total > 0 && (double)dec / total > 0.6;
}

// run_structure_gate: 只做「数 run」的纯扫描，不做插入排序。run 数超过 max_runs 时
// 立即返回 false，让调用方改走基数排序。
// 注意必须按「最大单调段」计数，而不是数逆序对：pipe organ 的整个下降段虽然含 n/2 个
// 逆序对，却只是一个 run；按逆序对计数会把这类结构化数据误判成碎 run。
template <typename ValueType, typename Compare>
bool run_structure_gate(ValueType* base, int n, int max_runs, Compare comp) {
    int runs = 0;
    int i = 1;
    while (i < n) {
        if (comp(base[i], base[i - 1])) {
            while (i < n && comp(base[i], base[i - 1])) ++i;
        } else {
            while (i < n && !comp(base[i], base[i - 1])) ++i;
        }
        if (++runs > max_runs) return false;
    }
    return true;
}

// run_structure_gate 的采样版：按固定步长扫描，O(n / stride) 内区分「极少数长 run」
// （pipe organ）与「碎 run」（扰动 pipe organ）。用于并行入口的前置判断——完整扫描
// 10M 元素的代价（~4 ms）在 pipe organ 这种 O(n) 路径上占比过高。
template <typename ValueType, typename Compare>
bool run_structure_gate_sampled(ValueType* base, int n, int max_runs, Compare comp) {
    const int stride = 256;
    int runs = 1;
    int prev = -1;
    for (int i = stride; i < n; i += stride) {
        const int dir = comp(base[i], base[i - stride]) ? 1 : 0;
        if (prev >= 0 && dir != prev) ++runs;
        prev = dir;
        if (runs > max_runs) return false;
    }
    return true;
}

// ==================== 11d. In-place stable merge sort ====================
//
// 两种运行方式，语义相同：
//   · 小缓冲（默认）：从 thread_local 缓冲取至多 STABLE_INPLACE_BUFFER_BYTES 字节交给
//     merge_adaptive。合并时任一侧能整段装进缓冲就直接归并，否则从较长一侧切半、在另
//     一侧二分、旋转后递归——旋转只发生在「两侧都超过缓冲」的上层，比较与移动回到
//     O(n log n) 量级（纯旋转版是 O(n log²n)）。
//   · 零分配（缓冲申请失败或显式传 0）：纯旋转的递归原地归并，额外空间只有调用栈。
// 稳定性：旋转版的切分点用 lower_bound（右半）/ upper_bound（左半），相等元素留在原侧；
// 缓冲归并在相等时先取左段（正向）或先取右段（反向）——两种方式都保持原有相对顺序。

// merge_adaptive: 稳定归并 [first,mid) 与 [mid,last)。
// buffer 可容纳 buffer_elems 个元素。任一侧长度不超过它时整段搬入缓冲、一次线性归并；
// 否则从较长一侧切半，在另一侧二分出切分点，旋转后递归到两个更小的同类问题。
template <typename T, typename Compare>
void merge_adaptive(T* first, T* mid, T* last, T* buffer, int buffer_elems, Compare comp) {
    if (first == mid || mid == last) return;
    if (!comp(*mid, *(mid - 1))) return;   // 两段已整体就位，直接返回

    const int len1 = (int)(mid - first);
    const int len2 = (int)(last - mid);

    if (len1 <= len2 && len1 <= buffer_elems) {
        // 左段搬进缓冲，正向归并；相等时先取左段 ⇒ 稳定
        std::move(first, mid, buffer);
        T* src1 = buffer;
        T* end1 = buffer + len1;
        T* src2 = mid;
        T* out  = first;
        while (src1 != end1 && src2 != last) {
            if (!comp(*src2, *src1)) *out++ = std::move(*src1++);
            else                     *out++ = std::move(*src2++);
        }
        if (src1 != end1) std::move(src1, end1, out);
        return;
    }
    if (len2 <= buffer_elems) {
        // 右段搬进缓冲，反向归并；相等时先取右段 ⇒ 稳定
        std::move(mid, last, buffer);
        T* src1 = mid;             // 左段尾后
        T* src2 = buffer + len2;   // 缓冲尾后
        T* out  = last;
        while (src1 != first && src2 != buffer) {
            if (comp(*(src2 - 1), *(src1 - 1))) { --src1; *--out = std::move(*src1); }
            else                                { --src2; *--out = std::move(*src2); }
        }
        if (src2 != buffer) std::move(buffer, src2, out - (src2 - buffer));
        return;                    // 左段剩余的元素本就在原位
    }

    if (len1 > len2) {
        T* first_cut  = first + len1 / 2;
        // 右半中第一个不小于 *first_cut 的位置：相等的右半元素排在左半之后 ⇒ 稳定
        T* second_cut = std::lower_bound(mid, last, *first_cut, comp);
        T* new_mid = std::rotate(first_cut, mid, second_cut);
        merge_adaptive(first, first_cut, new_mid, buffer, buffer_elems, comp);
        merge_adaptive(new_mid, second_cut, last, buffer, buffer_elems, comp);
    } else {
        T* second_cut = mid + len2 / 2;
        // 左半中第一个大于 *second_cut 的位置：相等的左半元素排在右半之前 ⇒ 稳定
        T* first_cut  = std::upper_bound(first, mid, *second_cut, comp);
        T* new_mid = std::rotate(first_cut, mid, second_cut);
        merge_adaptive(first, first_cut, new_mid, buffer, buffer_elems, comp);
        merge_adaptive(new_mid, second_cut, last, buffer, buffer_elems, comp);
    }
}

// inplace_merge_no_buffer: 零分配的原地稳定归并 [first,mid) 与 [mid,last)
template <typename Iterator, typename Compare>
void inplace_merge_no_buffer(Iterator first, Iterator mid, Iterator last, Compare comp) {
    if (first == mid || mid == last) return;
    if (!comp(*mid, *(mid - 1))) return;   // 两段已整体就位，直接返回

    int len1 = (int)(mid - first);
    int len2 = (int)(last - mid);
    if (len1 + len2 == 2) {
        if (comp(*mid, *first)) std::iter_swap(first, mid);
        return;
    }

    // 从较长的一侧切半，再在另一侧二分出对应的切分点：两段旋转后，各自的
    // 「前半」与对方的「前半」构成两个规模减半的同类子问题。
    Iterator first_cut  = first;
    Iterator second_cut = mid;
    int len11 = 0, len22 = 0;
    if (len1 > len2) {
        len11 = len1 / 2;
        first_cut += len11;
        // 右半中第一个不小于 *first_cut 的位置：相等的右半元素排在左半之后 ⇒ 稳定
        second_cut = std::lower_bound(mid, last, *first_cut, comp);
        len22 = (int)(second_cut - mid);
    } else {
        len22 = len2 / 2;
        second_cut += len22;
        // 左半中第一个大于 *second_cut 的位置：相等的左半元素排在右半之前 ⇒ 稳定
        first_cut = std::upper_bound(first, mid, *second_cut, comp);
        len11 = (int)(first_cut - first);
    }

    Iterator new_mid = std::rotate(first_cut, mid, second_cut);
    inplace_merge_no_buffer(first, first_cut, new_mid, comp);
    inplace_merge_no_buffer(new_mid, second_cut, last, comp);
}

template <typename Iterator, typename Compare>
void inplace_stable_impl(Iterator first, Iterator last, Compare comp) {
    int n = (int)(last - first);
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);   // 稳定插入排序，不分配
        return;
    }
    Iterator mid = first + n / 2;
    inplace_stable_impl(first, mid, comp);
    inplace_stable_impl(mid, last, comp);
    inplace_merge_no_buffer(first, mid, last, comp);
}

// inplace_stable_buffered_impl: 同样的分治，合并交给 merge_adaptive（有块小缓冲）
template <typename T, typename Compare>
void inplace_stable_buffered_impl(T* first, T* last, T* buffer, int buffer_elems, Compare comp) {
    int n = (int)(last - first);
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);
        return;
    }
    T* mid = first + n / 2;
    inplace_stable_buffered_impl(first, mid, buffer, buffer_elems, comp);
    inplace_stable_buffered_impl(mid, last, buffer, buffer_elems, comp);
    merge_adaptive(first, mid, last, buffer, buffer_elems, comp);
}

// stable_sort_inplace_impl: 与前缀相同的两条快路径（已升序 / 严格递减），
// 之后优先用「至多 buffer_bytes 字节」的小缓冲归并；缓冲拿不到（分配失败或预算为 0）
// 就退回纯旋转的零分配版本。严格递减整体 reverse 不影响稳定性（此时无相等元素）。
template <typename Iterator, typename Compare>
void stable_sort_inplace_impl(Iterator first, Iterator last, Compare comp,
                              std::size_t buffer_bytes = STABLE_INPLACE_BUFFER_BYTES) {
    int n = (int)(last - first);
    if (n <= 1) return;
    if (already_sorted(first, last, comp)) return;
    if (strictly_descending(first, last, comp)) {
        std::reverse(first, last);
        return;
    }
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);
        return;
    }

    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    // 缓冲只需覆盖「合并时较小的一侧」，上限取 n/2 与字节预算的较小值，再大也用不到
    const int cap = (int)std::min<std::size_t>(
        static_cast<std::size_t>(n / 2), buffer_bytes / sizeof(ValueType));
    if (cap > 0) {
        ValueType* buffer = get_or_alloc_buffer<ValueType>(cap);
        if (buffer) {
            ValueType* base = &*first;
            inplace_stable_buffered_impl(base, base + n, buffer, cap, comp);
            return;
        }
    }
    inplace_stable_impl(first, last, comp);   // 零分配兜底
}

// stable_sort_inplace_pmr_impl: 与 stable_sort_inplace_impl 相同的分治，但缓冲来自
// 调用方给定的 memory_resource（std::pmr::vector 负责构造/析构与异常清理）。
// 资源分配失败同样退到零分配版本，不把异常抛给调用方。
template <typename Iterator, typename Compare>
void stable_sort_inplace_pmr_impl(Iterator first, Iterator last, Compare comp,
                                  std::size_t buffer_bytes, std::pmr::memory_resource* mr) {
    int n = (int)(last - first);
    if (n <= 1) return;
    if (already_sorted(first, last, comp)) return;
    if (strictly_descending(first, last, comp)) {
        std::reverse(first, last);
        return;
    }
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);
        return;
    }

    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    const int cap = (int)std::min<std::size_t>(
        static_cast<std::size_t>(n / 2), buffer_bytes / sizeof(ValueType));
    if (cap > 0) {
        try {
            std::pmr::vector<ValueType> buffer(static_cast<std::size_t>(cap), mr);
            ValueType* base = &*first;
            inplace_stable_buffered_impl(base, base + n, buffer.data(), cap, comp);
            return;
        } catch (const std::bad_alloc&) {
        } catch (const std::length_error&) {
        }
    }
    inplace_stable_impl(first, last, comp);
}

// stable_merge_attempt: 扫描自然 run（短 run 用二分插入补齐）后归并。返回 true 表示已完成。
//   allow_decline = true  → 先过 run 结构闸门，碎 run 场景返回 false 交给基数排序
//   allow_decline = false → 没有基数排序可用（非整型/自定义比较器），无条件归并
// 判定基于真实的 run 计数而非采样，这是抗欺骗的关键：伪造采样点改不了 run 数。
template <typename ValueType, typename Compare>
bool stable_merge_attempt(ValueType* base, int n, ValueType* buffer,
                          Compare comp, bool allow_decline) {
    // n/16 仍远低于随机数据的约 n/2 个 run，但能让「1% 扰动的 pipe organ」
    // （约 n/25 个 run）进入归并；旧阈值 n/32 会把它们错送进基数路径。
    if (allow_decline && !run_structure_gate(base, n, n / STABLE_RUN_GATE_DIVISOR, comp)) return false;

    // galloping 用二分整段搬运同侧连续元素，对结构化数据（近有序、长 run、成簇相等值）
    // 收益很大；但随机数据里连续取自同一侧的情况罕见，逐元素的计数只是纯开销。
    // 两个廉价信号决定这趟归并是否启用：
    //   1. 逆序相邻对占比 —— 近有序 / 锯齿（成簇相等值）明显偏低，随机与均匀重复≈0.5；
    //   2. run 数 —— 长 run（pipe organ 及其扰动）会给出极少的 run，而随机数据
    //     经短 run 补齐后约为 n/16。
    // 采样必须在 detect_stable_runs 之前做：它会把每个短块就地排好，之后再采样
    // 几乎全落在块内，逆序比例恒接近 0，闸门就失去意义了。
    bool gallop = sampled_descent_ratio(base, n, comp) < STABLE_GALLOP_DESCENT_LIMIT;

    std::vector<int> run_ends;
    try {
        run_ends.reserve(n / STABLE_INSERTION_THRESHOLD + 2);
        detect_stable_runs(base, n, run_ends, comp);
    } catch (const std::bad_alloc&) {
        if (!allow_decline) stable_sort_inplace_impl(base, base + n, comp);
        return !allow_decline;
    } catch (const std::length_error&) {
        if (!allow_decline) stable_sort_inplace_impl(base, base + n, comp);
        return !allow_decline;
    }

    if (run_ends.size() <= 1) return true;   // 单 run = 已有序

    if (!gallop && (int)run_ends.size() <= n / 24) gallop = true;   // 长 run ⇒ 值得 galloping

    stable_merge_runs(base, n, buffer, run_ends, gallop, comp);
    return true;
}

// stable_sort_impl: stable router
//   1. 已升序 → 直接返回；严格递减 → 整体 reverse（无相等元素，稳定语义安全）
//   2. 近有序（采样 + 全量复核）或 pipe organ → 自然 run 归并（run 统计不达标则退回基数）
//   3. 整型 + 默认 less 的其余情形 → 基数排序
//   4. 其余值类型 / 比较器 → 自然 run 归并（无基数排序可用）
template <typename Iterator, typename Compare>
void stable_sort_impl(Iterator first, Iterator last, Compare comp) {
    int n = last - first;
    if (n <= 1) return;
    if (n <= STABLE_INSERTION_THRESHOLD) {
        binary_insertion_sort(first, last, comp);
        return;
    }

    // 升序检查只有单一归约，可向量化；它是「已排序」快路径的关键，必须单独先做
    if (already_sorted(first, last, comp)) return;

    // 采样极廉价；只有全部采样对都逆序时才有必要做完整的严格递减校验
    double descents = sampled_descent_ratio(first, n, comp);
    if (descents > 0.999) {
        if (strictly_descending(first, last, comp)) {
            std::reverse(first, last);
            return;
        }
    }

    using ValueType = typename std::iterator_traits<Iterator>::value_type;

    ValueType* buffer = get_or_alloc_buffer<ValueType>(n);
    if (!buffer) {
        stable_sort_inplace_impl(first, last, comp);  // 分配失败 → 小缓冲/零分配的原地稳定排序
        return;
    }

    if constexpr (use_stable_radix<ValueType, Compare>::value) {
        // 小数组直接走基数排序：固定的几趟散射比建 run 表更省
        if (n <= STABLE_RADIX_SMALL_N) {
            radix_sort_stable(&*first, n, buffer);
            return;
        }

        // 采样只用来「挑候选」，最终由 run 统计决定。两步配合下，伪造采样点或伪造
        // 单调前缀都骗不到归并：随机数据的 run 数约为 n/24，远超 n/64 这条线。
        bool near_sorted = (descents < STABLE_NEAR_DESCENT_LIMIT)
            && near_sorted_verified(first, n, comp, STABLE_NEAR_DESCENT_LIMIT);
        bool candidate = near_sorted || looks_like_pipe_organ(first, n, comp);

        bool merged = false;
        if (candidate) {
            // near_sorted_verified 已经做了全量逆序对复核，本身就是比 run 计数更强的
            // 结构证据；再过 run 闸门会把 1%~2% 扰动的近有序数据错送回基数路径。
            // 只有采样候选（pipe organ）才需要 run 闸门防误判。
            merged = stable_merge_attempt(&*first, n, buffer, comp, !near_sorted);
        }
        if (!merged) radix_sort_stable(&*first, n, buffer);
        return;
    }

    stable_merge_attempt(&*first, n, buffer, comp, false);
}

// ==================== 12. Parallel sort (chunk sort + merge tree) ====================
//
// 结构：把区间切成 p 段，每个线程用**串行最优路径**（pdqsort / 基数排序 / 自然 run
// 归并）排好自己那段，再在 p 段之间做 ⌈log₂p⌉ 轮两两归并。每轮内的各对归并读写
// 互不重叠，可以直接并行，因此不需要锁，也不需要线程池常驻。
//
// 为什么是归并树而不是并行快排：
//   - 归并树复用已有的稳定归并（相等先取左），stable / unstable 共用同一套骨架；
//   - 分块排序与归并都是顺序访存，对缓存和预取友好；
//   - 每轮 2n 次访存（ping-pong），轮数只有 log₂p，p=8 时归并本身的开销远小于
//     每个线程各自的排序开销。
//
// 稳定性：分块内保持稳定，归并使用「相等先取左」，因此整体稳定。

inline int resolve_parallel_threads(std::size_t requested, int n) {
    int hw = static_cast<int>(std::thread::hardware_concurrency());
    if (hw <= 0) hw = 1;
    int threads = (requested == 0)
        ? hw
        : static_cast<int>(std::min<std::size_t>(requested,
                                                 static_cast<std::size_t>(PARALLEL_MAX_THREADS)));
    if (threads < 1) threads = 1;
    if (threads > PARALLEL_MAX_THREADS) threads = PARALLEL_MAX_THREADS;

    // 每个线程至少要有 PARALLEL_MIN_CHUNK 个元素，否则线程开销盖过收益
    int by_work = n / PARALLEL_MIN_CHUNK;
    if (by_work < 1) by_work = 1;
    if (threads > by_work) threads = by_work;
    return threads;
}

// run_parallel_tasks: 把 [0, task_count) 的编号分片交给最多 threads 个线程执行。
// 主线程也承担一份。工作函数抛出的异常被捕获，join 之后在调用线程重新抛出，
// 与串行接口「比较器异常原样传播」的契约保持一致。线程创建失败时，未启动的分片
// 由主线程顺序补完，保证结果正确（只损失并行度）。
template <typename Fn>
void run_parallel_tasks(int task_count, int threads, Fn&& fn) {
    if (task_count <= 0) return;

    std::exception_ptr first_error;
    std::mutex error_mutex;

    auto guarded = [&](int index) noexcept {
        try {
            fn(index);
        } catch (...) {
            std::lock_guard<std::mutex> lock(error_mutex);
            if (!first_error) first_error = std::current_exception();
        }
    };

    int workers = std::min(threads, task_count);
    if (workers <= 1) {
        for (int i = 0; i < task_count; ++i) guarded(i);
        if (first_error) std::rethrow_exception(first_error);
        return;
    }

    std::vector<std::thread> pool;
    pool.reserve(static_cast<std::size_t>(workers - 1));
    int started = 0;
    for (int w = 1; w < workers; ++w) {
        try {
            pool.emplace_back([&, w] {
                for (int i = w; i < task_count; i += workers) guarded(i);
            });
            ++started;
        } catch (...) {
            break;   // 线程创建失败：剩余分片由主线程补完
        }
    }

    for (int i = 0; i < task_count; i += workers) guarded(i);
    for (int w = started + 1; w < workers; ++w) {
        for (int i = w; i < task_count; i += workers) guarded(i);
    }
    for (auto& t : pool) t.join();

    if (first_error) std::rethrow_exception(first_error);
}

// parallel_radix_sort_stable: 并行 LSD 基数排序（整型键专用，稳定）。
// 每一趟分三步：
//   1. 各线程统计自己分片内每个桶的计数（一遍读）；
//   2. 汇总出每趟的桶起始位置，并把每个线程的桶起点换算成「全局起点 + 前面分片之和」；
//   3. 各线程把自己的分片按桶散射到 dst（一遍读 + 一遍写）。
// 线程内从左到右散射、线程间按分片顺序排位，因此同键元素保持原始相对顺序。
// 所有趟共用一份 counts[threads][RADIX_SIZE]，每趟重新统计（散射后元素已跨分片）。
template <typename T>
void parallel_radix_sort_stable(T* base, int n, T* buffer, int threads) {
    constexpr int TOTAL_BITS = sizeof(T) * 8;
    constexpr int RADIX_BITS = (TOTAL_BITS <= 32) ? 11 : 8;
    constexpr int RADIX_SIZE = 1 << RADIX_BITS;
    constexpr int MASK       = RADIX_SIZE - 1;
    constexpr int PASSES     = (TOTAL_BITS + RADIX_BITS - 1) / RADIX_BITS;

    // 分片边界：尽量均分，保证每个线程的元素数接近 n / threads
    std::vector<int> start(static_cast<std::size_t>(threads) + 1);
    for (int w = 0; w <= threads; ++w) {
        start[w] = static_cast<int>(static_cast<long long>(n) * w / threads);
    }

    const std::size_t slots = static_cast<std::size_t>(threads) * RADIX_SIZE;
    std::vector<int> counts(slots, 0);
    std::vector<int> bucket_start(RADIX_SIZE, 0);
    std::vector<int> running(RADIX_SIZE, 0);

    T* src = base;
    T* dst = buffer;
    for (int d = 0; d < PASSES; ++d) {
        const int shift = d * RADIX_BITS;

        // 1. 各线程统计本地直方图
        run_parallel_tasks(threads, threads, [&](int w) {
            int* cnt = counts.data() + static_cast<std::size_t>(w) * RADIX_SIZE;
            std::memset(cnt, 0, sizeof(int) * RADIX_SIZE);
            for (int i = start[w]; i < start[w + 1]; ++i) {
                ++cnt[(radix_key(src[i]) >> shift) & MASK];
            }
        });

        // 2. 汇总：该位无区分度时整趟跳过（值域极窄的重复数据常见）
        int occupied = 0;
        for (int b = 0; b < RADIX_SIZE; ++b) {
            int sum = 0;
            for (int w = 0; w < threads; ++w) {
                sum += counts[static_cast<std::size_t>(w) * RADIX_SIZE + b];
            }
            bucket_start[b] = sum;
            if (sum != 0) ++occupied;
        }
        if (occupied <= 1) continue;

        int sum = 0;
        for (int b = 0; b < RADIX_SIZE; ++b) {
            const int total = bucket_start[b];
            bucket_start[b] = sum;   // 该桶在 dst 中的全局起点
            sum += total;
        }
        running = bucket_start;
        for (int w = 0; w < threads; ++w) {
            int* cnt = counts.data() + static_cast<std::size_t>(w) * RADIX_SIZE;
            for (int b = 0; b < RADIX_SIZE; ++b) {
                const int c = cnt[b];
                cnt[b] = running[b];   // 该线程在这个桶里的写起点
                running[b] += c;
            }
        }

        // 3. 各线程散射自己的分片
        run_parallel_tasks(threads, threads, [&](int w) {
            int* pos = counts.data() + static_cast<std::size_t>(w) * RADIX_SIZE;
            for (int i = start[w]; i < start[w + 1]; ++i) {
                const int b = (radix_key(src[i]) >> shift) & MASK;
                dst[pos[b]++] = src[i];
            }
        });

        std::swap(src, dst);
    }
    if (src != base) std::move(src, src + n, base);
}

// sampled_radix_passes: 采样估计真正需要做的基数趟数。值域很窄（大量重复值）时高位
// 数字的桶全落在同一格、整趟被跳过，串行基数排序实际只做 1 趟，已经贴着内存带宽上限；
// 此时并行的线程创建与分片统计只会倒挂，交回串行更划算。
template <typename T>
int sampled_radix_passes(const T* base, int n) {
    using U = typename std::make_unsigned<T>::type;
    constexpr int RADIX_BITS = (sizeof(T) * 8 <= 32) ? 11 : 8;

    const int samples = std::min(n, 1024);
    const int stride  = std::max(1, n / samples);
    U mn = radix_key(base[0]);
    U mx = mn;
    for (int i = stride; i < n; i += stride) {
        const U k = radix_key(base[i]);
        if (k < mn) mn = k;
        if (k > mx) mx = k;
    }
    U span = static_cast<U>(mx - mn);
    int bits = 0;
    while (span != 0) { ++bits; span = static_cast<U>(span >> 1); }
    return (bits + RADIX_BITS - 1) / RADIX_BITS;
}

// ---------------- 自然 run 列表的并行归并（长 run 提取 + 最后合并） ----------------
// 与固定分块不同：边界落在自然 run 末尾，长 run 不会被切开。首轮用 detect_stable_runs
// 把碎 run 就地补齐成有序 run；之后每轮只做相邻 run 的两两归并，轮数由真实 run 数决定
// （pipe organ 只有 2 个 run ⇒ 1 轮）。单对 run 内部再按二分切分成互不重叠的叶子任务，
// 全部叶子交给 run_parallel_tasks，因此即使整轮只有一对 run 也能用满线程。
//
// 只用于「run 数很少」的数据（pipe organ 及其变体）。run 多时固定分块 + 归并树更省：
// 分块内各线程独立消化碎 run，全局只多出 ⌈log₂p⌉ 轮。

inline constexpr int PARALLEL_MERGE_LEAF = 1 << 14;

// 稳定接口的并行 run 归并最小规模：低于该值时串行的 O(n) 快路径更快
inline constexpr std::ptrdiff_t PARALLEL_RUN_MERGE_MIN_N = 4000000;

template <typename T>
struct MergeTask {
    T* a0; T* a1;
    T* b0; T* b1;
    T* out;
};

// merge_two: 归并两个不要求相邻的有序区间（稳定：相等先取左）
template <typename T, typename Compare>
void merge_two(T* a0, T* a1, T* b0, T* b1, T* out, Compare comp) {
    if (a0 == a1) { std::move(b0, b1, out); return; }
    if (b0 == b1) { std::move(a0, a1, out); return; }
    if (!comp(*b0, *(a1 - 1))) {                  // 左段整体 ≤ 右段
        out = std::move(a0, a1, out);
        std::move(b0, b1, out);
        return;
    }
    while (a0 != a1 && b0 != b1) {
        if (comp(*b0, *a0)) *out++ = std::move(*b0++);
        else                *out++ = std::move(*a0++);
    }
    out = std::move(a0, a1, out);
    std::move(b0, b1, out);
}

// split_merge_task: 把一对归并任务按较长一侧二分，形成互不重叠的叶子任务。
// 切左段时在右段 lower_bound（相等归左，保持稳定）；切右段时在左段 upper_bound。
template <typename T, typename Compare>
void split_merge_task(MergeTask<T> t, int depth, std::vector<MergeTask<T>>& tasks, Compare comp) {
    const std::ptrdiff_t left  = t.a1 - t.a0;
    const std::ptrdiff_t right = t.b1 - t.b0;
    if (depth <= 0 || left + right < PARALLEL_MERGE_LEAF) {
        tasks.push_back(t);
        return;
    }
    if (left >= right) {
        T* cut = t.a0 + left / 2;
        T* pos = std::lower_bound(t.b0, t.b1, *cut, comp);
        split_merge_task(MergeTask<T>{t.a0, cut, t.b0, pos, t.out}, depth - 1, tasks, comp);
        split_merge_task(MergeTask<T>{cut, t.a1, pos, t.b1,
                                      t.out + (cut - t.a0) + (pos - t.b0)}, depth - 1, tasks, comp);
    } else {
        T* cut = t.b0 + right / 2;
        T* pos = std::upper_bound(t.a0, t.a1, *cut, comp);
        split_merge_task(MergeTask<T>{t.a0, pos, t.b0, cut, t.out}, depth - 1, tasks, comp);
        split_merge_task(MergeTask<T>{pos, t.a1, cut, t.b1,
                                      t.out + (pos - t.a0) + (cut - t.b0)}, depth - 1, tasks, comp);
    }
}

// parallel_merge_run_list: 在自然 run 列表上逐轮并行归并，直到只剩一个 run
template <typename T, typename Compare>
void parallel_merge_run_list(T* base, int n, T* buffer, std::vector<int>& run_ends,
                             int threads, Compare comp) {
    T* src = base;
    T* dst = buffer;
    std::vector<int> next;
    std::vector<MergeTask<T>> tasks;

    while (run_ends.size() > 1) {
        const int runs  = static_cast<int>(run_ends.size());
        const int pairs = (runs + 1) / 2;
        const int depth = (pairs == 1) ? 5 : 0;   // 只有单对时才在内部继续切分

        tasks.clear();
        next.clear();
        next.reserve(static_cast<std::size_t>(pairs));

        for (int p = 0; p < pairs; ++p) {
            const int lo  = (p == 0) ? 0 : run_ends[2 * p - 1];
            const int mid = run_ends[2 * p];
            const int end = (2 * p + 1 < runs) ? run_ends[2 * p + 1] : n;
            split_merge_task(MergeTask<T>{src + lo, src + mid, src + mid, src + end, dst + lo},
                             depth, tasks, comp);
            next.push_back(end);
        }

        run_parallel_tasks(static_cast<int>(tasks.size()), threads, [&](int i) {
            const MergeTask<T>& t = tasks[i];
            merge_two(t.a0, t.a1, t.b0, t.b1, t.out, comp);
        });

        run_ends.swap(next);
        std::swap(src, dst);
    }
    if (src != base) std::move(src, src + n, base);
}

// parallel_merge_level: 把 src 上由 in_bounds 描述的若干有序 run 两两归并到 dst。
// 各对 run 的目标区间互不相交，按 pair 编号并行即可。末尾落单的 run 直接整段搬运。
template <typename ValueType, typename Compare>
void parallel_merge_level(ValueType* src, ValueType* dst,
                          const std::vector<int>& in_bounds,
                          std::vector<int>& out_bounds,
                          bool gallop, int threads, Compare comp) {
    const int runs  = static_cast<int>(in_bounds.size()) - 1;
    const int pairs = (runs + 1) / 2;

    out_bounds.clear();
    out_bounds.reserve(static_cast<std::size_t>(pairs) + 1);
    out_bounds.push_back(0);
    for (int p = 0; p < pairs; ++p) {
        out_bounds.push_back(in_bounds[std::min(2 * p + 2, runs)]);
    }

    run_parallel_tasks(pairs, threads, [&](int p) {
        const int lo = in_bounds[2 * p];
        const int hi = in_bounds[std::min(2 * p + 2, runs)];
        if (2 * p + 1 < runs) {
            merge_run(src + lo, src + in_bounds[2 * p + 1], src + hi, dst + lo, gallop, comp);
        } else {
            std::move(src + lo, src + hi, dst + lo);
        }
    });
}

// parallel_merge_tree: 反复归并直到只剩一个 run；源/目标在 base 与 buffer 间交替，
// 因此每轮只有 2n 次访存，总共 ⌈log₂p⌉ 轮。结束时若数据停在 buffer，整体搬回 base。
template <typename ValueType, typename Compare>
void parallel_merge_tree(ValueType* base, int n, ValueType* buffer,
                         std::vector<int>& bounds, bool gallop,
                         int threads, Compare comp) {
    ValueType* src = base;
    ValueType* dst = buffer;
    std::vector<int> next_bounds;

    while (static_cast<int>(bounds.size()) > 2) {
        parallel_merge_level(src, dst, bounds, next_bounds, gallop, threads, comp);
        std::swap(src, dst);
        bounds.swap(next_bounds);
    }
    if (src != base) std::move(src, src + n, base);
}

// 分块边界：每块至多 chunk 个元素，末块可短
inline std::vector<int> make_parallel_bounds(int n, int chunk) {
    std::vector<int> bounds;
    bounds.reserve(static_cast<std::size_t>(n / chunk) + 2);
    for (int b = 0; b < n; b += chunk) bounds.push_back(b);
    bounds.push_back(n);
    return bounds;
}

template <typename Iterator, typename Compare>
void parallel_stable_sort_impl(Iterator first, Iterator last, Compare comp,
                               std::size_t requested_threads) {
    int n = static_cast<int>(last - first);
    if (n <= 1) return;
    if (n < PARALLEL_MIN_SIZE) { stable_sort_impl(first, last, comp); return; }

    // 与串行版一致的两条廉价快路径，避免为「本来就排好」的数据启动线程
    if (already_sorted(first, last, comp)) return;
    const double descents = sampled_descent_ratio(first, n, comp);
    if (descents > 0.999 && strictly_descending(first, last, comp)) {
        std::reverse(first, last);
        return;
    }

    int threads = resolve_parallel_threads(requested_threads, n);
    if (threads <= 1) { stable_sort_impl(first, last, comp); return; }

    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    ValueType* base = std::addressof(*first);

    // 极少数长 run 结构（pipe organ 这类）：提取自然 run 后直接在 run 列表上并行归并。
    // 长 run 不被切开；轮数由真实 run 数决定，单对 run 内部再按二分切分任务。
    // 小规模时并行拆分的调度与整块缓冲搬运收不回来，直接走串行的 O(n) 快路径。
    if (looks_like_pipe_organ(first, n, comp) &&
        run_structure_gate_sampled(base, n, threads * 2, comp)) {
        if (n < PARALLEL_RUN_MERGE_MIN_N) {
            stable_sort_impl(first, last, comp);
            return;
        }
        std::vector<int> run_ends;
        std::unique_ptr<ValueType[]> run_buffer;
        try {
            detect_stable_runs(base, n, run_ends, comp);
            if (run_ends.size() > 1) {
                run_buffer.reset(new ValueType[static_cast<std::size_t>(n)]);
            }
        } catch (const std::bad_alloc&) {
            stable_sort_impl(first, last, comp);
            return;
        } catch (const std::length_error&) {
            stable_sort_impl(first, last, comp);
            return;
        }
        if (run_ends.size() <= 1) return;
        parallel_merge_run_list(base, n, run_buffer.get(), run_ends, threads, comp);
        return;
    }

    // 无结构（随机 / 重复密集 / 锯齿）+ 整型默认 less：并行 LSD 基数排序。
    // 比较类归并在这些数据上没有形态可利用，基数排序每趟只有顺序访存，最适合并行。
    // 例外：值域很窄时串行只做 1 趟、已贴着带宽上限，并行的开销收不回来，交回串行。
    bool use_parallel_radix = false;
    if constexpr (use_stable_radix<ValueType, Compare>::value) {
        if (descents >= 0.125) {
            if (sampled_radix_passes(base, n) <= 1) {
                stable_sort_impl(first, last, comp);
                return;
            }
            use_parallel_radix = true;
        }
    }

    std::unique_ptr<ValueType[]> scratch;
    try {
        scratch.reset(new ValueType[static_cast<std::size_t>(n)]);
    } catch (const std::bad_alloc&) {
        stable_sort_impl(first, last, comp);
        return;
    } catch (const std::length_error&) {
        stable_sort_impl(first, last, comp);
        return;
    }
    ValueType* buffer = scratch.get();

    if (use_parallel_radix) {
        if constexpr (use_stable_radix<ValueType, Compare>::value) {
            parallel_radix_sort_stable(base, n, buffer, threads);
            return;
        }
    }

    // 有结构 / 非整型：分块各自做串行稳定排序，再做并行归并树。
    // 结构信号必须在分块排序之前采样：排完之后每块内部都成了长 run，信号失效。
    const bool gallop = descents < 0.30;
    const int chunk = (n + threads - 1) / threads;
    std::vector<int> bounds = make_parallel_bounds(n, chunk);
    const int chunks = static_cast<int>(bounds.size()) - 1;

    run_parallel_tasks(chunks, threads, [&](int i) {
        // 每个工作线程是全新的 thread_local 上下文；guard 让比较器内的重入调用
        // 回落 std 实现，不会复用本线程正在使用的缓冲
        sort_depth_guard guard;
        stable_sort_impl(base + bounds[i], base + bounds[i + 1], comp);
    });

    if (chunks > 1) parallel_merge_tree(base, n, buffer, bounds, gallop, threads, comp);
}

template <typename Iterator, typename Compare>
void parallel_sort_impl(Iterator first, Iterator last, Compare comp,
                        std::size_t requested_threads) {
    int n = static_cast<int>(last - first);
    if (n <= 1) return;
    if (n < PARALLEL_MIN_SIZE) { sort_impl(first, last, comp); return; }

    int threads = resolve_parallel_threads(requested_threads, n);
    using ValueType = typename std::iterator_traits<Iterator>::value_type;
    ValueType* base = std::addressof(*first);

    // 长 run 数据（pipe organ 等）：串行实现已有「反向 + 原地归并」的 O(n) 专用路径，
    // 实测比并行拆分（整块缓冲 + 线程调度）更快，因此这里直接交回串行。
    // 该判断放在 already_sorted 之前：pipe organ 的首次逆序在 n/2 处，
    // already_sorted 会白扫半程，而这里的判定只需要常数级采样 + n/64 的 run 计数。
    if (looks_like_pipe_organ(first, n, comp) &&
        run_structure_gate_sampled(base, n, threads > 0 ? threads * 2 : 4, comp)) {
        sort_impl(first, last, comp);
        return;
    }

    if (already_sorted(first, last, comp)) return;
    const double descents = sampled_descent_ratio(first, n, comp);
    if (descents > 0.999 && strictly_descending(first, last, comp)) {
        std::reverse(first, last);
        return;
    }

    if (threads <= 1) { sort_impl(first, last, comp); return; }

    std::unique_ptr<ValueType[]> scratch;
    try {
        scratch.reset(new ValueType[static_cast<std::size_t>(n)]);
    } catch (const std::bad_alloc&) {
        sort_impl(first, last, comp);
        return;
    } catch (const std::length_error&) {
        sort_impl(first, last, comp);
        return;
    }
    ValueType* buffer = scratch.get();

    // 无结构的整型键：并行基数排序（不稳定接口同样适用，结果有序即可）
    if constexpr (use_stable_radix<ValueType, Compare>::value) {
        if (descents >= 0.125) {
            parallel_radix_sort_stable(base, n, buffer, threads);
            return;
        }
    }

    const bool gallop = descents < 0.30;
    const int chunk = (n + threads - 1) / threads;
    std::vector<int> bounds = make_parallel_bounds(n, chunk);
    const int chunks = static_cast<int>(bounds.size()) - 1;

    run_parallel_tasks(chunks, threads, [&](int i) {
        sort_depth_guard guard;
        sort_impl(base + bounds[i], base + bounds[i + 1], comp);
    });

    if (chunks > 1) parallel_merge_tree(base, n, buffer, bounds, gallop, threads, comp);
}

} // namespace detail

// ==================== Public API ====================

// --- sort (unstable) ---
// 入口先做契约检查，不满足内部实现前提时回落到 std::sort：
//   1. 区间内 int 装不下（内部一律用 int 计数）；
//   2. 区间不是连续内存（基数/自然归并直接做指针算术）；
//   3. 已在 aces 调用中（比较器重入会让 thread_local 缓冲失效）。
template <typename Iterator, typename Compare>
void sort(Iterator first, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::sort requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::sort requires nothrow-move-assignable T");
    static_assert(std::is_copy_constructible<T>::value && std::is_copy_assignable<T>::value,
                  "aces::sort requires copy-constructible and copy-assignable T "
                  "(pivot sampling copies elements)");
    static_assert(std::is_default_constructible<T>::value,
                  "aces::sort requires default-constructible T (pivot sample array)");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        // 代理迭代器无法取 T*，连内部模板都不能实例化
        std::sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::sort_impl(first, last, comp);
    }
}

template <typename Iterator>
void sort(Iterator first, Iterator last) {
    aces::sort(first, last, std::less<>{});
}

// --- stable_sort (stable) ---
template <typename Iterator, typename Compare>
void stable_sort(Iterator first, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::stable_sort requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::stable_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::stable_sort requires nothrow-move-assignable T");
    static_assert(std::is_default_constructible<T>::value,
                  "aces::stable_sort requires default-constructible T (temporary buffer)");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::stable_sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::stable_sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::stable_sort_impl(first, last, comp);
    }
}

template <typename Iterator>
void stable_sort(Iterator first, Iterator last) {
    aces::stable_sort(first, last, std::less<>{});
}

// --- stable_sort_inplace (stable, 小缓冲原地归并) ---
// 默认最多用 STABLE_INPLACE_BUFFER_BYTES（64 KB）的堆缓冲：够装下合并时较小的一侧
// 就整段归并，否则对半旋转递归，比较与移动回到 O(n log n) 量级。
// 显式传 buffer_bytes = 0 时完全不分配，退化为纯旋转版（O(n log²n)，额外只有调用栈）。
// 非连续区间 / 超长区间 / 重入时回落到 std::stable_sort（此时不保证零分配）。
template <typename Iterator, typename Compare>
void stable_sort_inplace(Iterator first, Iterator last, Compare comp, std::size_t buffer_bytes) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::stable_sort_inplace requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::stable_sort_inplace requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::stable_sort_inplace requires nothrow-move-assignable T");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::stable_sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::stable_sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::stable_sort_inplace_impl(first, last, comp, buffer_bytes);
    }
}

template <typename Iterator, typename Compare,
          typename = std::enable_if_t<std::is_invocable_r_v<
              bool, Compare&, const typename std::iterator_traits<Iterator>::value_type&,
              const typename std::iterator_traits<Iterator>::value_type&>>>
void stable_sort_inplace(Iterator first, Iterator last, Compare comp) {
    aces::stable_sort_inplace(first, last, comp, STABLE_INPLACE_BUFFER_BYTES);
}

template <typename Iterator>
void stable_sort_inplace(Iterator first, Iterator last, std::size_t buffer_bytes) {
    aces::stable_sort_inplace(first, last, std::less<>{}, buffer_bytes);
}

template <typename Iterator>
void stable_sort_inplace(Iterator first, Iterator last) {
    aces::stable_sort_inplace(first, last, std::less<>{}, STABLE_INPLACE_BUFFER_BYTES);
}

// std::pmr 重载：小缓冲从调用方给出的 memory_resource 分配，上限仍是 buffer_bytes。
// 传 mr = nullptr、区间不连续 / 超长 / 重入时回落 std::stable_sort（此时资源不被使用）。
template <typename Iterator, typename Compare>
void stable_sort_inplace(Iterator first, Iterator last, Compare comp,
                         std::size_t buffer_bytes, std::pmr::memory_resource* mr) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::stable_sort_inplace requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::stable_sort_inplace requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::stable_sort_inplace requires nothrow-move-assignable T");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::stable_sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (mr == nullptr
            || detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::stable_sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::stable_sort_inplace_pmr_impl(first, last, comp, buffer_bytes, mr);
    }
}

template <typename Iterator>
void stable_sort_inplace(Iterator first, Iterator last, std::size_t buffer_bytes,
                         std::pmr::memory_resource* mr) {
    aces::stable_sort_inplace(first, last, std::less<>{}, buffer_bytes, mr);
}

// --- partial_sort (unstable, heap-based) ---
template <typename Iterator, typename Compare>
void partial_sort(Iterator first, Iterator middle, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::partial_sort requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::partial_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::partial_sort requires nothrow-move-assignable T");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::partial_sort(first, middle, last, comp);
    } else {
        if (last - first > static_cast<std::ptrdiff_t>(INT_MAX)) {
            std::partial_sort(first, middle, last, comp);
            return;
        }
        detail::partial_sort_impl(first, middle, last, comp);
    }
}

template <typename Iterator>
void partial_sort(Iterator first, Iterator middle, Iterator last) {
    aces::partial_sort(first, middle, last, std::less<>{});
}

// --- nth_element (unstable, introselect) ---
template <typename Iterator, typename Compare>
void nth_element(Iterator first, Iterator nth, Iterator last, Compare comp) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::nth_element requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::nth_element requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::nth_element requires nothrow-move-assignable T");
    static_assert(std::is_copy_constructible<T>::value && std::is_copy_assignable<T>::value,
                  "aces::nth_element requires copy-constructible and copy-assignable T "
                  "(pivot sampling copies elements)");
    static_assert(std::is_default_constructible<T>::value,
                  "aces::nth_element requires default-constructible T (pivot sample array)");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::nth_element(first, nth, last, comp);
    } else {
        if (last - first > static_cast<std::ptrdiff_t>(INT_MAX)) {
            std::nth_element(first, nth, last, comp);
            return;
        }
        detail::nth_element_impl(first, nth, last, comp);
    }
}

template <typename Iterator>
void nth_element(Iterator first, Iterator nth, Iterator last) {
    aces::nth_element(first, nth, last, std::less<>{});
}

// --- parallel_sort (unstable, 多线程) ---
// 契约与串行接口完全一致：非连续区间 / 超长区间 / 比较器内重入时回落 std::sort。
// num_threads = 0 表示自动选择（hardware_concurrency，并按数据规模与 PARALLEL_MIN_CHUNK
// 收敛）。数据规模小于 PARALLEL_MIN_SIZE 时直接走串行实现。
template <typename Iterator, typename Compare>
void parallel_sort(Iterator first, Iterator last, Compare comp, std::size_t num_threads) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::parallel_sort requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::parallel_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::parallel_sort requires nothrow-move-assignable T");
    static_assert(std::is_copy_constructible<T>::value && std::is_copy_assignable<T>::value,
                  "aces::parallel_sort requires copy-constructible and copy-assignable T "
                  "(pivot sampling copies elements)");
    static_assert(std::is_default_constructible<T>::value,
                  "aces::parallel_sort requires default-constructible T (pivot sample array)");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::parallel_sort_impl(first, last, comp, num_threads);
    }
}

template <typename Iterator, typename Compare,
          typename = std::enable_if_t<std::is_invocable_r_v<
              bool, Compare&, const typename std::iterator_traits<Iterator>::value_type&,
              const typename std::iterator_traits<Iterator>::value_type&>>>
void parallel_sort(Iterator first, Iterator last, Compare comp) {
    aces::parallel_sort(first, last, comp, std::size_t{0});
}

template <typename Iterator>
void parallel_sort(Iterator first, Iterator last, std::size_t num_threads) {
    aces::parallel_sort(first, last, std::less<>{}, num_threads);
}

template <typename Iterator>
void parallel_sort(Iterator first, Iterator last) {
    aces::parallel_sort(first, last, std::less<>{}, std::size_t{0});
}

// --- parallel_stable_sort (stable, 多线程) ---
// 稳定语义与 stable_sort 逐元素一致：分块内各自稳定排序，归并时相等元素先取左块。
// 额外内存：一块 n 元素的归并缓冲（加上各工作线程 ≤ n/p 的 thread_local 缓冲）。
// 缓冲分配失败时静默回落到串行 stable_sort。
template <typename Iterator, typename Compare>
void parallel_stable_sort(Iterator first, Iterator last, Compare comp,
                          std::size_t num_threads) {
    using T = typename std::iterator_traits<Iterator>::value_type;
    static_assert(std::is_base_of<std::random_access_iterator_tag,
                      typename std::iterator_traits<Iterator>::iterator_category>::value,
                  "aces::parallel_stable_sort requires random-access iterators");
    static_assert(std::is_nothrow_move_constructible<T>::value,
                  "aces::parallel_stable_sort requires nothrow-move-constructible T");
    static_assert(std::is_nothrow_move_assignable<T>::value,
                  "aces::parallel_stable_sort requires nothrow-move-assignable T");
    static_assert(std::is_default_constructible<T>::value,
                  "aces::parallel_stable_sort requires default-constructible T "
                  "(temporary buffers)");

    if constexpr (!detail::has_contiguous_reference_v<Iterator>) {
        std::stable_sort(first, last, comp);
    } else {
        const std::ptrdiff_t n = last - first;
        if (detail::sort_depth() != 0
            || n > static_cast<std::ptrdiff_t>(INT_MAX)
            || (n > 1 && !detail::is_contiguous(first, last))) {
            std::stable_sort(first, last, comp);
            return;
        }
        detail::sort_depth_guard guard;
        detail::parallel_stable_sort_impl(first, last, comp, num_threads);
    }
}

template <typename Iterator, typename Compare,
          typename = std::enable_if_t<std::is_invocable_r_v<
              bool, Compare&, const typename std::iterator_traits<Iterator>::value_type&,
              const typename std::iterator_traits<Iterator>::value_type&>>>
void parallel_stable_sort(Iterator first, Iterator last, Compare comp) {
    aces::parallel_stable_sort(first, last, comp, std::size_t{0});
}

template <typename Iterator>
void parallel_stable_sort(Iterator first, Iterator last, std::size_t num_threads) {
    aces::parallel_stable_sort(first, last, std::less<>{}, num_threads);
}

template <typename Iterator>
void parallel_stable_sort(Iterator first, Iterator last) {
    aces::parallel_stable_sort(first, last, std::less<>{}, std::size_t{0});
}

#if ACES_CPLUSPLUS >= 202002L
// ==================== C++20 ranges 重载（支持投影） ====================
// 语义与迭代器版本完全一致；投影把「参与比较的键」从元素里取出来，
// 不必在比较器里手写 &T::field。仅覆盖全排序接口，partial_sort / nth_element
// 仍需显式传入 middle / nth 迭代器，请直接用迭代器版本。
template <std::ranges::random_access_range Range, typename Compare = std::less<>,
          typename Proj = std::identity>
void sort(Range&& range, Compare comp = {}, Proj proj = {}) {
    aces::sort(std::ranges::begin(range), std::ranges::end(range),
               detail::make_range_compare<Range>(comp, proj));
}

template <std::ranges::random_access_range Range, typename Compare = std::less<>,
          typename Proj = std::identity>
void stable_sort(Range&& range, Compare comp = {}, Proj proj = {}) {
    aces::stable_sort(std::ranges::begin(range), std::ranges::end(range),
                      detail::make_range_compare<Range>(comp, proj));
}

template <std::ranges::random_access_range Range>
void stable_sort_inplace(Range&& range) {
    aces::stable_sort_inplace(std::ranges::begin(range), std::ranges::end(range));
}

template <std::ranges::random_access_range Range>
void stable_sort_inplace(Range&& range, std::size_t buffer_bytes) {
    aces::stable_sort_inplace(std::ranges::begin(range), std::ranges::end(range), buffer_bytes);
}

// requires 子句把「第二个参数是缓冲字节数」的情形留给上面的重载，避免歧义
template <std::ranges::random_access_range Range, typename Compare,
          typename Proj = std::identity>
    requires (!std::is_convertible_v<Compare, std::size_t>)
void stable_sort_inplace(Range&& range, Compare comp, Proj proj = {}) {
    aces::stable_sort_inplace(std::ranges::begin(range), std::ranges::end(range),
                              detail::make_range_compare<Range>(comp, proj));
}

template <std::ranges::random_access_range Range, typename Compare,
          typename Proj = std::identity>
void stable_sort_inplace(Range&& range, Compare comp, Proj proj, std::size_t buffer_bytes) {
    aces::stable_sort_inplace(std::ranges::begin(range), std::ranges::end(range),
                              detail::make_range_compare<Range>(comp, proj),
                              buffer_bytes);
}
#endif  // ACES_CPLUSPLUS >= 202002L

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
