#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")
#endif
#include "../aces.h"
#include "reference_sorts.h"

#include <algorithm>
#include <chrono>
#include <memory>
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
    namespace { volatile const void* g_dno_sink = nullptr; }
    template <class T>
    __forceinline void DoNotOptimize(T&& v) {
        g_dno_sink = static_cast<const void*>(std::addressof(v));
        _ReadWriteBarrier();
    }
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

// 3 个样本取中位数：既能压掉偶发长尾，也不像取最小值那样系统性偏低。
inline double median3(double a, double b, double c) {
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
    return b;
}

template <typename F>
double measure(const std::vector<int>& original, F func) {
    {
        std::vector<int> a = original;
        for (int i = 0; i < 2; ++i) { a = original; func(a); }
    }

    double samples[3] = {0.0, 0.0, 0.0};
    for (double& s : samples) {
        std::vector<int> a = original;
        auto t0 = Clock::now();
        func(a);
        DoNotOptimize(a.data());
        auto t1 = Clock::now();
        s = std::chrono::duration<double, std::micro>(t1 - t0).count();
    }
    const double single = median3(samples[0], samples[1], samples[2]);
    if (single >= MIN_MEASURE_US) return single;

    size_t copies = (size_t)std::min<double>(MAX_COPIES, std::ceil(MIN_MEASURE_US / std::max(single, 1e-9)));
    if (copies < 2) copies = 2;
    for (double& s : samples) {
        std::vector<std::vector<int>> pool(copies, original);
        auto t0 = Clock::now();
        for (auto& v : pool) { func(v); DoNotOptimize(v.data()); }
        auto t1 = Clock::now();
        s = std::chrono::duration<double, std::micro>(t1 - t0).count() / (double)copies;
    }
    return median3(samples[0], samples[1], samples[2]);
}

// 同时校验有序性与元素集合，避免「改小元素后排序」蒙混过关。
bool ok_sorted(const std::vector<int>& v, const std::vector<int>& original) {
    if (v.size() != original.size()) return false;
    std::vector<int> expected = original;
    std::sort(expected.begin(), expected.end());
    return std::is_sorted(v.begin(), v.end())
        && std::equal(v.begin(), v.end(), expected.begin());
}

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
// down_len 是「下降样本」的长度：把它调小即可做强度阶梯，观察判据在什么强度下失效。
std::vector<int> gen_pipe_spoof(int n, std::mt19937& rng, int down_len) {
    auto d = gen_random(n, rng);
    for (int i = 0; i < 200 && i < n; ++i) d[i] = i;         // 骗 trend
    int mid = n / 2;
    for (int k = 0; k < down_len && mid + k < n; ++k) d[mid + k] = n - k;   // 骗 pipe organ
    return d;
}

// 攻击点 3：likely_many_duplicates 等距采样 64 个元素，相邻相等对数 >= 8 就判重复密集，
// 转而使用 DNF 三路分区（它没有 already_partitioned 早退信号）。
// dup_points 控制「同值采样点」个数，与阈值 8 对照可看出判据余量。
std::vector<int> gen_dup_spoof(int n, std::mt19937& rng, int dup_points) {
    auto d = gen_near_sorted(n, rng, n / 1000);
    const int S = 64;
    int step = (n - 1) / (S - 1);
    for (int s = 0; s < dup_points && s < S; ++s) {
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

// 攻击点 6（stable）：旧判据是「长单调前缀 → 有结构 → 归并」，前缀上限 min(n/16, 8192)。
// prefix_len 即伪造的单调前缀长度，用强度阶梯观察改小的前缀是否仍能骗过判据。
std::vector<int> gen_stable_prefix(int n, std::mt19937& rng, int prefix_len) {
    auto d = gen_random(n, rng);
    for (int i = 1; i < prefix_len && i < n; ++i) d[i] = i;
    return d;
}

// 攻击点 7（stable）：sampled_descent_ratio 取固定步长的 1024 个相邻对，
// 逐对修正成升序即可让整体随机数据被判为近有序。samples 可调，用于验证
// 「把采样点改得更多」是否还能绕过判据。
std::vector<int> gen_stable_descent_spoof(int n, std::mt19937& rng, int samples) {
    auto d = gen_random(n, rng);
    int stride = (n - 1) / samples;
    for (int s = 0; s < samples; ++s) {
        int i = 1 + s * stride;
        if (i < n && d[i] < d[i - 1]) std::swap(d[i], d[i - 1]);
    }
    return d;
}

// 真实的结构化数据：pipe organ 与近有序，用来确认「修复判据」没有误伤合法场景
std::vector<int> gen_pipe_organ(int n) {
    std::vector<int> d(n);
    for (int i = 0; i < n; ++i) d[i] = (i < n / 2) ? i : (n - i);
    return d;
}

// ==================== 输出 ====================

void bench_sort_case(const char* name, const char* mech,
                     const std::vector<int>& data, const std::vector<int>& control) {
    auto f_aces = [](std::vector<int>& v) { aces::sort(v.begin(), v.end()); };
    auto f_pdq  = [](std::vector<int>& v) { pdqsort_ref::sort(v.begin(), v.end(), std::less<>{}); };
    auto f_std  = [](std::vector<int>& v) { std::sort(v.begin(), v.end()); };

    { std::vector<int> a = data;    f_aces(a); if (!ok_sorted(a, data)) std::printf("  !! %s 对抗数据结果错误\n", name); }
    { std::vector<int> a = control; f_aces(a); if (!ok_sorted(a, control)) std::printf("  !! %s 对照数据结果错误\n", name); }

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

    { std::vector<int> a = data;    f_aces(a); if (!ok_sorted(a, data)) std::printf("  !! %s 对抗数据结果错误\n", name); }
    { std::vector<int> a = control; f_aces(a); if (!ok_sorted(a, control)) std::printf("  !! %s 对照数据结果错误\n", name); }

    double da = measure(data,    f_aces);
    double dt = measure(data,    f_tim);
    double ds = measure(data,    f_std);
    double ca = measure(control, f_aces);

    std::printf("%-26s %10.1f %10.1f %10.1f %8.2fx %8.2fx %11.1f %7.2fx   %s\n",
                name, da, dt, ds, dt / da, ds / da, ca, da / ca, mech);
}

// 结构数据的保留验证：这类数据本身就该走「有结构」路径，没有可对照的抹特征版本，
// 代价列不适用，只看与同类实现的比值——修复判据不能把它们一起挡在门外。
void bench_stable_shape(const char* name, const char* mech, const std::vector<int>& data) {
    auto f_aces = [](std::vector<int>& v) { aces::stable_sort(v.begin(), v.end()); };
    auto f_tim  = [](std::vector<int>& v) { timsort_ref::sort(v.begin(), v.end(), std::less<>{}); };
    auto f_std  = [](std::vector<int>& v) { std::stable_sort(v.begin(), v.end()); };

    { std::vector<int> a = data; f_aces(a); if (!ok_sorted(a, data)) std::printf("  !! %s 结果错误\n", name); }

    double da = measure(data, f_aces);
    double dt = measure(data, f_tim);
    double ds = measure(data, f_std);

    std::printf("%-26s %10.1f %10.1f %10.1f %8.2fx %8.2fx %11s %7s   %s\n",
                name, da, dt, ds, dt / da, ds / da, "—", "—", mech);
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
        auto spoof = gen_pipe_spoof(n, rng, 300);
        auto ctrl  = gen_random(n, rng);
        bench_sort_case("pipe organ 误判(300)", "中点后 200 对下降>0.6→强归并", spoof, ctrl);
    }
    {
        auto spoof = gen_pipe_spoof(n, rng, 150);
        auto ctrl  = gen_random(n, rng);
        bench_sort_case("pipe organ 误判(150)", "强度减半，看判据余量", spoof, ctrl);
    }
    {
        auto spoof = gen_dup_spoof(n, rng, 40);
        auto ctrl  = gen_near_sorted(n, rng, n / 1000);
        bench_sort_case("重复采样欺骗(40点)", "40 个采样点同值即判重复密集", spoof, ctrl);
    }
    {
        auto spoof = gen_dup_spoof(n, rng, 10);
        auto ctrl  = gen_near_sorted(n, rng, n / 1000);
        bench_sort_case("重复采样欺骗(10点)", "贴着阈值 8 的余量测试", spoof, ctrl);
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
        auto ctrl = gen_random(ns, rng);
        bench_stable_case("8192 单调前缀", "旧判据：前缀即判「有结构」", gen_stable_prefix(ns, rng, 8192), ctrl);
    }
    {
        auto ctrl = gen_random(ns, rng);
        bench_stable_case("4096 单调前缀", "前缀减半", gen_stable_prefix(ns, rng, 4096), ctrl);
    }
    {
        auto ctrl = gen_random(ns, rng);
        bench_stable_case("1024 采样对修正", "旧判据：descents<0.125 即判近有序",
                          gen_stable_descent_spoof(ns, rng, 1024), ctrl);
    }
    {
        auto ctrl = gen_random(ns, rng);
        bench_stable_case("2048 采样对修正", "把采样点改得更多", gen_stable_descent_spoof(ns, rng, 2048), ctrl);
    }
    {
        auto ctrl = gen_random(ns, rng);
        bench_stable_case("16384 采样对修正", "16 倍采样点，逼近全量", gen_stable_descent_spoof(ns, rng, 16384), ctrl);
    }
    std::printf("\n");

    std::printf("----- stable_sort 结构数据保留验证：N=%d -----\n", ns);
    std::printf("判据收紧后不能把合法结构化数据一起挡在门外，代价列不适用\n");
    std::printf("%-26s %10s %10s %10s %8s %8s %11s %7s   %s\n",
                "场景", "ACES(us)", "timsort", "std(us)", "vs tim", "vs std", "对照ACES", "代价", "说明");
    std::printf("-------------------------------------------------------------------------------------------------------------\n");
    bench_stable_shape("pipe organ（真实）", "长上升段 + 长下降段，靠 gallop 折叠", gen_pipe_organ(ns));
    bench_stable_shape("近有序 0.1% 交换", "真实近有序，应仍走归并", gen_near_sorted(ns, rng, ns / 1000));
    bench_stable_shape("近有序 1% 交换", "descents 约 2%，仍在阈值内", gen_near_sorted(ns, rng, ns / 100));
    std::printf("\n");

    return 0;
}
