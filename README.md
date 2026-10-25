# ACES — Almost-sorted Optimization Sorting Library

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17%2B-blue.svg)]()
[![Header-only](https://img.shields.io/badge/header--only-yes-brightgreen.svg)](aces.h)

Header-only 排序库，面向**近有序 / 结构化**数据优化，同时在全随机数据上保持与 `std::sort` 持平。

- 单一头文件 [`aces.h`](aces.h)，C++17 起，仅依赖标准库，无需编译或链接
- 不稳定的 `sort` 会自动识别数据形态并选择最优路径
- 提供稳定的 `stable_sort` 以及 `partial_sort` / `nth_element`

当前版本 **1.17.0**，变更见 [CHANGELOG.md](CHANGELOG.md)。

---

## 目录

- [快速开始](#快速开始)
- [接口](#接口)
- [sort 的路由策略](#sort-的路由策略)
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
| `aces::stable_sort(first, last [, comp])` | **稳定** | 递归归并 + 二分插入 | 相等元素保持原有相对顺序 |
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

## 性能

N = 10,000,000，`int`，GCC `-O3`。每项取 3 次运行的最快值，数据拷贝不计入计时，正确性校验在计时之外执行。原始输出单位为微秒，下表换算为毫秒。

### sort（不稳定，四算法横向对比）

| 场景 | ACES | std::sort | pdqsort | timsort | vs std |
|------|------|-----------|---------|---------|--------|
| 完全随机 | 534.7 ms | 556.9 ms | **526.8 ms** | 751.8 ms | 1.04x |
| 完全有序 | **2.04 ms** | 67.4 ms | 47.7 ms | 5.81 ms | **33.0x** |
| 几乎有序(1%交换) | 74.9 ms | 79.6 ms | **68.9 ms** | 97.9 ms | 1.06x |
| 高度有序(0.1%交换) | 54.5 ms | 67.6 ms | **50.8 ms** | 65.8 ms | 1.24x |
| 完全逆序 | **3.20 ms** | 46.9 ms | 51.3 ms | 6.89 ms | **14.7x** |
| 大量重复(100值) | **145.0 ms** | 212.3 ms | 164.3 ms | 392.3 ms | 1.46x |
| 少量重复(10值) | **83.4 ms** | 124.1 ms | 85.4 ms | 293.7 ms | 1.49x |
| 锯齿(period=4) | **44.4 ms** | 109.1 ms | 49.4 ms | 241.9 ms | 2.46x |
| pipe organ | **7.69 ms** | 455.5 ms | 147.1 ms | 10.1 ms | **59.2x** |
| 扰动 pipe organ(0.1%) | **58.8 ms** | 281.9 ms | 144.2 ms | 67.5 ms | 4.79x |
| 扰动 pipe organ(1%) | **83.2 ms** | 221.7 ms | 175.8 ms | 103.9 ms | 2.67x |

要点：

- 11 个用例中 10 个优于 `std::sort`，pipe organ 达 59 倍，完全有序达 33 倍
- 完全随机与 `std::sort` 基本持平（1.04x）
- 在「完全随机 / 几乎有序 / 高度有序」三个低结构场景落后 pdqsort 约 3%~9%，这是形态识别与重复密度采样的固定开销
- 参考实现 pdqsort / timsort 在基准中均做了结果校验，timsort 在完全有序、pipe organ 上同样很强

### stable_sort（稳定）

| 场景 | ACES | std::stable_sort | vs std |
|------|------|------------------|--------|
| 完全随机 | 702.5 ms | **640.2 ms** | 0.91x |
| 完全有序 | **2.01 ms** | 58.3 ms | **29.0x** |
| 几乎有序(1%交换) | **89.1 ms** | 94.0 ms | 1.05x |
| 高度有序(0.1%交换) | **66.7 ms** | 82.5 ms | 1.24x |
| 完全逆序 | **84.6 ms** | 94.6 ms | 1.12x |
| 大量重复(100值) | 354.3 ms | **310.3 ms** | 0.88x |
| 少量重复(10值) | 257.7 ms | **225.0 ms** | 0.87x |
| 锯齿(period=4) | 201.6 ms | **177.9 ms** | 0.88x |
| pipe organ | **53.3 ms** | 83.4 ms | 1.57x |
| 扰动 pipe organ(0.1%) | **81.6 ms** | 97.9 ms | 1.20x |
| 扰动 pipe organ(1%) | **101.8 ms** | 108.8 ms | 1.07x |

**已知短板**：在重复值密集与锯齿数据上，`stable_sort` 比 `std::stable_sort` 慢 9%~13%。ACES 的稳定排序走朴素的二分插入 + 递归归并，没有实现 std 那样的自适应分块归并（adaptive merge with galloping）。结构化数据上仍明显领先。

### partial_sort / nth_element

`partial_sort`（取前 1% 小）在全部 11 个用例上与 `std::partial_sort` 相当（0.97x~1.01x），两者都是堆实现。

`nth_element`（取中位数）完全随机下比 `std::nth_element` 快约 20%（51.8 ms vs 61.9 ms），结构化数据上略慢 3%~11%。

> 以上为单机单次运行结果，不同 CPU 与编译器版本会有差异。基准程序支持任意机器复现，见下节。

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
│   └── benchmark.cpp       # 与 std::sort / pdqsort / timsort 的对比基准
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
```

基准程序输出分四组，覆盖全部四个排序接口：

| 分组 | 对比对象 | 说明 |
|------|----------|------|
| `[sort]` | `std::sort` / pdqsort / timsort | 四种不稳定全排序算法横向对比 |
| `[stable_sort]` | `std::stable_sort` | 稳定全排序 |
| `[partial_sort]` | `std::partial_sort` | 取前 k 小（k = n/1000） |
| `[nth_element]` | `std::nth_element` | 定位中位数 |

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

有意义但收益有限（约 1.0~1.05x）。ACES 的价值集中在近有序、含长有序段、大量重复、pipe organ 等结构化形态。

---

## 许可

[MIT](LICENSE) © 2026 陆瑜瀚
