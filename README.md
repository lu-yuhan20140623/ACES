# ACES — Almost-sorted Optimization Sorting Library

Header-only 排序库，面向**近有序 / 结构化**数据优化，同时在全随机数据上保持与 `std::sort` 持平。

- 单一头文件 [`aces.h`](aces.h)，C++17 起，仅依赖标准库
- 不稳定的 `sort` 会自动识别数据形态并选择最优路径
- 提供稳定的 `stable_sort` 以及 `partial_sort` / `nth_element`

当前版本 **1.17.0**。

---

## 快速开始

把 `aces.h` 复制进项目，直接 include：

```cpp
#include "aces.h"
#include <vector>

std::vector<int> v = {5, 3, 8, 1, 9, 2};

aces::sort(v.begin(), v.end());              // 不稳定，近有序优化
aces::stable_sort(v.begin(), v.end());       // 稳定
aces::sort(v.begin(), v.end(), std::greater<>{});  // 自定义比较器
```

编译（无需链接任何库）：

```bash
g++ main.cpp -o main -std=c++17 -O2
```

---

## 接口

| 接口 | 稳定性 | 实现 | 说明 |
|------|--------|------|------|
| `aces::sort(first, last [, comp])` | 不稳定 | 形态识别 + 归并/快排 | 主接口，近有序数据显著加速 |
| `aces::stable_sort(first, last [, comp])` | **稳定** | 递归归并 + 二分插入 | 相等元素保持原有相对顺序 |
| `aces::partial_sort(first, mid, last [, comp])` | 不稳定 | 堆 | `[first, mid)` 存放前 k 小且有序 |
| `aces::nth_element(first, nth, last [, comp])` | 不稳定 | introselect | `nth` 位置存放第 n 小元素 |
| `aces::release_buffer<T>()` | — | — | 释放该线程为该类型缓存的临时缓冲 |
| `aces::version()` | — | — | 返回版本号字符串 |

所有接口均提供带 `comp` 与不带 `comp`（默认 `std::less<>`）两个重载。

---

## sort 的路由策略

`aces::sort` 不做“一刀切”，而是先采样判断数据形态：

```
detect_trend 采样（前 200 个元素）
├─ 强递减            → 整体 reverse，按强递增继续处理
├─ 高有序            → HIGH_ORDER 路径
│   ├─ 识别出 pipe organ 结构 → 逆转后半段，强制走归并
│   └─ run 统计（单趟 O(n)）
│       ├─ runs == 1                              → 已有序，直接返回
│       ├─ runs ≤ n/1000 或存在超长 run            → natural merge
│       └─ run 过碎                                → 回落 pdqsort
└─ 其它              → pdqsort，按重复密度选分区
    ├─ 重复值密集 → three_way_partition (DNF 三路)
    └─ 低重复     → two-way partition（带 already_partitioned 早退）
```

几个关键设计点：

**归并用 ping-pong。** 相邻两轮在「原数组」与「临时缓冲」之间交替，每轮只有 2n 次访存；末轮若落在缓冲里才整体搬回一次。比传统“每轮搬回原位”的 3n 访存快约 40%。

**pdqsort 有两套分区，按数据特征选用。** DNF 三路划分擅长重复值密集的数据，但它无法报告“本区间已按 pivot 分好”这一信息，导致近有序数据上每一层都要完整递归。两路分区可以返回 `already_partitioned`，配合 `partial_insertion_sort` 能在近有序数据上大幅早退。实测 N=1e7 高度有序：2 路 51.9ms，DNF 205.2ms。因此用 64 点采样统计相邻相等对数来路由，重复值密集时才用 DNF。

**超长 run 是走归并的强信号。** 只看 run 数量会误判 `扰动 pipe organ`——它的 run 结构与高度有序几乎相同（约 2 万个碎 run），但逆转后半段后两半值域完全重叠，两路快排会出现病态划分（316ms vs 归并 113ms）。因此路由同时接受「存在 ≥ n/16 的长 run」和「已识别出 pipe organ 结构」两个条件。

---

## 性能

N = 10,000,000，`int`，GCC `-O3`，取 5 次运行的较优值。

| 场景 | ACES | std::sort | pdqsort | timsort | vs std |
|------|------|-----------|---------|---------|--------|
| 完全随机 | 905.7 ms | 935.1 ms | 788.5 ms | 1225.7 ms | 1.03x |
| 完全有序 | **8.4 ms** | 138.8 ms | 89.4 ms | 99.8 ms | **16.5x** |
| 几乎有序(1%交换) | **135.7 ms** | 164.2 ms | 120.9 ms | 211.7 ms | 1.21x |
| 高度有序(0.1%交换) | **104.3 ms** | 141.3 ms | 90.3 ms | 172.0 ms | 1.36x |
| 完全逆序 | **10.0 ms** | 92.1 ms | 90.2 ms | 163.1 ms | **9.2x** |
| 大量重复(100值) | **255.5 ms** | 382.3 ms | 288.4 ms | 671.5 ms | 1.50x |
| 少量重复(10值) | **135.1 ms** | 280.9 ms | 136.0 ms | 515.3 ms | 2.08x |
| 锯齿(period=4) | **82.1 ms** | 229.4 ms | 99.5 ms | 424.6 ms | 2.79x |
| pipe organ | **18.7 ms** | 785.6 ms | 180.9 ms | 132.8 ms | **42x** |
| 扰动 pipe organ(0.1%) | **113.6 ms** | 502.6 ms | 173.9 ms | 187.2 ms | **4.4x** |
| 扰动 pipe organ(1%) | **157.2 ms** | 421.7 ms | 216.8 ms | 225.0 ms | **2.7x** |

> 上表数据采集于同一进程内的一次连续运行，采集后段机器发生降频，因此绝对数值整体偏高；同一次运行内的横向比值仍然可比。复测请以你自己的机器为准。

要点：

- **结构化数据全面领先**，pipe organ 达到 `std::sort` 的 42 倍
- **完全随机不低于 `std::sort`**（1.03x）
- 相对专用 pdqsort 实现，在「完全随机 / 几乎有序 / 高度有序」三个低结构场景落后约 1.1~1.15x，这是形态识别与重复密度采样的固定开销

---

## 复现基准测试

```bash
cd ACES
g++ ACES.cpp -o ACES.exe -std=c++2a -O3
./ACES.exe               # 多规模扫描
./ACES.exe -DSPECIAL     # 只跑 N=1e7
```

基准对比 `aces::sort` / `std::sort` / pdqsort / timsort，每个用例排序后都会做严格升序校验，结果错误会以 `ERROR` 打印。

`example.cpp` 是接口与正确性自测：

```bash
g++ example.cpp -o example.exe -std=c++2a -O3
./example.exe
```

---

## 正确性与使用限制

**值类型要求**（编译期强制）：

```cpp
static_assert(std::is_nothrow_move_constructible_v<T>);
static_assert(std::is_nothrow_move_assignable_v<T>);
```

移动操作必须 `noexcept`。这与 STL 排序的既有契约一致（`std::sort` 同样假定 `swap` 不抛异常）。

**异常安全**：临时缓冲分配失败（`std::bad_alloc` / `std::length_error`）不会崩溃，而是静默降级到原地 pdqsort 或 `std::stable_sort`。

**内存**：`sort` / `stable_sort` 需要 O(n) 的线程局部临时缓冲，只增不缩。排过超大数组后如需回收内存：

```cpp
aces::release_buffer<int>();
```

**线程安全**：缓冲是 `thread_local`，不同线程各自持有，互不干扰。

**不适用场景**：`nth_element` 在重复值极多的数据上依赖 DNF 划分，与 `std::nth_element` 行为一致；`partial_sort` 为堆实现，不针对近有序数据优化。

---

## 变更记录

### 1.17.0

- 修复 `stable_sort` **不稳定**的缺陷：`binary_insertion_sort` 使用 `std::lower_bound` 会把新元素插到相等元素之前，导致相对顺序反转；改为 `std::upper_bound`
- 修复 `three_way_partition` 的 ninether 采样越界：`step = n / 8` 在 `n` 可被 8 整除时会解引用 `*last`，非 `int` 类型上表现为随机 `std::bad_alloc`；改为 `(n - 1) / 8`
- `natural_merge_sort` 改为 ping-pong，每轮访存 3n → 2n，随机数据快约 39%
- 新增两路分区 pdqsort，按重复密度与 DNF 三路自适应路由；N=1e7 高度有序 205.2ms → 51.9ms
- run 统计结果改由调用方传入，消除归并路径里一次重复的 O(n) 扫描
- 路由修正：pipe organ 结构强制归并，避免扰动 pipe organ 被误路由到快排（316ms → 113ms）
- 缓冲分配失败的双异常捕获，`release_buffer` 改用 swap 立即归还内存
- 基准新增「完全有序」用例

### 1.16.0

- 首次以 header-only 库形式发布，提供 `sort` / `stable_sort` / `partial_sort` / `nth_element` / `release_buffer` / `version`
