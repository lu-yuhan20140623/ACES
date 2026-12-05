# ACES — Almost-sorted Optimization Sorting Library

[![License: MIT](https://img.shields.io/badge/license-MIT-blue.svg)](LICENSE)
[![C++17](https://img.shields.io/badge/C%2B%2B-17%2B-blue.svg)]()
[![Header-only](https://img.shields.io/badge/header--only-yes-brightgreen.svg)](aces.h)

Header-only C++ 排序库，面向**近有序 / 结构化**数据优化，在全随机数据上也不输 `std::sort`。

- 单一头文件 [`aces.h`](aces.h)，C++17 起，仅依赖标准库，无需编译或链接
- 不稳定的 `sort` 自动识别数据形态（趋势、run、重复密度、pipe organ），选择最优路径
- 稳定的 `stable_sort` 对整型键走 LSD 基数排序，其余走自然 run 归并（ping-pong + galloping）
- `stable_sort_inplace` 同语义但只用一块 ≤ 64 KB 的小缓冲，传 `0` 可完全零分配
- **1.23.0 新增多线程接口** `parallel_sort` / `parallel_stable_sort`：分块排序 + 并行归并树，
  1.24.0 起 pipe organ 类长 run 数据在并行入口交回串行的 O(n) 专用路径（稳定接口仅在
  N ≥ 4M 时用并行 run 归并）；整型无结构数据走并行基数排序
- 另提供 `partial_sort` / `nth_element`

当前版本 **1.24.5**，变更见 [CHANGELOG.md](CHANGELOG.md)。

---

## 目录

- [快速开始](#快速开始)
- [接口](#接口)
- [并行接口](#并行接口)
- [C API / 动态库](#c-api--动态库)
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

aces::parallel_sort(v.begin(), v.end());           // 多线程，线程数自动
aces::parallel_stable_sort(v.begin(), v.end());    // 多线程且稳定
```

编译，无需链接任何库：

```bash
g++ main.cpp -o main -std=c++17 -O2
```

使用并行接口时，Linux 需要链接 pthread（Windows 无需额外选项）：

```bash
g++ main.cpp -o main -std=c++17 -O2 -pthread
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

`ACES::aces` 会通过 `Threads::Threads` 把线程依赖传播给使用者。

---

## 接口

| 接口 | 稳定性 | 实现 | 说明 |
|------|--------|------|------|
| `aces::sort(first, last [, comp])` | 不稳定 | 形态识别 + 归并/快排 | 主接口，近有序数据显著加速 |
| `aces::stable_sort(first, last [, comp])` | **稳定** | 基数排序 / 自然 run 归并 | 整型键走 LSD 基数排序，其余走归并 |
| `aces::stable_sort_inplace(first, last [, comp [, buffer_bytes]])` | **稳定** | 小缓冲自适应归并 | 默认最多 64 KB 堆缓冲；`buffer_bytes = 0` 则零分配（O(n log²n)） |
| `aces::stable_sort_inplace(first, last, comp, buffer_bytes, mr)` | **稳定** | 同上，缓冲来自 `std::pmr::memory_resource*` | 自定义内存池；`mr = nullptr` 回落 `std::stable_sort` |
| `aces::parallel_sort(first, last [, comp [, threads]])` | 不稳定 | 并行基数 / 分块+归并树 | 多线程版本；`threads = 0` 自动 |
| `aces::parallel_stable_sort(first, last [, comp [, threads]])` | **稳定** | 同上，归并保持稳定 | 多线程版本；结果与 `stable_sort` 逐元素一致 |
| `aces::partial_sort(first, mid, last [, comp])` | 不稳定 | 堆 | `[first, mid)` 存放前 k 小且有序 |
| `aces::nth_element(first, nth, last [, comp])` | 不稳定 | introselect | `nth` 位置存放第 n 小元素 |
| `aces::release_buffer<T>()` | — | — | 释放该线程为该类型缓存的临时缓冲 |
| `aces::version()` | — | — | 返回版本号字符串 |

串行接口均提供带 `comp` 与不带 `comp`（默认 `std::less<>`）两个重载；
并行接口另有显式指定线程数的重载（见下一节）。

**C++20 下另有 ranges 重载（支持投影）**，语义与迭代器版本完全一致：

```cpp
std::vector<Record> v = ...;
aces::sort(v);                                     // 参数是 range，不再写 begin/end
aces::stable_sort(v, std::less<>{}, &Record::key); // 投影：直接按成员比较
aces::stable_sort_inplace(v, std::less<>{}, &Record::key);
aces::stable_sort_inplace(v, std::size_t{0});      // range + 缓冲预算
```

投影参数接受成员指针、成员函数或任意可调用体（内部用 `std::invoke`）。`partial_sort` /
`nth_element` 因为要额外传 `mid` / `nth`，没有 ranges 重载；并行接口目前只提供迭代器版本。

**`std::pmr`**：`stable_sort_inplace` 的小缓冲可以从你提供的 `memory_resource` 分配：

```cpp
std::pmr::monotonic_buffer_resource pool;
aces::stable_sort_inplace(v.begin(), v.end(), comp,
                          aces::STABLE_INPLACE_BUFFER_BYTES, &pool);
```

---

## 并行接口

### 用法

```cpp
std::vector<int> v = ...;
aces::parallel_sort(v.begin(), v.end());                  // 自动线程数
aces::parallel_sort(v.begin(), v.end(), std::greater<>{});// 自定义比较器
aces::parallel_sort(v.begin(), v.end(), std::less<>{}, 8); // 指定 8 线程

aces::parallel_stable_sort(v.begin(), v.end());           // 稳定，自动线程数
aces::parallel_stable_sort(v.begin(), v.end(), comp, 4);  // 稳定，4 线程
```

`threads = 0`（默认）表示自动：取 `std::thread::hardware_concurrency()`，再按
`PARALLEL_MAX_THREADS`（64）和「每个线程至少 `PARALLEL_MIN_CHUNK`（128K）个元素」收敛。
显式传入的线程数同样受这两条上限约束。

### 路由

并行接口不是简单地把串行算法拆到多线程，而是先判形态：

```
规模 < PARALLEL_MIN_SIZE(256K) 或线程数收敛到 1 → 串行实现
已升序                                          → 直接返回
严格递减                                        → 整体 reverse
pipe organ 类长 run（采样确认 run 数极少）       → 串行实现的 O(n) 专用路径
                                                  （稳定接口在 N ≥ 4M 时改用并行 run 归并）
无结构 + 整型 + 默认 less                        → 并行 LSD 基数排序
其余（近有序 / 非整型 / 自定义比较器）           → 分块串行排序 + 并行归并树
```

**并行基数排序。** 每趟分三步：各线程统计自己分片内每个桶的计数；汇总出每个线程的
桶起点（全局起点 + 前面分片之和）；各线程把自己的分片散射到目标数组。线程内从左到右
散射、线程间按分片顺序排位，所以同键元素保持原始相对顺序，稳定性与串行基数排序一致。
值域很窄（大量重复）时高位趟是恒等变换、串行只需 1 趟且已贴着内存带宽上限，此时并行
收不回线程开销，实现会自动交回串行。

**分块 + 归并树。** 把区间切成 p 段，每段用串行最优路径（pdqsort / 自然 run 归并）排好，
再做 ⌈log₂p⌉ 轮相邻两两归并。每轮内各对归并的读写区间互不重叠，因此不需要锁；
源与目标在数组和缓冲之间 ping-pong，每轮只有 2n 次访存。

**长 run 数据交回串行（实测更快）。** pipe organ 只有 2 个超长 run，串行 `sort_impl` /
`stable_sort_impl` 本身就有「整段反向 + 原地归并」的 O(n) 专用路径。并行拆分要先申请一块
n 元素缓冲、再把这一趟归并按二分摊开，调度与搬运开销收不回来：1.24.0 的并行 run 归并在
N=1e7 的 `parallel_sort` 上只有串行的 0.59 倍。因此 `parallel_sort` 对这类数据直接调用
串行实现；`parallel_stable_sort` 只在 N ≥ 4,000,000 时保留并行 run 归并（此时比串行快
约 1.1~1.2 倍），更小规模交回串行。

前置判定用「采样 run 计数」：每 256 个元素看一次方向变化，n/256 次访存即可区分
「2 个长 run」与「扰动 pipe organ 的碎 run」。被扰动的数据 run 数远超阈值，仍走
分块 + 归并树（实测比串行快 2.2~3.5 倍），不会误入串行。

### 稳定性与一致性

- `parallel_stable_sort` 与 `stable_sort` **逐元素一致**（同样稳定）
- `parallel_sort` 只保证有序（不稳定），在整型 + 默认 `less` 且数据无结构时走基数排序，
  因此比串行 `sort` 的 pdqsort 快一个数量级

### 内存

- 基数路径：一块 n 元素的缓冲
- 归并树路径：一块 n 元素的缓冲，外加各工作线程 ≤ n/p 的 `thread_local` 缓冲
- 自然 run 路径：一块 n 元素的归并缓冲
- 工作线程临时创建、调用结束即回收，不常驻；不会嵌套并行（工作线程内跑串行实现）

### 异常与降级

| 情况 | 行为 |
|------|------|
| 非连续区间（如 `std::deque`）、长度 > `INT_MAX`、比较器内重入 | 回落 `std::sort` / `std::stable_sort` |
| O(n) 缓冲分配失败 | 静默回落到串行实现，不向调用方抛异常 |
| 比较器在工作线程中抛异常 | 捕获后在调用线程重新抛出；元素集合不变 |
| 线程创建失败（如系统线程数耗尽） | 未启动的分片由主线程顺序补完，结果正确，只损失并行度 |
| 比较器内再次调用 aces 接口 | 内层回落 std 实现，不复用外层缓冲 |

### 性能

并行接口与**并行实现**比较才有意义。下表的对照是 GCC 的 GNU parallel mode
（`__gnu_parallel::sort` / `__gnu_parallel::stable_sort`，OpenMP，20 线程），
N=1e7、`int`、`-O3`，同一进程内交替测量。`vs 参考` = 参考并行耗时 / ACES 并行耗时，
大于 1 表示 ACES 更快。

| 场景 | ACES `parallel_sort` | GNU parallel sort | vs 参考 | ACES `parallel_stable_sort` | GNU parallel stable | vs 参考 |
|------|----------------------|-------------------|---------|-----------------------------|---------------------|---------|
| 完全随机 | **39.6 ms** | 115.8 ms | **2.92x** | **37.4 ms** | 111.8 ms | **2.99x** |
| 完全有序 | **2.5 ms** | 20.6 ms | **8.11x** | **2.5 ms** | 23.2 ms | **9.16x** |
| 几乎有序(1%交换) | **54.6 ms** | 57.7 ms | 1.06x | 45.7 ms | **29.1 ms** | 0.64x |
| 高度有序(0.1%交换) | **41.3 ms** | 64.7 ms | 1.57x | 34.2 ms | **27.8 ms** | 0.81x |
| 完全逆序 | **4.2 ms** | 18.8 ms | **4.47x** | **3.6 ms** | 23.9 ms | **6.61x** |
| 大量重复(100值) | **22.3 ms** | 48.0 ms | 2.15x | **22.7 ms** | 60.1 ms | 2.65x |
| 少量重复(10值) | **16.9 ms** | 32.7 ms | 1.94x | **18.7 ms** | 44.5 ms | 2.38x |
| 锯齿(period=4) | **18.3 ms** | 33.4 ms | 1.82x | **20.0 ms** | 39.1 ms | 1.95x |
| pipe organ | **9.7 ms** | 20.4 ms | **2.10x** | **11.7 ms** | 24.1 ms | **2.07x** |
| 扰动 pipe organ(0.1%) | **42.6 ms** | 60.0 ms | 1.41x | 42.9 ms | **28.7 ms** | 0.67x |
| 扰动 pipe organ(1%) | **45.3 ms** | 54.8 ms | 1.21x | 43.2 ms | **32.7 ms** | 0.76x |

要点：

- **无结构数据 ACES 明显领先**：随机、重复值、锯齿上 `parallel_sort` 领先 1.8~2.9 倍
  （并行 LSD 基数排序免比较），`parallel_stable_sort` 领先 1.9~3.0 倍
- **已排序 / 逆序领先更多（4.5~9.2 倍）**：ACES 用 O(n) 扫描直接返回或整体翻转，
  参考实现仍要走完整的并行归并流程
- **pipe organ 领先约 2.1 倍**：这类长 run 数据交回串行的 O(n) 专用路径（整段反向 +
  原地归并），与 ACES 串行耗时持平（9.7 ms vs 9.6 ms），但仍远快于 GNU 的并行归并。
  1.24.0 的并行 run 归并在 N=5e5 时只有串行的 0.27 倍，1.24.5 起一并修正
- **近有序与扰动 pipe organ 的稳定组仍落后（0.64~0.81x）**：GNU parallel mode 用并行
  **多路**归并，长 run 数据只需很少几轮搬运；ACES 的分块 + 二分归并树要做 ⌈log₂p⌉ 轮
  全量搬运，每轮都是 2n 访存，结构化数据上这部分成为主要成本
- 相对 ACES **串行**接口，`parallel_sort` 在随机数据上快约 19 倍、重复值 5~9 倍，
  `parallel_stable_sort` 随机与近有序约 3 倍（同一台 20 线程机器）
- 这是单机、单编译器、20 线程的结果；线程数、内存带宽与编译器实现都会改变幅度，
  尤其「近有序」这类比值接近 1 的项不宜跨环境引用

> 表中 ACES 的数值为一次运行，参考实现为同进程交替测量。基准程序支持任意机器复现，
> 没有 GNU parallel mode 的编译器会退回 `benchmark/reference_sorts.h` 中的分块并行归并作对照。

---

## C API / 动态库

除了直接 include 头文件，也可以把 ACES 编译成动态库，供 C、C#、Python（ctypes）、Rust 等调用。
C++ 项目仍建议用 `aces.h`：模板在调用点内联，比较器不会退化成间接调用，通常更快。

### 构建

```bash
cmake -B build -DACES_BUILD_DLL=ON -DACES_BUILD_EXAMPLES=OFF \
      -DACES_BUILD_TESTS=OFF -DACES_BUILD_BENCHMARK=OFF
cmake --build build --config Release
```

产物为 `aces.dll` 与导入库（MinGW 生成 `libaces.dll.a`，MSVC 需要 `.lib`）。不用 CMake 时：

```bash
g++ -O3 -std=c++17 -DACES_DLL_EXPORTS -shared -static-libgcc -static-libstdc++ \
    -I. dll/aces_dll.cpp -o aces.dll -Wl,--out-implib,libaces.dll.a
```

### 接口

[`dll/aces_dll.h`](dll/aces_dll.h) 用显式实例化导出 4 种类型的 C 函数，命名规则
`aces_<操作>_<类型>`，类型后缀为 `i32` / `i64` / `f32` / `f64`：

| 操作 | 说明 |
|------|------|
| `aces_sort_*` | 不稳定排序，近有序优化 |
| `aces_stable_sort_*` | 稳定排序 |
| `aces_stable_sort_inplace_*` | 稳定，小缓冲原地归并（`buffer_bytes = 0` 时零分配） |
| `aces_partial_sort_*` | `[0, k)` 存放前 k 小且有序 |
| `aces_nth_element_*` | 第 `nth` 小归位 |
| `aces_release_buffer_*` | 回收该线程类型缓冲 |
| `aces_version()` | 版本号字符串 |

```c
#include "aces_dll.h"

int32_t v[] = {5, 3, 9, 1};
aces_sort_i32(v, 4, NULL);             /* NULL = 升序 */
aces_stable_sort_i32(v, 4, my_cmp);    /* 自定义比较器：返回非 0 表示 a < b */
```

### 限制

- 只接受**连续内存**的指针区间，不支持迭代器或非连续容器
- 比较器是 C 函数指针，无法内联，因此比头文件版慢一些
- 对外只提供上述 4 种类型；其它类型请直接用 `aces.h`
- 并行接口暂不导出到 C API（线程数、异常语义都不适合跨语言边界）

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
    └─ 其余（大数组但有结构 / 自定义比较器 / 非整型） → 自然 run 归并 + ping-pong
         └─ 缓冲分配失败 → stable_sort_inplace（先试 64 KB 小缓冲，再零分配兜底）
```

**基数排序是稳定的，且只适用于整型键。** LSD 基数排序从左到右散射，同键元素保持原始相对顺序，天然满足稳定语义。值为整型且比较器恰为默认 `std::less` 时启用：

- 每趟 11 位，32 位键只需 3 趟（8 位数字则需 4 趟）
- 一趟读同时统计所有趟的桶计数，省掉后几趟的独立计数读
- 某趟若全部键落在同一桶（值域极窄，例如只有 10 种取值）则该趟是恒等变换，直接跳过

**归并对有结构的数据更省。** 基数排序的趟数固定，成本与数据形态无关；归并则在近有序、含长单调段（pipe organ）的数据上能整体搬运有序段而不逐个比较。因此用 1024 点采样估计「逆序相邻对」占比，并检测开头是否存在长单调前缀：无结构（随机 / 重复密集 / 锯齿）走基数排序，有结构走归并。

**galloping 只在值得的时候打开。** galloping 用一次二分把「同一侧连续可取走的一整段」整块搬运，对结构化数据收益很大；但它要为每个元素维护一次计数与分支。因此这一趟归并是否启用 galloping 由两个廉价信号决定：

- 采样估算的逆序相邻对占比 < 0.30（近有序、锯齿这类成簇重复的数据）
- 检测出的 run 数 ≤ n/24（pipe organ 及其扰动这类长 run 数据）

两者都不满足（随机、均匀重复值）时走无计数的逐元素归并。

**原地版本 `stable_sort_inplace`。** 同样的稳定语义，但最多只用一块**上限 64 KB** 的小缓冲
（`STABLE_INPLACE_BUFFER_BYTES`）：分治后合并时，任一侧能整段装进缓冲就直接搬进缓冲、
一次线性归并；两侧都超过缓冲时，从较长一侧切半、在另一侧二分定位、旋转后递归。显式传
`buffer_bytes = 0` 则完全不分配，退化为纯旋转版（O(n log²n)，额外空间只有调用栈）。
它同时是 `stable_sort` 的兜底路径。

**插入排序用 `std::upper_bound`。** 二分插入若用 `lower_bound` 会把新元素插到相等元素之前，稳定排序立刻变不稳定（1.17.0 修复的缺陷）。

---

## 性能

以下为**串行接口**的横向对比。N = 10,000,000，`int`，GCC `-O3`。每项取多次运行的最快值，
数据拷贝不计入计时，正确性校验在计时之外执行。原始输出单位为微秒，下表换算为毫秒。

### sort（不稳定，四算法横向对比）

| 场景 | ACES | std::sort | pdqsort | timsort | vs std | vs pdq |
|------|------|-----------|---------|---------|--------|--------|
| 完全随机 | 528.6 ms | 539.9 ms | **528.3 ms** | 741.6 ms | 1.02x | 1.00x |
| 完全有序 | **2.04 ms** | 71.1 ms | 46.9 ms | 5.38 ms | **34.8x** | **23.0x** |
| 几乎有序(1%交换) | 72.1 ms | 85.4 ms | **66.8 ms** | 98.3 ms | 1.18x | 0.93x |
| 高度有序(0.1%交换) | 53.5 ms | 73.4 ms | **49.7 ms** | 64.9 ms | 1.37x | 0.93x |
| 完全逆序 | **3.20 ms** | 45.7 ms | 50.3 ms | 6.75 ms | **14.3x** | **15.7x** |
| 大量重复(100值) | **149.6 ms** | 202.1 ms | 152.3 ms | 390.8 ms | 1.35x | 1.02x |
| 少量重复(10值) | **82.1 ms** | 129.5 ms | 88.2 ms | 292.8 ms | 1.58x | 1.07x |
| 锯齿(period=4) | **44.9 ms** | 104.2 ms | 70.3 ms | 236.4 ms | 2.32x | 1.56x |
| pipe organ | **7.96 ms** | 450.5 ms | 141.0 ms | 9.75 ms | **56.6x** | **17.7x** |
| 扰动 pipe organ(0.1%) | 70.3 ms | 281.3 ms | 141.8 ms | **65.6 ms** | 4.00x | 2.02x |
| 扰动 pipe organ(1%) | **98.2 ms** | 280.9 ms | 174.8 ms | 101.7 ms | 2.86x | 1.78x |

要点：

- 11 个用例均不慢于 `std::sort`；pipe organ 达 56 倍、完全有序达 35 倍，属于数量级差异
- 完全随机与 pdqsort 持平（1.00x），比 `std::sort` 快 2%
- 「几乎有序 / 高度有序」落后 pdqsort 约 7%，这是形态识别与重复密度采样的固定开销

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

> 上表为 `int` + 默认 `std::less` 的结果，此时走基数排序。换成自定义比较器或非整型值类型时，
> `stable_sort` 走自然 run 归并：强结构化数据仍有领先，随机与均匀重复值接近 `std::stable_sort`。

### stable_sort_inplace（稳定，小缓冲原地归并）

结果与 `stable_sort` 逐元素一致，但只申请一块**上限 64 KB** 的小缓冲。N=1e7、`int` 实测
（单次运行，机器存在并发负载，只看比值）：

| 场景 | 64 KB 缓冲 | vs std | 零分配(0) | vs std |
|------|-----------|--------|-----------|--------|
| 完全随机 | **957 ms** | 0.88x | 3016 ms | 0.28x |
| 完全有序 | **2.6 ms** | **29.6x** | 2.6 ms | **29.6x** |
| 几乎有序(1%交换) | **134 ms** | 0.82x | 249 ms | 0.44x |
| 高度有序(0.1%交换) | **90.7 ms** | 1.03x | 132 ms | 0.71x |
| 完全逆序 | **4.3 ms** | **23.9x** | 3.6 ms | **28.6x** |
| 大量重复(100值) | **468 ms** | 0.84x | 1380 ms | 0.28x |
| 少量重复(10值) | **323 ms** | 0.85x | 828 ms | 0.33x |
| 锯齿(period=4) | **241 ms** | 0.93x | 495 ms | 0.45x |
| pipe organ | **68.7 ms** | 1.36x | 180 ms | 0.52x |
| 扰动 pipe organ(0.1%) | **119 ms** | 0.89x | 248 ms | 0.43x |
| 扰动 pipe organ(1%) | **146 ms** | 0.85x | 354 ms | 0.35x |

- 默认路径已基本追平 `std::stable_sort`：11 项中 9 项落在 0.82x~1.03x，pipe organ 快 36%
- 缓冲收益在 16 KB 后饱和，因此默认取 64 KB
- 已升序 / 严格递减两条快路径让这两类数据仍有 20 倍以上领先，且与缓冲预算无关

### partial_sort / nth_element

`partial_sort`（取前 0.1% 小）除「几乎有序」一项为 0.83x 外，其余 10 项均在 0.93x~1.06x，
与 `std::partial_sort` 基本相当，两者都是堆实现。

`nth_element`（取中位数）在结构化的 pipe organ 系列上快 5~8 倍（10.7 ms vs 83.4 ms），
完全随机与锯齿上快 8%~12%；在高度有序、大量重复上偏慢 10%~31%。

### 值类型与比较器

上面两组数据都是 `int` + 默认 `std::less`。换成别的值类型后，基数排序路径失效，实际走的是
比较排序。N=1e5 实测（微秒）：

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

加粗只标出该次运行更小的那个数，**不代表跨环境结论**：

- **结构化数据上的优势与值类型无关**：`std::string` 的 pipe organ 仍快一个数量级以上
- **全随机数据上 `sort` 与 `std::sort` 方向不定**：不同配置下比值在 0.98x~1.14x 之间摆动
- **`stable_sort` 的非整型路径已接近 `std::stable_sort`**，落在 0.8x~1.2x 的不可下结论区间
- **只有基数排序路径的优势方向稳定**：`int` + 默认 `std::less` 且数据无结构时，各配置下均 10x 以上

### antiqsort 对抗性输入

按 McIlroy「A Killer Adversary for Quicksort」的方式构造：数据不预先生成，而是在每次比较时
现场给未定值元素赋值，使比较序列专门针对被测算法构成最坏情况。n=20000：

| 算法 | 耗时 | 比较次数 | 占 n·log₂n 倍数 |
|---|---|---|---|
| naive_qsort（无坏划分检测，对照） | 280.4 ms | 199 990 000 | 700x（= n²/2） |
| **ACES `sort`** | **1.51 ms** | **481 389** | **1.7x** |
| `std::sort` | 2.14 ms | 879 334 | 3.1x |
| **ACES `stable_sort`** | **0.34 ms** | **270 173** | **0.9x** |
| `std::stable_sort` | 0.48 ms | 276 533 | 1.0x |

朴素快排被精确压到 n²/2 次比较，说明对手有效；ACES 的坏划分计数（3 次后回退堆排序）把它
稳稳拉回 O(n log n)。测试里以 `30·n·log₂n` 为上限断言，防止将来改动引入平方级退化。

### 针对路由判据的对抗性数据

antiqsort 攻击的是「比较排序」这一大类，而 ACES 的复杂度主要来自路由判据的采样——采样只覆盖
很小一部分数据，因此可以用极少的改动把算法骗到错误的路径上。`benchmark/adversarial.cpp`
逐一构造了这些输入，每项都给「对抗数据」与「抹掉对抗特征的对照数据」两行，同进程测量，
「代价」= 对抗数据耗时 / 对照数据耗时。

sort，N=1e6（两次运行，比值可复现）：

| 场景 | 攻击的判据 | ACES(us) | pdqsort | std(us) | vs pdq | vs std | 代价 |
|---|---|---|---|---|---|---|---|
| pipe organ 误判 | 中点后 200 对下降 > 0.6 → 强制碎 run 归并（下降段 300 / 150 两档） | 86633~89333 / 84232~86706 | 60180~62124 | 61832~66585 | **0.68x~0.74x** | 0.69x~0.79x | **1.37x~1.49x** |
| 重复采样欺骗 → DNF | 40 个采样点同值即判「重复密集」 | 11448 / 11596 | 9443 / 10751 | 12674 / 12374 | **0.82x~0.93x** | 1.07x~1.11x | **1.90x~2.03x** |
| 趋势采样欺骗 | `detect_trend` 只看前 200 对 | 61789 / 63078 | 57464 / 60003 | 62600 / 64427 | 0.93x~0.95x | 1.01x~1.02x | 1.07x~1.08x |
| 递减前缀欺骗 | 前 200 递减 → 整段 reverse 后重入高有序路径 | 65916 / 67825 | 61903 / 66111 | 65094 / 67182 | 0.91x~1.00x | 0.99x | 1.02x~1.10x |
| 碎 run 恰达归并阈值 | run 数 = n/1000 触发自然归并 | 42775 / 41725 | 42573 / 43682 | 49765 / 49514 | 1.00x~1.05x | 1.16x~1.19x | 0.89x~0.90x（**判据正确**） |

stable_sort，N=4e6（同类型对照用 timsort）：

| 场景 | 攻击的判据 | ACES(us) | vs tim | vs std | 代价 |
|---|---|---|---|---|---|
| 8192 单调前缀 | 旧判据 `has_long_monotone_prefix` 上限固定 8192 | 25078 / 20202 | 15.5x / 19.3x | 12.8x / 15.7x | 1.01x / 0.95x |
| 4096 单调前缀 | 前缀减半，验证判据余量 | 22723 / 20747 | 17.3x / 18.6x | 13.9x / 15.3x | 1.05x / 0.77x |
| 1024 采样对修正 | 把 1024 个等距相邻对逐个修成升序 | 23423 / 22980 | 16.9x / 17.1x | 13.7x / 13.9x | 1.05x / 1.09x |
| 2048 采样对修正 | 采样点改得更多 | 22059 / 20644 | 17.9x / 18.8x | 14.6x / 15.4x | 0.99x / 0.90x |
| 16384 采样对修正 | 16 倍采样点，逼近全量 | 21846 / 20928 | 18.0x / 18.6x | 14.4x / 15.2x | 0.93x / 1.04x |

三条结论：

1. **`stable_sort` 的采样类判据已不再是弱点**：`run_structure_gate` 让采样只作候选、由真实
   run 计数作最终判定；`near_sorted_verified` 的逐前缀提前退出把复核扫描压到几百个元素。
   对抗数据的代价降到 0.77x~1.09x（噪声量级），同时保持 13x~19x 于 `std::stable_sort`。
2. **`sort` 的 pipe organ 检测与重复密度采样仍可被欺骗**，被误导后会输给 pdqsort
   （代价 1.37x~1.49x / 1.90x~2.03x），`sort` 侧尚未收紧。
3. **趋势采样与 run 数阈值经检验不是弱点**：误导只损失 4%~8%，run 数恰好达到阈值时归并
   反而比 pdqsort 快 0%~2%。

所有对抗数据均通过正确性校验（`std::is_sorted`），这里是「变慢」而非「排序错误」。

### 测量环境与波动

**这些数字只描述一台机器、一个编译器。** 本机为 Windows + GCC 16.1.0（MSYS2 UCRT64），`-O3`；
并行接口测于 20 硬件线程。换成别的编译器、优化级别或 CPU，小幅差异会改变幅度甚至翻转方向。

同一份对比代码用 4 种配置（`-O2`、`-O3`、各加 `-march=native`）各跑 2 次，N=1e5：

| 组合 | 比值范围 | 是否可作结论 |
|---|---|---|
| `sort`：`int` 全随机 | 0.98x ~ 1.10x | 否，方向会翻转 |
| `sort`：`long long` 全随机 | 1.01x ~ 1.14x | 否，幅度不稳 |
| `sort`：`Record` 全随机 | 0.97x ~ 1.12x | 否，方向会翻转 |
| `sort`：`int` + `greater<>` 全随机 | 0.99x ~ 1.12x | 否，方向会翻转 |
| `sort`：`int` + 按低 8 位比较 | 1.19x ~ 1.26x | 是，稳定领先约 20% |
| `stable_sort`：`int` 近有序 1% | 0.72x ~ 0.99x | 方向一致，幅度不可引用 |
| `stable_sort`：`int` + `greater<>` 全随机 | 0.78x ~ 0.96x | 方向一致，幅度不可引用 |
| `stable_sort`：`int` 重复 10 值 | 13.3x ~ 16.3x | 是，数量级领先 |

**并发负载的影响比编译器更大。** 同一份代码、同一配置，后台任务运行时 `sort` 全随机 706 ms，
独占机器时 527 ms，相差 34%。并行接口对负载更敏感（可用核心数直接影响分片）。

判读规则：**比值落在 0.8x~1.2x 之间时不下结论**；只有差异达到数量级、或者存在结构性原因
（基数排序免比较、形态识别跳过整段有序区）时，才可以认为结论跨环境成立。据此保留的稳定结论：

1. 整型 + 默认 `std::less` 且数据无结构时，`stable_sort` 走基数排序，快一个数量级以上
2. 近有序、pipe organ 等有结构数据上，`sort` 比 `std::sort` 快数倍到数十倍
3. antiqsort 对抗性输入下，ACES 保持 O(n log n)
4. 多线程接口在随机 / 重复数据上的加速属于数量级（基数排序 + 分片），不受比值噪声影响

---

## 工程结构与构建

```
ACES/
├── aces.h                  # 库本体，单头文件
├── CMakeLists.txt          # 可选：CMake 引入 / 构建示例与测试
├── .github/workflows/
│   └── ci.yml              # Linux GCC/Clang × C++17/20 + ASan/UBSan
├── examples/
│   └── basic.cpp           # 用法示例
├── tests/
│   └── test_aces.cpp       # 断言式测试：每条路线都有「形态 × 类型 × 规模」矩阵 + 鲁棒性
├── benchmark/
│   ├── benchmark.cpp       # 对比基准（6 个排序接口 + 值类型/比较器 + antiqsort）
│   ├── reference_sorts.h   # 参考实现：pdqsort / timsort / naive_qsort / 分块并行归并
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

默认给测试/基准/示例开严格告警（`-Wall -Wextra -Wpedantic -Wshadow`，MSVC 为 `/W4`），
可用 `-DACES_WARNINGS=OFF` 关闭；告警选项只作用于本仓库的开发目标，不会传播给使用者。
GCC/Clang 下可额外开 `-DACES_ENABLE_SANITIZERS=ON` 构建 ASan+UBSan 版本：

```bash
cmake -B build -DCMAKE_BUILD_TYPE=Debug -DACES_ENABLE_SANITIZERS=ON -DACES_BUILD_BENCHMARK=OFF
cmake --build build -j && ctest --test-dir build --output-on-failure
```

仓库自带 `.github/workflows/ci.yml`：Linux 上 GCC/Clang × C++17/C++20 四组构建与测试，
外加一组 Clang ASan+UBSan。

### 直接编译（不依赖 CMake）

```bash
g++ examples/basic.cpp   -I. -o basic   -std=c++17 -O2
g++ tests/test_aces.cpp  -I. -o tests   -std=c++17 -O2 -pthread && ./tests
g++ benchmark/benchmark.cpp -I. -o bench -std=c++17 -O3 -pthread \
    -fopenmp -DACES_HAVE_GNU_PARALLEL && ./bench
g++ benchmark/adversarial.cpp -I. -o adv -std=c++17 -O2 && ./adv
```

`-fopenmp -DACES_HAVE_GNU_PARALLEL` 让基准用 GNU parallel mode 作并行对照；
不加时退回 `reference_sorts.h` 的分块并行归并。

`benchmark/benchmark.cpp` 的主表分组都跑满 11 种数据形态（随机 / 有序 / 近有序 / 高度有序 /
逆序 / 两种重复值 / 锯齿 / pipe organ / 两种扰动 pipe organ），参数扫描分组取 5 种代表性形态，
所有分组都带计时之外的正确性校验：

| 分组 | 对比对象 | 说明 |
|------|----------|------|
| `[sort]` | `std::sort` / pdqsort / timsort | 四种不稳定全排序算法横向对比 |
| `[stable_sort]` | `std::stable_sort` / timsort | 稳定全排序，timsort 作为同类型对照 |
| `[stable_sort_inplace]` | `std::stable_sort` | 默认 64 KB 小缓冲的原地稳定排序 |
| `[stable_sort_inplace 缓冲预算]` | `std::stable_sort` | 0 字节（纯旋转）/ 4 KB / 64 KB / 整个数组 |
| `[parallel_sort]` | GNU parallel sort（无则分块并行归并） | 多线程不稳定排序，并行对并行 |
| `[parallel_stable_sort]` | GNU parallel stable_sort（同上） | 多线程稳定排序，并行对并行 |
| `[parallel 类型与比较器]` | 串行参照 | 并行接口的 7 种类型/比较器 × 11 形态矩阵 |
| `[线程伸缩]` | 1 线程基准 | 1/2/4/8 线程耗时与 8/1 加速比 |
| `[partial_sort]` | `std::partial_sort` | 取前 k 小（k = n/1000） |
| `[partial_sort k 扫描]` | `std::partial_sort` | k = 1 / 0.1% / 1% / 50% |
| `[nth_element]` | `std::nth_element` | 定位中位数 |
| `[nth_element 位置扫描]` | `std::nth_element` | 位置 = 0 / n/4 / n/2 / 3n/4 / n-1 |
| `[路线]` | 等价自定义比较器 | `stable_sort` 的基数 vs 比较路径；`sort` 作阴性对照 |
| `[类型与比较器]` | `std::sort` / `std::stable_sort` | 7 种类型/比较器 × 11 形态 |
| `[完整矩阵]` | `std::*` 同名接口 | 4 种值类型 × 3 种比较器 × 11 形态 × 5 个核心接口，逐格给出耗时、比较次数、峰值内存及三组倍率（`stable_sort` 的缓存会先释放再计入内存） |
| `[antiqsort]` | naive_qsort / `std::sort` | 对抗性比较序列（McIlroy 对手） |

计时特性：

- 单位**微秒**，`steady_clock` 单调时钟
- 数据拷贝在计时区间之外，只测算法本身
- 每组取多次运行的最快值，抗调度抖动
- 正确性校验在计时之外单独执行，不污染结果，出错会打印 `!! 结果错误`

参数 `-DSPECIAL` 只跑 N=1e7 单一规模。

---

## 正确性与使用限制

**值类型要求**（编译期强制）：

```cpp
static_assert(std::is_base_of_v<std::random_access_iterator_tag, IteratorCategory>);
static_assert(std::is_nothrow_move_constructible_v<T>);
static_assert(std::is_nothrow_move_assignable_v<T>);
// sort / nth_element / parallel_sort 另有：
static_assert(std::is_copy_constructible_v<T> && std::is_copy_assignable_v<T>);
static_assert(std::is_default_constructible_v<T>);
// stable_sort / stable_sort_inplace / parallel_stable_sort 另有：
static_assert(std::is_default_constructible_v<T>);
```

移动操作必须 `noexcept`（与 STL 排序的既有契约一致）。`three_way_partition` 的 pivot 采样要
拷贝元素并把 9 个样本存进一个 `T samples[9]` 数组，因此 `sort` / `nth_element` / `parallel_sort`
还要求可拷贝构造、可拷贝赋值与可默认构造；稳定排序的临时缓冲要求可默认构造。

**入口回落**：内部实现以「连续内存 + `int` 计数」为前提。以下情况入口自动转交
`std::sort` / `std::stable_sort`，行为与 STL 一致：

- 相邻元素地址不连续（如 `std::deque`）
- 区间长度超过 `INT_MAX`
- 比较器内重入 aces 调用（内层若复用 `thread_local` 缓冲会让外层持有的指针失效）

因此 `stable_sort_inplace` 的「零分配」承诺只适用于满足上述前提的常规调用。不要在比较器里
调用 `aces::release_buffer<T>()`：那会主动释放外层正在使用的缓冲。

**并行接口的额外契约**：

- 工作线程不嵌套并行；比较器内重入 aces 调用时内层回落 std 实现
- 线程创建失败不影响正确性，只会退化为部分串行
- 工作线程中比较器抛出的异常会被捕获，在调用线程重新抛出
- 并行接口持有一块 n 元素缓冲；内存受限时请用 `stable_sort_inplace`

**异常安全**：临时缓冲分配失败（`std::bad_alloc` / `std::length_error`）不会传播给调用方，
库会静默降级——`sort` 退到原地 pdqsort；`stable_sort` 退到 `stable_sort_inplace`；
并行接口退到对应的串行实现。用户比较器抛出的异常则原样传播，此时元素集合不变
（只是顺序未知），不提供元素级强异常保证。

**内存**：`sort` / `stable_sort` 需要 O(n) 的线程局部临时缓冲，只增不缩。排过超大数组后
如需回收内存：

```cpp
aces::release_buffer<int>();
```

`stable_sort_inplace` 只申请一块 ≤ 64 KB 的缓冲（`STABLE_INPLACE_BUFFER_BYTES`），
传 `buffer_bytes = 0` 则完全不分配。并行接口的缓冲在调用结束时释放（工作线程的
`thread_local` 缓冲随线程销毁一起回收）。

**线程安全**：串行接口的缓冲是 `thread_local`，不同线程各自持有；并行接口只读写互不相交的
分片，不使用共享可变状态。

**迭代器**：要求随机访问迭代器（`std::vector` / `std::array` / 原生指针等）。

**不适用场景**：`nth_element` 在重复值极多的数据上依赖 DNF 划分；`partial_sort` 为堆实现，
不针对近有序数据优化；并行接口在 n < 256K 时等价于串行，小数组不要用它。

---

## 常见问题

**Q：能直接替换 `std::sort` 吗？**

可以，接口形态一致且不要求额外链接。`sort` 是不稳定的，若业务依赖相等元素顺序，请改用
`stable_sort`。

**Q：`parallel_sort` 一定更快吗？**

不一定。它只在「规模足够大 + 数据适合」时才占优：随机 / 重复密集的整型数据走并行基数排序，
相对串行有数量级提升；近有序与扰动 pipe organ 有 2~5 倍；而 pipe organ 这类只需一两趟搬运的
结构、以及 n < 256K 的小数组，并行会多出探测或线程开销，实现会自动交回串行（约 0.7~1.0x）。
对延迟敏感且数据量不大的场景，直接用串行接口。

**Q：为什么排过 1 亿个元素后内存没降下来？**

缓冲按线程缓存且只增不缩，避免下次分配开销。调用 `aces::release_buffer<T>()` 显式回收。

**Q：`stable_sort_inplace` 与 `stable_sort` 怎么选？**

默认用 `stable_sort`，它内部还有基数排序路径与 run 归并，快一个量级到数倍。内存受限时用
`stable_sort_inplace`：结果完全一致（同样稳定、逐元素相同），默认只用一块 64 KB 小缓冲，
随机数据约为 `std::stable_sort` 的 0.88x；若连这块缓冲都不能分配，传 `0` 得到纯旋转版本。

**Q：并行接口的线程数怎么定？**

默认传 `0` 让它自动收敛即可：上限是 `hardware_concurrency()`，同时受 64 线程与
「每线程至少 128K 元素」约束。只有在明确知道机器负载（例如同机还跑着其他服务）时，
才需要显式传一个更小的线程数。

**Q：我的自定义类型要满足什么条件？**

移动构造与移动赋值必须 `noexcept`。用 `sort` / `nth_element` / `parallel_sort` 时还要求可拷贝
构造、可拷贝赋值与可默认构造；稳定排序要求可默认构造。若类型只可移动、不可拷贝，请改用
`std::sort`，或只调用 `stable_sort_inplace(..., 0)`。

**Q：数据完全随机，用它有意义吗？**

串行 `sort` 在全随机数据上收益有限（约 1.04x），ACES 的价值集中在近有序、含长有序段、
大量重复、pipe organ 等结构化形态；`stable_sort` 例外（整型键走基数排序，快约 9 倍）。
需要多线程时，`parallel_sort` 在随机整型数据上可快一个数量级。

---

## 许可

[MIT](LICENSE) © 2026 陆瑜瀚
