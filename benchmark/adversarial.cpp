#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")
#endif
#include "../aces.h"
#include "reference_sorts.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <numeric>
#include <random>
#include <vector>

#ifdef _WIN32
    #include <windows.h>
#endif

#if defined(_MSC_VER)
    #include <intrin.h>
    template <class T>
    __forceinline void DoNotOptimize(T&& v) { __noop(v); }
#else
    template <class T>
    inline void DoNotOptimize(T const& v) { asm volatile("" : : "r,m"(v) : "memory"); }
#endif

// ==================== 对抗性数据基准 ====================
// 每个场景给出两行：
//   对抗数据   —— 针对 aces.h 中某一条判据构造，期望让它做出错误路由；
//   对照数据   —— 同一份数据抹掉对抗特征，用来看「判据被误导」本身值多少时间。
// 关键度量是「对抗数据 / 对照数据」的耗时比：它只反映路由判据的代价，
// 与编译器、CPU 无关（两次测量在同一进程、同一份二进制里完成）。

using Clock = std::chrono::steady_clock;

constexpr double MIN_MEASURE_US = 2000.0;
constexpr size_t MAX_COPIES = 16;

template <typename F>
double measure(const std::vector<int>& original, F func) {
    {
        std::vector<int> a = original;
        for (int i = 0; i < 2; ++i) { a = original; func(a); }
    }

    double single = 1e18;
    for (int i = 0; i < 3; ++i) {
        std::vector<int> a = original;
        auto t0 = Clock::now();
        func(a);
        DoNotOptimize(a.data());
        auto t1 = Clock::now();
        single = std::min(single, std::chrono::duration<double, std::micro>(t1 - t0).count());
    }
    if (single >= MIN_MEASURE_US) return single;

    size_t copies = (size_t)std::min<double>(MAX_COPIES, std::ceil(MIN_MEASURE_US / std::max(single, 1e-9)));
    if (copies < 2) copies = 2;
    double best = 1e18;
    for (int i = 0; i < 3; ++i) {
        std::vector<std::vector<int>> pool(copies, original);
        auto t0 = Clock::now();
        for (auto& v : pool) { func(v); DoNotOptimize(v.data()); }
        auto t1 = Clock::now();
        best = std::min(best, std::chrono::duration<double, std::micro>(t1 - t0).count() / (double)copies);
    }
    return best;
}

bool ok_sorted(const std::vector<int>& v) { return std::is_sorted(v.begin(), v.end()); }

// ==================== 数据构造 ====================

// 均匀随机
std::vector<int> gen_random(int n, std::mt19937& rng) {
    std::vector<int> d(n);
    for (auto& x : d) x = (int)(rng() % (unsigned)n);
    return d;
}

// 近有序：0.1% 随机交换
std::vector<int> gen_near_sorted(int n, std::mt19937& rng, int swaps) {
    std::vector<int> d(n);
    std::iota(d.begin(), d.end(), 0);
    for (int i = 0; i < swaps; ++i) std::swap(d[rng() % n], d[rng() % n]);
    return d;
}

// 攻击点 1：detect_trend 只看前 200 个相邻对，且 |sign_sum| >= 80 即判高有序。
// 让前 200 个元素严格递增，其余完全随机 —— 单靠 200 个元素就能把随机数据送进
// HIGH_ORDER 路径（分配 n 缓冲 + 全量 run 扫描）。
std::vector<int> gen_trend_spoof(int n, std::mt19937& rng) {
    auto d = gen_random(n, rng);
    for (int i = 0; i < 200 && i < n; ++i) d[i] = i;
    return d;
}

// 攻击点 2：pipe organ 检测只在中点之后看 200 个相邻对，下降比例 > 0.6 就 reverse 后半段，
// 且置 prefer_merge = true（该标记会跳过 run 数判据，强制走自然归并）。
// 在中点后放 300 个严格递减元素，配合攻击点 1，可把随机数据强行推入碎 run 归并。
std::vector<int> gen_pipe_spoof(int n, std::mt19937& rng) {
    auto d = gen_random(n, rng);
    for (int i = 0; i < 200 && i < n; ++i) d[i] = i;         // 骗 trend
    int mid = n / 2;
    for (int k = 0; k < 300 && mid + k < n; ++k) d[mid + k] = n - k;   // 骗 pipe organ
    return d;
}

// 攻击点 3：likely_many_duplicates 等距采样 64 个元素，相邻相等对数 >= 8 就判重复密集，
// 转而使用 DNF 三路分区（它没有 already_partitioned 早退信号）。
// 在近有序数据里把 40 个采样点改成同一个值，即可在不影响整体的前提下切到 DNF。
std::vector<int> gen_dup_spoof(int n, std::mt19937& rng) {
    auto d = gen_near_sorted(n, rng, n / 1000);
    const int S = 64;
    int step = (n - 1) / (S - 1);
    for (int s = 0; s < 40; ++s) {
        int idx = 1 + s * step;
        if (idx < n) d[idx] = 0;
    }
    return d;
}

// 攻击点 4：run 数 <= n/1000 即走自然归并。构造每块内部升序、块间值域完全交错的
// 「碎 run」数据，把 run 数精确控制在阈值上：blocks=1000 触发归并，blocks=2000 越过阈值。
std::vector<int> gen_sorted_blocks(int n, std::mt19937& rng, int blocks) {
    std::vector<int> d(n);
    std::iota(d.begin(), d.end(), 0);
    std::shuffle(d.begin(), d.end(), rng);
    int len = n / blocks;
    for (int b = 0; b < blocks; ++b) {
        int lo = b * len;
        int hi = (b == blocks - 1) ? n : lo + len;
        std::sort(d.begin() + lo, d.begin() + hi);
    }
    return d;
}

// 攻击点 5：前 200 个元素严格递减 → trend 判强递减 → 整段 reverse（无谓搬运 n 个元素），
// 随后又因反向后的高趋势落入 HIGH_ORDER 路径。
std::vector<int> gen_desc_prefix(int n, std::mt19937& rng) {
    auto d = gen_random(n, rng);
    for (int i = 0; i < 200 && i < n; ++i) d[i] = 200 - i;
    return d;
}

// 攻击点 6（stable）：has_long_monotone_prefix 上限 min(n/16, 8192)。
// 只要开头 8192 个元素单调递增，随机数据就被判为「有结构」，从基数排序改走归并。
std::vector<int> gen_stable_prefix(int n, std::mt19937& rng, bool spoof) {
    auto d = gen_random(n, rng);
    int cap = std::min(n / 16, 8192);
    if (spoof) {
        for (int i = 1; i < cap; ++i) d[i] = i;
    } else {
        std::shuffle(d.begin(), d.begin() + cap, rng);
    }
    return d;
}

// 攻击点 7（stable）：sampled_descent_ratio 只取 1024 个等距相邻对，
// 逐对修正成升序即可让整体随机数据被判为近有序（descents < 0.125）。
std::vector<int> gen_stable_descent_spoof(int n, std::mt19937& rng) {
    auto d = gen_random(n, rng);
    int samples = 1024;
    int stride = (n - 1) / samples;
    for (int s = 0; s < samples; ++s) {
        int i = 1 + s * stride;
        if (i < n && d[i] < d[i - 1]) std::swap(d[i], d[i - 1]);
    }
    return d;
}

// ==================== 输出 ====================

void bench_sort_case(const char* name, const char* mech,
                     const std::vector<int>& data, const std::vector<int>& control) {
    auto f_aces = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };
    auto f_pdq  = [](std::vector<int>& v) { pdqsort_ref::sort(v.begin(), v.end(), std::less<>{}); };
    auto f_std  = [](std::vector<int>& v) { std::sort(v.begin(), v.end()); };

    { std::vector<int> a = data;    f_aces(a); if (!ok_sorted(a)) std::printf("  !! %s 对抗数据结果错误\n", name); }
    { std::vector<int> a = control; f_aces(a); if (!ok_sorted(a)) std::printf("  !! %s 对照数据结果错误\n", name); }

    double da = measure(data,    f_aces);
    double dp = measure(data,    f_pdq);
    double ds = measure(data,    f_std);
    double ca = measure(control, f_aces);

    std::printf("%-26s %10.1f %10.1f %10.1f %8.2fx %8.2fx %11.1f %7.2fx   %s\n",
                name, da, dp, ds, dp / da, ds / da, ca, da / ca, mech);
}

void bench_stable_case(const char* name, const char* mech,
                       const std::vector<int>& data, const std::vector<int>& control) {
    auto f_aces = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };
    auto f_tim  = [](std::vector<int>& v) { timsort_ref::sort(v.begin(), v.end(), std::less<>{}); };
    auto f_std  = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };

    { std::vector<int> a = data;    f_aces(a); if (!ok_sorted(a)) std::printf("  !! %s 对抗数据结果错误\n", name); }
    { std::vector<int> a = control; f_aces(a); if (!ok_sorted(a)) std::printf("  !! %s 对照数据结果错误\n", name); }

    double da = measure(data,    f_aces);
    double dt = measure(data,    f_tim);
    double ds = measure(data,    f_std);
    double ca = measure(control, f_aces);

    std::printf("%-26s %10.1f %10.1f %10.1f %8.2fx %8.2fx %11.1f %7.2fx   %s\n",
                name, da, dt, ds, dt / da, ds / da, ca, da / ca, mech);
}

int main() {
    #ifdef _WIN32
        SetConsoleOutputCP(65001);
        SetConsoleCP(65001);
    #endif

    std::printf("==================================================\n");
    std::printf("ACES %s — 针对本库路由判据的对抗性数据\n", aces::version());
    std::printf("==================================================\n\n");

    const int n = 1000000;
    std::mt19937 rng(20261028);

    std::printf("----- sort：N=%d -----\n", n);
    std::printf("「代价」= 对抗数据耗时 / 对照数据耗时，同进程测量，只反映判据被误导的开销\n");
    std::printf("%-26s %10s %10s %10s %8s %8s %11s %7s   %s\n",
                "场景", "ACES(us)", "pdqsort", "std(us)", "vs pdq", "vs std", "对照ACES", "代价", "攻击的判据");
    std::printf("-------------------------------------------------------------------------------------------------------------\n");

    {
        auto spoof = gen_trend_spoof(n, rng);
        auto ctrl  = spoof;
        std::shuffle(ctrl.begin(), ctrl.begin() + 200, rng);
        bench_sort_case("趋势采样欺骗", "detect_trend 只看前 200 对", spoof, ctrl);
    }
    {
        auto spoof = gen_pipe_spoof(n, rng);
        auto ctrl  = gen_random(n, rng);
        bench_sort_case("pipe organ 误判", "中点后 200 对下降>0.6→强归并", spoof, ctrl);
    }
    {
        auto spoof = gen_dup_spoof(n, rng);
        auto ctrl  = gen_near_sorted(n, rng, n / 1000);
        bench_sort_case("重复采样欺骗→DNF", "40 个采样点同值即判重复密集", spoof, ctrl);
    }
    {
        auto spoof = gen_sorted_blocks(n, rng, 1000);
        auto ctrl  = gen_sorted_blocks(n, rng, 2000);
        bench_sort_case("碎 run 恰达归并阈值", "run 数 1000 = n/1000 触发归并", spoof, ctrl);
    }
    {
        auto spoof = gen_desc_prefix(n, rng);
        auto ctrl  = gen_random(n, rng);
        bench_sort_case("递减前缀欺骗", "前 200 递减→整段 reverse", spoof, ctrl);
    }
    std::printf("\n");

    const int ns = 4000000;
    std::printf("----- stable_sort：N=%d（同类型对照用 timsort）-----\n", ns);
    std::printf("%-26s %10s %10s %10s %8s %8s %11s %7s   %s\n",
                "场景", "ACES(us)", "timsort", "std(us)", "vs tim", "vs std", "对照ACES", "代价", "攻击的判据");
    std::printf("-------------------------------------------------------------------------------------------------------------\n");

    {
        auto spoof = gen_stable_prefix(ns, rng, true);
        auto ctrl  = gen_stable_prefix(ns, rng, false);
        bench_stable_case("8192 单调前缀", "基数排序被改判为「有结构」", spoof, ctrl);
    }
    {
        auto spoof = gen_stable_descent_spoof(ns, rng);
        auto ctrl  = gen_random(ns, rng);
        bench_stable_case("1024 采样对修正", "descents<0.125 即判近有序", spoof, ctrl);
    }
    std::printf("\n");

    return 0;
}
