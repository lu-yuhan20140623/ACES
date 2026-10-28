# ACES — Almost-sorted Optimization Sorting Library

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17%2B-blue.svg)]()
[![Header-only](https://img.shields.io/badge/header--only-yes-brightgreen.svg)](aces.h)

Header-only 排序库，面向**近有序 / 结构化**数据优化，同时在全随机数据上保持与 `std::sort` 持平。

- 单一头文件 [`aces.h`](aces.h)，C++17 起，仅依赖标准库，无需编译或链接
- 不稳定的 `sort` 会自动识别数据形态并选择最优路径
- 稳定的 `stable_sort` 对整型键走 LSD 基数排序，其余走自然 run 归并（ping-pong 缓冲 + galloping）
- 另提供 `partial_sort` / `nth_element`

当前版本 **1.19.1**，变更见 [CHANGELOG.md](CHANGELOG.md)。

---

## 目录

- [快速开始](#快速开始)
- [接口](#接口)
- [sort 的路由策略](#sort-的路由策略)
- [stable_sort 的路由策略](#stable_sort-的路由策略)
- [性能](#性能)
- [工程结构与构建](#工程结构与构建)
- [正确性与使用限制](#正确性与使用限制)
- [常见问题](#常见问题)

---

## 快速开始

复制 `aces.h` 进项目，直接 include：

```cpp
#include "aces.h"
#include <vector>

std::vector<int> v = {5, 3, 8, 1, 9, 2};

aces::sort(v.begin(), v.end());                    // 不稳定，近有序优化
aces::stable_sort(v.begin(), v.end());             // 稳定
aces::sort(v.begin(), v.end(), std::greater<>{});  // 自定义比较器
```

编译，无需链接任何库：

```bash
g++ main.cpp -o main -std=c++17 -O2
```

更多用法见 [`examples/basic.cpp`](examples/basic.cpp)。

### 用 CMake 引入

```cmake
# 方式一：add_subdirectory 后链接
add_subdirectory(third_party/ACES)
target_link_libraries(your_target PRIVATE ACES::aces)

# 方式二：安装后 find_package
#   cmake -B build -DACES_BUILD_EXAMPLES=OFF -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF
#   cmake --install build --prefix <prefix>
find_package(ACES REQUIRED)
target_link_libraries(your_target PRIVATE ACES::aces)
```

---

## 接口

| 接口 | 稳定性 | 实现 | 说明 |
|------|--------|------|------|
| `aces::sort(first, last [, comp])` | 不稳定 | 形态识别 + 归并/快排 | 主接口，近有序数据显著加速 |
| `aces::stable_sort(first, last [, comp])` | **稳定** | 基数排序 / 自底向上归并 | 整型键走 LSD 基数排序，其余走归并；相等元素保持原有相对顺序 |
| `aces::partial_sort(first, mid, last [, comp])` | 不稳定 | 堆 | `[first, mid)` 存放前 k 小且有序 |
| `aces::nth_element(first, nth, last [, comp])` | 不稳定 | introselect | `nth` 位置存放第 n 小元素 |
| `aces::release_buffer<T>()` | — | — | 释放该线程为该类型缓存的临时缓冲 |
| `aces::version()` | — | — | 返回版本号字符串 |

所有接口均提供带 `comp` 与不带 `comp`（默认 `std::less<>`）两个重载。

---

## sort 的路由策略

`aces::sort` 不做"一刀切"，而是先采样判断数据形态：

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

**归并用 ping-pong。** 相邻两轮在「原数组」与「临时缓冲」之间交替，每轮只有 2n 次访存；末轮若落在缓冲里才整体搬回一次。比传统"每轮搬回原位"的 3n 访存快约 40%。

**pdqsort 有两套分区，按数据特征选用。** DNF 三路划分擅长重复值密集的数据，但它无法报告"本区间已按 pivot 分好"这一信息，导致近有序数据上每一层都要完整递归。两路分区可以返回 `already_partitioned`，配合 `partial_insertion_sort` 能在近有序数据上大幅早退。实测 N=1e7 高度有序：2 路 51.9ms，DNF 205.2ms。因此用 64 点采样统计相邻相等对数来路由，重复值密集时才用 DNF。

**超长 run 是走归并的强信号。** 只看 run 数量会误判 `扰动 pipe organ`——它的 run 结构与高度有序几乎相同（约 2 万个碎 run），但逆转后半段后两半值域完全重叠，两路快排会出现病态划分（316ms vs 归并 113ms）。因此路由同时接受「存在 ≥ n/16 的长 run」和「已识别出 pipe organ 结构」两个条件。

---

## stable_sort 的路由策略

`aces::stable_sort` 同样先判形态，再在「比较类归并」与「整数基数排序」之间选择：

```
已升序                       → 直接返回
前 1024 点采样估计逆序占比
├─ 采样全部逆序              → 完整校验严格递减 → 整体 reverse
└─ 其余
    ├─ 整型 + 默认 less，且（规模 ≤ 65536 或数据无结构）→ LSD 基数排序（稳定）
    └─ 其余（大数组但有结构 / 自定义比较器 / 非整型） → 自底向上归并 + ping-pong
```

**基数排序是稳定的，且只适用于整型键。** LSD 基数排序从左到右散射，同键元素保持原始相对顺序，天然满足稳定语义。值为整型且比较器恰为默认 `std::less` 时启用：

- 每趟 11 位，32 位键只需 3 趟（8 位数字则需 4 趟）
- 一趟读同时统计所有趟的桶计数，省掉后几趟的独立计数读
- 某趟若全部键落在同一桶（值域极窄，例如只有 10 种取值）则该趟是恒等变换，直接跳过——重复值密集场景常只做 1 趟

**归并对有结构的数据更省。** 基数排序的趟数固定，成本与数据形态无关；归并则在近有序、含长单调段（pipe organ）的数据上能整体搬运有序段而不逐个比较。因此用 1024 点采样估计「逆序相邻对」占比，并检测开头是否存在长单调前缀：无结构（随机 / 重复密集 / 锯齿）走基数排序，有结构走归并。

**插入排序用 `std::upper_bound`。** 二分插入若用 `lower_bound` 会把新元素插到相等元素之前，稳定排序立刻变不稳定（1.17.0 修复的缺陷）。

---

## 性能

N = 10,000,000，`int`，GCC `-O3`。每项取 3 次运行的最快值，数据拷贝不计入计时，正确性校验在计时之外执行。原始输出单位为微秒，下表换算为毫秒。

### sort（不稳定，四算法横向对比）

| 场景 | ACES | std::sort | pdqsort | timsort | vs std | vs pdq |
|------|------|-----------|---------|---------|--------|--------|
| 完全随机 | **841.5 ms** | 878.7 ms | 871.3 ms | 1203.2 ms | 1.04x | 1.04x |
| 完全有序 | **3.18 ms** | 126.5 ms | 86.3 ms | 8.60 ms | **39.8x** | **27.1x** |
| 几乎有序(1%交换) | 130.1 ms | 148.0 ms | **118.7 ms** | 151.9 ms | 1.14x | 0.91x |
| 高度有序(0.1%交换) | 94.4 ms | 132.7 ms | **89.5 ms** | 105.1 ms | 1.41x | 0.95x |
| 完全逆序 | **5.39 ms** | 81.8 ms | 89.7 ms | 11.1 ms | **15.2x** | **16.6x** |
| 大量重复(100值) | **251.1 ms** | 352.4 ms | 278.6 ms | 645.7 ms | 1.40x | 1.11x |
| 少量重复(10值) | **140.9 ms** | 206.1 ms | 144.8 ms | 490.0 ms | 1.46x | 1.03x |
| 锯齿(period=4) | **74.5 ms** | 177.1 ms | 83.4 ms | 396.1 ms | 2.38x | 1.12x |
| pipe organ | **12.5 ms** | 793.2 ms | 248.6 ms | 14.4 ms | **63.4x** | **19.9x** |
| 扰动 pipe organ(0.1%) | 117.6 ms | 477.4 ms | 253.4 ms | **115.6 ms** | 4.06x | 2.15x |
| 扰动 pipe organ(1%) | **158.9 ms** | 392.2 ms | 301.4 ms | 186.9 ms | 2.47x | 1.90x |

要点：

- 11 个用例在本机均不慢于 `std::sort`；pipe organ 达 63 倍、完全有序达 40 倍，这类差异属于数量级，跨环境稳定
- 完全随机与 `std::sort` / pdqsort 的差异在 ±5% 内，属于不可下结论的区间（见「测量环境与波动」）
- 「几乎有序 / 高度有序」落后 pdqsort 约 5%~10%，这是形态识别与重复密度采样的固定开销；该差距较小，换编译器后幅度会变
- 参考实现 pdqsort / timsort 在基准中均做了结果校验，timsort 在完全有序、pipe organ 上同样很强

### stable_sort（稳定）

| 场景 | ACES | std::stable_sort | timsort | vs std | vs tim |
|------|------|------------------|---------|--------|--------|
| 完全随机 | **106.1 ms** | 850.0 ms | 1006.6 ms | **8.01x** | 9.49x |
| 完全有序 | **2.59 ms** | 73.1 ms | 6.94 ms | **28.17x** | 2.67x |
| 几乎有序(1%交换) | 148.7 ms | **112.6 ms** | 137.3 ms | 0.76x | 0.92x |
| 高度有序(0.1%交换) | 54.0 ms | 94.7 ms | 88.0 ms | **1.75x** | 1.63x |
| 完全逆序 | **4.47 ms** | 103.4 ms | 7.96 ms | **23.15x** | 1.78x |
| 大量重复(100值) | **19.5 ms** | 405.0 ms | 529.0 ms | **20.82x** | 27.20x |
| 少量重复(10值) | **17.5 ms** | 285.4 ms | 392.3 ms | **16.27x** | 22.37x |
| 锯齿(period=4) | **18.8 ms** | 223.2 ms | 331.0 ms | **11.84x** | 17.56x |
| pipe organ | 12.5 ms | 94.5 ms | **12.2 ms** | **7.56x** | 0.97x |
| 扰动 pipe organ(0.1%) | **53.5 ms** | 109.8 ms | 86.9 ms | **2.05x** | **1.63x** |
| 扰动 pipe organ(1%) | 146.4 ms | **127.5 ms** | 141.5 ms | 0.87x | 0.97x |

1.19.0 用自然 run 检测 + galloping 归并替掉固定块宽（24）的等宽两两归并，此前相对 timsort 的短板被补齐：

| 场景 | 1.18.2 | 1.19.0 | 变化 |
|---|---|---|---|
| pipe organ | 144.0 ms（0.13x tim） | 12.5 ms（0.97x tim） | **快 11.5 倍** |
| 高度有序(0.1%交换) | 153.2 ms | 54.0 ms | 快 2.8 倍 |
| 扰动 pipe organ(0.1%) | 211.4 ms | 53.5 ms | 快 4.0 倍 |
| 几乎有序(1%交换) | 206.4 ms | 148.7 ms | 快 28% |
| 完全随机 | 149.7 ms | 106.1 ms | 快 29% |

无结构数据仍由基数排序数倍领先（随机 8.0x、重复值 16x~21x、锯齿 11.8x）。「几乎有序 1%」与「扰动 pipe organ 1%」两项落在 0.76x~0.87x，属于不可下结论的小幅差异区间。

> 上表为 `int` 且使用默认 `std::less` 时的结果，此时走基数排序。换成自定义比较器或非整型值类型时，`stable_sort` 走自然 run 归并：本机实测在 0.72x~0.99x 之间，方向为略慢但幅度随编译配置变化大；pipe organ 等强结构化数据仍有领先。

> 基准的 `[stable_sort]` 组并列输出 timsort（同为稳定排序），用 `vs tim` 列反映「同类实现」之间的差距。1.18.2 时 timsort 在 pipe organ 上领先 7.6 倍（18.8 ms vs 144.0 ms），1.19.0 加入 galloping 后差距消失（12.5 ms vs 12.2 ms）。

### partial_sort / nth_element

`partial_sort`（取前 0.1% 小）除「几乎有序」一项为 0.83x 外，其余 10 项均在 0.93x~1.06x 之间，与 `std::partial_sort` 基本相当，两者都是堆实现。

`nth_element`（取中位数）在结构化的 pipe organ 系列上快 5~8 倍（10.7 ms vs 83.4 ms），完全随机与锯齿上快 8%~12%；在高度有序、大量重复上偏慢 10%~31%。

### 值类型与比较器

上面两组数据都是 `int` + 默认 `std::less`。换成别的值类型后，基数排序路径失效，实际走的是比较排序。N=1e5 实测（微秒）：

| 类型 / 比较器 | 场景 | sort ACES | sort std | stable ACES | stable std |
|---|---|---|---|---|---|
| `long long` / less | 完全随机 | 8737 | **6917** | **1826** | 8323 |
| `double` / less | 完全随机 | **8734** | 9127 | **9576** | 9770 |
| `std::string` / less | 完全随机 | **30494** | 31596 | **32890** | 33383 |
| `Record` / 按 key | 完全随机 | 7757 | **7416** | **9797** | 8433 |
| `int` / `greater<>` | 完全随机 | **6735** | 7426 | 9860 | **9231** |
| `int` / 按低 8 位 | 完全随机 | **4343** | 5167 | 7336 | **6305** |
| `std::string` / less | pipe organ | **2144** | 48020 | **14552** | 17623 |
| `Record` / 按 key | 完全有序 | **41** | 1231 | **42** | 810 |

表格中加粗只是标出该次运行更小的那个数，**不代表跨环境结论**。尤其 `long long` 一行记录的是 0.79x，而同一配置复跑同一份代码会变成 1.06x——本表只用于看量级，逐项优劣以下一节跨配置的结果为准。

要点（需结合下文的「测量环境与波动」一起看）：

- **结构化数据上的优势与值类型无关**：`std::string` 的 pipe organ 仍快一个数量级以上（比较长字符串代价高，扫描出的顺序信息更值钱）
- **全随机数据上 `sort` 与 `std::sort` 方向不定**：本机不同配置下比值在 0.98x~1.14x 之间摆动，既有 ACES 略快也有略慢，不应据此断言谁更优
- **`stable_sort` 的非整型路径通常略慢**：自定义比较器与非整型值类型无法走基数排序，实测在 0.72x~0.99x；方向一致但幅度随编译配置变化明显
- **只有基数排序路径的优势方向稳定**：`int` + 默认 `std::less` 且数据无结构时，四种配置下均为 10x 以上

上表的绝对数字来自单次运行（`-O2`），仅作量级参考；判定优劣请以下一节的跨配置结果为准。

### antiqsort 对抗性输入

按 McIlroy「A Killer Adversary for Quicksort」的方式构造：数据不预先生成，而是在每次比较时现场给未定值元素赋值，使比较序列专门针对被测算法构成最坏情况。对手给出的结果始终自洽，因此排序结果仍必须正确。n=20000：

| 算法 | 耗时 | 比较次数 | 占 n·log₂n 倍数 |
|---|---|---|---|
| naive_qsort（无坏划分检测，对照） | 280.4 ms | 199 990 000 | 700x（= n²/2） |
| **ACES `sort`** | **1.51 ms** | **481 389** | **1.7x** |
| `std::sort` | 2.14 ms | 879 334 | 3.1x |
| **ACES `stable_sort`** | **0.34 ms** | **270 173** | **0.9x** |
| `std::stable_sort` | 0.48 ms | 276 533 | 1.0x |

朴素快排被精确压到 n²/2 次比较，说明对手有效；ACES 的坏划分计数（3 次后回退堆排序）把它稳稳拉回 O(n log n)，且结果全部通过对手键值校验。测试里以 `30·n·log₂n` 为上限断言，防止将来改动引入平方级退化。

### 针对路由判据的对抗性数据

antiqsort 攻击的是「比较排序」这一大类，而 ACES 的复杂度主要来自路由判据的采样——采样只覆盖很小一部分数据，因此可以用极少的改动把算法骗到错误的路径上。`benchmark/adversarial.cpp` 逐一构造了这些输入，每项都给「对抗数据」与「抹掉对抗特征的对照数据」两行，同进程测量，**「代价」= 对抗数据耗时 / 对照数据耗时**，只反映判据被误导的开销，与编译器、CPU 无关。

sort，N=1e6（两次运行，比值可复现）。同类型对照列 `pdqsort` 取自 `benchmark/reference_sorts.h` 中的 orlp/pdqsort 简化版：

| 场景 | 攻击的判据 | ACES(us) | pdqsort | std(us) | vs pdq | vs std | 代价 |
|---|---|---|---|---|---|---|---|
| pipe organ 误判 | 中点后 200 对下降 > 0.6 → 强制碎 run 归并（下降段 300 元素 / 150 元素两档） | 86633~89333 / 84232~86706 | 60180~62124 | 61832~66585 | **0.68x~0.74x** | 0.69x~0.79x | **1.37x~1.49x** |
| 重复采样欺骗 → DNF | 40 个采样点同值即判「重复密集」 | 11448 / 11596 | 9443 / 10751 | 12674 / 12374 | **0.82x~0.93x** | 1.07x~1.11x | **1.90x~2.03x** |
| 趋势采样欺骗 | `detect_trend` 只看前 200 对 | 61789 / 63078 | 57464 / 60003 | 62600 / 64427 | 0.93x~0.95x | 1.01x~1.02x | 1.07x~1.08x |
| 递减前缀欺骗 | 前 200 递减 → 整段 reverse 后重入高有序路径 | 65916 / 67825 | 61903 / 66111 | 65094 / 67182 | 0.91x~1.00x | 0.99x | 1.02x~1.10x |
| 碎 run 恰达归并阈值 | run 数 = n/1000 触发自然归并 | 42775 / 41725 | 42573 / 43682 | 49765 / 49514 | 1.00x~1.05x | 1.16x~1.19x | 0.89x~0.90x（**判据正确**，非弱点） |

stable_sort，N=4e6（同类型对照用 timsort，两次运行，1.19.1）：

| 场景 | 攻击的判据 | ACES(us) | vs tim | vs std | 代价 |
|---|---|---|---|---|---|
| 8192 单调前缀 | 旧判据 `has_long_monotone_prefix` 上限固定 8192 | 25078 / 20202 | 15.5x / 19.3x | 12.8x / 15.7x | 1.01x / 0.95x（1.18.2 时 **14x**） |
| 4096 单调前缀 | 前缀减半，验证判据余量 | 22723 / 20747 | 17.3x / 18.6x | 13.9x / 15.3x | 1.05x / 0.77x |
| 1024 采样对修正 | 把 1024 个等距相邻对逐个修成升序 | 23423 / 22980 | 16.9x / 17.1x | 13.7x / 13.9x | 1.05x / 1.09x（1.18.2 时 **13x**） |
| 2048 采样对修正 | 采样点改得更多 | 22059 / 20644 | 17.9x / 18.8x | 14.6x / 15.4x | 0.99x / 0.90x |
| 16384 采样对修正 | 16 倍采样点，逼近全量 | 21846 / 20928 | 18.0x / 18.6x | 14.4x / 15.2x | 0.93x / 1.04x |

判据收紧后不能把合法结构化数据一起挡在门外，因此另测真实结构数据（无对照行，代价列不适用）：

| 场景 | ACES(us) | vs tim | vs std |
|---|---|---|---|
| pipe organ（真实） | **5276 / 5164** | 0.99x / 1.03x | **6.33x / 6.41x** |
| 近有序 0.1% 交换 | **16303 / 16377** | **1.82x / 1.78x** | **2.17x / 2.14x** |
| 近有序 1% 交换 | 51034 / 48848 | 1.05x / 1.07x | 0.86x / 0.85x |

三条结论（1.19.1 更新）：

1. **`stable_sort` 的采样类判据已不再是弱点，随机数据无额外开销**。1.18.2 时仅需修改 1024 对相邻元素（0.03% 的数据）或让开头 8192 个元素单调（0.2% 的数据），随机数据就会从基数排序改走归并，代价 12~16 倍。修复分两层：`run_structure_gate` 让采样只作候选、由真实 run 计数作最终判定（伪造采样点改不了 run 数）；`near_sorted_verified` 的逐前缀提前退出（1.19.1）把复核扫描从「随机数据要读 25% 的数组」压到「几百个元素内失败」，对抗数据的代价降到 0.77x~1.09x，即噪声量级，同时保持 13x~19x 于 `std::stable_sort`。
2. **`sort` 的 pipe organ 检测与重复密度采样可被欺骗，且被误导后会输给 pdqsort**。pipe organ 判真会置 `prefer_merge`，直接跳过 run 数判据，等于放弃了「碎 run 交给快排」的保护，代价 1.37x~1.49x（下降段 150 / 300 元素两档）、相对 pdqsort 掉到 0.68x~0.74x；重复密度判据只需 40 个采样点同值就能把近有序数据推给 DNF，而 DNF 没有 `already_partitioned` 早退信号，代价约 1.7x~1.9x。这两项是本套对抗数据中唯一让 ACES 落后 pdqsort 的场景，`sort` 侧尚未修复。
3. **趋势采样与 run 数阈值经检验不是弱点**。趋势采样被误导只损失 4%~8%（只是多一次 O(n) run 扫描），vs pdqsort 仍在 0.93x~0.95x；run 数恰好达到阈值时归并反而比 pdqsort 快 0%~2%、比 std 快 9%~23%，说明 `n/1000` 这条线定得合适。

> 所有对抗数据均通过正确性校验（`std::is_sorted`），这里是「变慢」而非「排序错误」。

### 测量环境与波动

**这些数字只描述一台机器、一个编译器。** 本机为 Windows + GCC 16.1.0（MSYS2 UCRT64）、`-O2`。换成别的编译器、优化级别或 CPU，小幅差异会改变幅度，甚至翻转方向——因此在别处看到的「谁快谁慢」以各自实测为准，本文只对**方向稳定、量级大**的结论下判断。

为验证这一点，把同一份对比代码分别用 4 种配置编译（`-O2`、`-O3`、`-O2 -march=native`、`-O3 -march=native`），每种配置再各跑 2 次，N=1e5，记录 `ACES 耗时 / std 耗时`：

| 组合 | 比值范围（4 配置 × 2 次） | 是否可作结论 |
|---|---|---|
| `sort`：`int` 全随机 | 0.98x ~ 1.10x | 否，方向会翻转 |
| `sort`：`long long` 全随机 | 1.01x ~ 1.14x | 否，幅度不稳 |
| `sort`：`Record` 全随机 | 0.97x ~ 1.12x | 否，方向会翻转 |
| `sort`：`int` + `greater<>` 全随机 | 0.99x ~ 1.12x | 否，方向会翻转 |
| `sort`：`int` + 按低 8 位比较 | 1.19x ~ 1.26x | 是，稳定领先约 20% |
| `stable_sort`：`int` 近有序 1% | 0.72x ~ 0.99x | 方向一致，但幅度不可引用 |
| `stable_sort`：`int` + `greater<>` 全随机 | 0.78x ~ 0.96x | 方向一致，但幅度不可引用 |
| `stable_sort`：`int` + 按低 8 位比较 | 0.82x ~ 0.91x | 方向一致，但幅度不可引用 |
| `stable_sort`：`Record` 全随机 | 0.89x ~ 0.96x | 方向一致，但幅度不可引用 |
| `stable_sort`：`int` 重复 10 值 | 13.3x ~ 16.3x | 是，数量级领先 |

同一配置内复跑的抖动同样明显：`stable_sort` + `greater<>` 在 `-O2` 下两次运行分别是 0.78x 与 0.96x；`sort` + `int` 全随机在两次运行中分别是 1.02x 与 0.98x（连方向都变了）。

由此得到的判读规则：**比值落在 0.8x~1.2x 之间时，本文不下结论**；只有差异达到数量级、或者存在结构性原因（基数排序免比较、形态识别跳过整段有序区）时，才可以认为结论跨环境成立。据此保留的稳定结论只有三类：

1. 整型 + 默认 `std::less` 且数据无结构时，`stable_sort` 走基数排序，快一个数量级以上
2. 近有序、pipe organ 等有结构数据上，`sort` 比 `std::sort` 快数倍到数十倍
3. antiqsort 对抗性输入下，ACES 保持 O(n log n)（既有坏划分回退机制，也有测试断言兜底）

> 以上为单机结果，不同 CPU 与编译器版本会有差异。基准程序支持任意机器复现，见下节。

---

## 工程结构与构建

```
ACES/
├── aces.h                  # 库本体，单头文件
├── CMakeLists.txt          # 可选：CMake 引入 / 构建示例与测试
├── examples/
│   └── basic.cpp           # 用法示例
├── tests/
│   └── test_aces.cpp       # 断言式正确性测试 + 随机模糊测试
├── benchmark/
│   ├── benchmark.cpp       # 对比基准（4 个排序接口 + 值类型/比较器 + antiqsort）
│   ├── reference_sorts.h   # 参考实现：pdqsort / timsort / naive_qsort（仅基准用）
│   ├── antiqsort.h         # 对抗性输入生成器（仅测试/基准用）
│   └── adversarial.cpp     # 专门攻击路由判据的对抗性数据基准
├── CHANGELOG.md
├── LICENSE
└── README.md
```

### CMake 构建

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build

ctest --test-dir build --output-on-failure   # 运行测试
./build/aces_example                         # 运行示例
./build/aces_benchmark                       # 运行基准
```

可关闭不需要的目标：`-DACES_BUILD_EXAMPLES=OFF -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF`。

### 直接编译（不依赖 CMake）

```bash
g++ examples/basic.cpp   -I. -o basic   -std=c++17 -O2
g++ tests/test_aces.cpp  -I. -o tests   -std=c++17 -O2 && ./tests
g++ benchmark/benchmark.cpp -I. -o bench -std=c++17 -O3 && ./bench
g++ benchmark/adversarial.cpp -I. -o adv -std=c++17 -O2 && ./adv
```

`benchmark/benchmark.cpp` 输出四组，覆盖全部四个排序接口：

| 分组 | 对比对象 | 说明 |
|------|----------|------|
| `[sort]` | `std::sort` / pdqsort / timsort | 四种不稳定全排序算法横向对比，输出 `vs std` 与 `vs pdq` 两个倍率 |
| `[stable_sort]` | `std::stable_sort` / timsort | 稳定全排序，timsort 作为同类型对照，输出 `vs std` 与 `vs tim` |
| `[partial_sort]` | `std::partial_sort` | 取前 k 小（k = n/1000） |
| `[nth_element]` | `std::nth_element` | 定位中位数 |

另有两个与规模无关的分组：`[类型与比较器]`（7 种类型/比较器 × 5 种形态）与 `[antiqsort]`（对抗性比较序列）。

`benchmark/adversarial.cpp` 单独输出「针对路由判据的对抗性数据」两组（sort / stable_sort），每项给对抗数据与对照数据两行，并给出 `vs pdq` / `vs tim` 倍率与「代价」列，详见上文对应章节。

计时特性：

- 单位**微秒**，`steady_clock` 单调时钟
- 数据拷贝在计时区间之外，只测算法本身
- 每组取 3 次运行的最快值，抗调度抖动
- 正确性校验（含 `partial_sort` 前 k 个精确比对、`nth_element` 分区性质）在计时之外单独执行，不污染结果，出错会打印 `!! 结果错误`

参数 `-DSPECIAL` 只跑 N=1e7 单一规模。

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

**迭代器**：要求随机访问迭代器（`std::vector` / `std::array` / 原生指针等）。

**不适用场景**：`nth_element` 在重复值极多的数据上依赖 DNF 划分；`partial_sort` 为堆实现，不针对近有序数据优化。

---

## 常见问题

**Q：能直接替换 `std::sort` 吗？**

可以，接口形态一致且不要求额外链接。`sort` 是不稳定的，若业务依赖相等元素顺序，请改用 `stable_sort`。

**Q：为什么排过 1 亿个元素后内存没降下来？**

缓冲按线程缓存且只增不缩，避免下次分配开销。调用 `aces::release_buffer<T>()` 显式回收。

**Q：我的自定义类型要满足什么条件？**

移动构造与移动赋值必须 `noexcept`，否则编译期报错。若是大对象（如含 `std::string` 的结构体），额外移动开销可能变大，可考虑先排序索引。

**Q：数据完全随机，用它有意义吗？**

`sort` 在全随机数据上收益有限（约 1.04x），ACES 的价值集中在近有序、含长有序段、大量重复、pipe organ 等结构化形态。但 `stable_sort` 例外：整型键在全随机数据上走基数排序，也能快约 9 倍。

---

## 许可

[MIT](LICENSE) © 2026 陆瑜瀚
