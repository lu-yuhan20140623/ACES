/**
 * antiqsort.h — 对抗性输入生成器（测试 / 基准用，不属于库本体）
 *
 * 思路来自 M. D. McIlroy, "A Killer Adversary for Quicksort" (1999)：
 * 数据不预先给定，而是在每次比较时「现场」给尚未定值的元素赋值，
 * 让排序算法看到的比较序列专门针对它自己构成最坏情况。
 *
 * 实现约定：
 *   - 排序对象里放的是「句柄」0..n-1，比较器按句柄查表；
 *   - 未定值元素（gas）一律视为最大值，且彼此相等；
 *   - 两个 gas 元素相比时，按出现顺序给第一个赋一个比现有所有值都大的确定值，
 *     于是任何以未定元素为枢轴的划分都会让枢轴成为最小元素，产生 0 : m-1 的极端
 *     划分——这正是快排退化为 O(n²) 的触发条件。
 *
 * 定值一旦写入永不改变，所以对手给出的所有比较结果始终与最终值一致，
 * 它构成一个合法的严格弱序：排序结果必须正确，否则就是算法缺陷。
 *
 * 用法：
 *   std::vector<int> h(n);  std::iota(h.begin(), h.end(), 0);
 *   AntiQsortAdversary adv(n);
 *   aces::sort(h.begin(), h.end(), std::ref(adv));       // 必须用 std::ref
 *   // adv.comparisons() 为比较次数，adv.key(x) 给出句柄 x 的最终键值
 */

#pragma once

#include <algorithm>
#include <vector>

class AntiQsortAdversary {
public:
    static constexpr int GAS = -1;   // 未定值标记

    explicit AntiQsortAdversary(int n) : n_(n), value_(n, GAS) {}

    bool operator()(int a, int b) {
        ++comparisons_;
        int& va = value_[a];
        int& vb = value_[b];
        if (va == GAS && vb == GAS) {
            va = next_++;        // 二者相遇：先固化 a，a 成为当前最小值
            return true;         // a < b（b 仍是「最大」）
        }
        if (va == GAS) return false;   // 未定值视为最大
        if (vb == GAS) return true;
        return va < vb;
    }

    // 排序结束后用于校验：句柄 h 的最终键值（未定值按最大值处理）
    long long key(int h) const {
        return value_[h] == GAS ? static_cast<long long>(n_) + 1 : value_[h];
    }

    long long comparisons() const { return comparisons_; }
    long long solid_count() const { return next_; }

    void reset() {
        std::fill(value_.begin(), value_.end(), GAS);
        next_ = 0;
        comparisons_ = 0;
    }

private:
    int n_;
    std::vector<int> value_;
    int next_ = 0;
    long long comparisons_ = 0;
};

// 校验：排序结果必须按对手的最终键值非降序
inline bool CheckAdversaryOrder(const std::vector<int>& handles, const AntiQsortAdversary& adv) {
    for (size_t i = 1; i < handles.size(); ++i) {
        if (adv.key(handles[i]) < adv.key(handles[i - 1])) return false;
    }
    return true;
}
