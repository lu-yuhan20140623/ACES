# 变更记录

本项目遵循语义化版本：主版本号用于不兼容的接口变更，次版本号用于新增功能与性能改进，修订号用于缺陷修复以及测试、基准、文档等不改变库行为的改动。

## 1.24.6

### 修正

- **代理迭代器编译失败**：`std::vector<bool>` 等 `*it` 为右值代理的迭代器会在
  `is_contiguous` 取地址时直接编译失败。入口新增 `has_contiguous_reference` 编译期判定，
  内部模板不再实例化，统一回落 `std` 实现；八个入口已补齐测试。
- **C++20 ranges 丢失基数快路径**：`stable_sort(range)` 包装比较器后，`use_stable_radix`
  的类型判据失效。恒等投影 + 默认 `less` 现在直通迭代器重载，随机整型数据仍走 LSD 基数排序。
- **MSVC 语言版本判定**：改用 `_MSVC_LANG` 回退的 `ACES_CPLUSPLUS` 宏，默认 MSVC 配置
  不再因 `__cplusplus == 199711L` 被 `#error` 拒绝。
- **C API 边界**：非法参数安全返回且数组不变；C++ 异常不再跨 `extern "C"` 传播；
  新增 `ACES_DLL_STATIC` 与 `aces_c_api_tests` 回归测试。
- **稳定排序路由过宽**：run 闸门从 `n/32` 放宽到 `n/16`，且通过全量复核的近有序数据
  不再二次过闸门。N=1e7 的近有序 1% 从慢于 `std::stable_sort`（0.85x）变为 1.07x；
  扰动 pipe organ 1% 从 0.97x 变为 1.11x；随机数据仍保留基数路径优势。

### 基准

- 正确性校验加入元素置换比对，不再只查有序性；统计口径由「丢弃异常样本后取最小」
  改为中位数；拷贝池上限从 64 MB 降到 16 MB（类型矩阵 8 MB）；MSVC 的防优化屏障
  改为地址外泄 + 读写屏障。对抗基准同步改用中位数与置换校验。

---

## 1.24.5

### 修正

- **并行入口的 pipe organ 路线选错**：1.24.0 起 `parallel_sort` / `parallel_stable_sort`
  对长 run 数据走「自然 run 列表并行归并」，实测反而比串行慢：`parallel_sort` 在
  N=1e7 的 pipe organ 上是串行的 0.59 倍，N=5e5 时只有 0.27 倍。串行实现本身有
  「整段反向 + 原地归并」的 O(n) 专用路径，并行拆分的那块 n 元素缓冲与线程调度收不回来。
  - `parallel_sort`：长 run 数据直接交回串行 `sort_impl`
  - `parallel_stable_sort`：N < 4,000,000 时同样交回串行；更大规模保留并行 run 归并
    （N=1e7 实测比串行快约 1.1~1.2 倍）
- **前置判定改为采样**：完整 run 计数在 1e7 上要扫一遍数组（约 4 ms），对 O(n) 的 pipe organ
  路径占比过高；改为每 256 个元素采样一次方向变化（n/256 次访存），仍能可靠区分
  「2 个长 run」与「扰动 pipe organ 的碎 run」（后者仍走分块并行，实测比串行快 2.2~3.5 倍）。

### 基准

- **小规模计时更稳**：`measure_us` 的拷贝池改为「一次分配、每次采样只做同尺寸赋值复位」，
  计时区间内不再有分配器与缺页噪声；采样数下限提高到 3。此前完整基准在 N=10000 出现的
  `sort` 0.27x / `stable_sort` 400x 等异常读数，已确认是冷页与负载抖动，复测后
  `sort` 与 `std::sort` 基本持平（0.99x）、`stable_sort` 快 15 倍。
- `[完整矩阵]` 的自定义字符串比较器改为「按末位字符」（原「按长度」在 6 位定长字符串上
  全部等价，退化成直接早退）。

## 1.24.4

### 完整矩阵：时间 / 比较次数 / 峰值内存

新增基准分组 `[完整矩阵]`：4 种值类型（`int` / `long long` / `double` / `std::string`）×
3 种比较器（`std::less<>` / `std::greater<>` / 自定义「数值按末位、字符串按末位字符」），
每个组合都跑与主表相同的 11 种形态 × 5 个核心接口（`sort` / `stable_sort` /
`stable_sort_inplace` / `partial_sort` / `nth_element`），逐格给出：

- 耗时（ACES / std）与时间倍率
- 比较次数（强制比较路径下统计，ACES / std）与比较倍率
- 峰值内存（执行期间算法自身申请的存活字节峰值，ACES / std）与内存倍率

峰值内存通过在基准进程内重载全局 `new/delete`、记录存活字节峰值得到；ACES 的线程局部
缓冲会先释放再执行，避免「复用缓存」被记成 0 字节。比较次数通过包一层计数比较器统计。
矩阵固定 N=50000，主表仍覆盖到 1e7。

## 1.24.3

- 统一仓库内引用 `aces.h` 的路径：`tests/test_aces.cpp` 与 `examples/basic.cpp` 改为
  `#include "../aces.h"`，与 `benchmark/`、`dll/` 一致。所有引用方都在子目录、`aces.h` 在
  仓库根目录，这样不依赖 `-I.` 也能编译。

## 1.24.2

### 基准覆盖每条路线

此前各分组只有不稳定全排序是「11 种形态 × 类型矩阵」的完整覆盖，其它接口只跑少量形态。
这一版把基准推到与不稳定全排序同等的详细度：

- **类型矩阵扩到 11 种形态**：`[类型与比较器]` 由 5 种形态改为全部 11 种（7 种类型/比较器）
- **新增 `[parallel 类型与比较器]`**：11 种形态 × 7 种类型/比较器，同时给出
  `parallel_sort` / `parallel_stable_sort` 与串行参照
- **新增 `[stable_sort_inplace 缓冲预算]`**：0 字节（纯旋转）/ 4 KB / 64 KB（默认）/ 整个数组，
  覆盖小缓冲归并与旋转两条实现路线
- **新增 `[partial_sort k 扫描]` 与 `[nth_element 位置扫描]`**：k = 1/0.1%/1%/50%、
  位置 = 0/n/4/n/2/3n/4/n-1，覆盖筛选与快速选择的不同区间
- **新增 `[路线]`**：默认 `std::less`（`stable_sort` 可走基数）与等价 lambda（强制比较路径）
  同场对比；`sort` 没有基数路线，两列作为阴性对照
- **新增 `[线程伸缩]`**：1/2/4/8 线程下的并行耗时与 8/1 加速比，覆盖串行回落到满线程

所有新分组都保留计时之外的正确性校验。

## 1.24.1

### 测试覆盖每条路线

此前各路线只有零散用例（不稳定全排序最完整，其余接口只是一两笔）。这一版把每条路线都按
「形态 × 类型 × 规模」矩阵补齐：

- **稳定排序矩阵**：5 种形态 × 7 种值类型/比较器 × 2 个规模（5000 走基数、120000 走 run
  归并），分别核对 `stable_sort` 与 `stable_sort_inplace` 的有序性、排列不变量与稳定语义
- **稳定排序路线**：基数快路径（已升序早退 / 严格逆序整体翻转）、`STABLE_RADIX_SMALL_N`
  阈值两侧（65535/65536/65537）、大规模七种形态、窄值域（跳过高位趟）、大规模分配失败
  降级、大规模稳定语义（30 万元素）
- **并行接口矩阵**：同样 5 种形态 × 7 种类型，`parallel_sort` 与 `parallel_stable_sort`
  两条路线都覆盖；另加自然 run 路线专项（线程数 3/7、归并缓冲分配失败、比较器异常传播）、
  基数路线分配失败、高度有序 / 锯齿 / 扰动 pipe organ、空区间与极短区间
- **选择类接口**：规模 × 形态 × k 的矩阵（k = 0/1/n/2/n-1/n），降序比较器、`std::string`、
  `std::deque`（只要求随机访问）都覆盖
- **边界与小规模**：n = 0/1/2/3/8/16/23/24/25/40 逐接口核对；新增 `release_buffer` 后
  再次排序仍正确的用例

### 修正

- 自然 run 并行归并分支原先用 `catch (...)` 包住 `detect_stable_runs`，会把用户比较器抛出的
  异常一并吞掉再重试串行。现在只捕获 `std::bad_alloc` / `std::length_error`（分配失败降级），
  比较器异常按契约直接传播。

## 1.24.0

### 非基数路线：自然 run 列表并行归并

1.23.x 里 pipe organ 类「run 数极少」的数据会交回串行实现：串行自然归并确实只需一趟，
但固定分块会把两个超长 run 切开，再花 ⌈log₂p⌉ 轮拼回去，得不偿失。这一版按自然 run
重做这条路线：

1. `detect_stable_runs` 扫出自然 run，碎 run 就地二分插入补齐——**边界永远落在 run 末尾**，
   长 run 一个元素都不动；
2. 之后每轮只做相邻 run 的两两归并，**轮数由真实 run 数决定**而不是线程数
   （pipe organ 只有 2 个 run ⇒ 1 轮）；
3. 整轮只剩一对 run 时，按较长一侧中点二分、在另一侧二分定位（切左段用 `lower_bound`、
   切右段用 `upper_bound`，保证相等先取左），得到输入输出互不重叠的叶子任务，交给线程池。

因此即使只有 2 个 run，这一趟归并也能摊到所有线程。候选仍由 O(1) 的 pipe organ 采样 +
真实 run 计数确认；被扰动的 pipe organ run 数远超阈值，继续走分块 + 归并树。

实测（N=1e7、`int`、20 线程，对照 GNU parallel mode）：

- pipe organ：不稳定 18.6 ms → **11.2 ms**（对 GNU 0.92x → **1.18x**），
  稳定 23.0 ms → **10.8 ms**（0.97x → **1.46x**）
- 其余路径不变；随机 2.66x / 2.78x、已排序 6.61x / 7.65x、重复值 1.7~2.5x
- 近有序与扰动 pipe organ 的稳定组仍落后（0.55~0.81x），原因不变：参考实现是并行多路归并

测试新增 pipe organ 形状与「两 run 键区间重叠」的稳定性用例；README 并行性能表已按新
结果更新。

## 1.23.1

### 并行基准改为「并行对并行」

1.23.0 的并行基准只跟 ACES 自己的串行接口比，读者无法判断并行实现的相对水平。这一版把对照改成**并行实现**：

- `benchmark/benchmark.cpp`：`[parallel_sort]` / `[parallel_stable_sort]` 两组的对照改为
  `__gnu_parallel::sort` / `__gnu_parallel::stable_sort`（GCC 的 GNU parallel mode，
  OpenMP 多线程），并保留 ACES 串行列作参考；倍率列 `vs 参考` = 参考并行耗时 / ACES 并行耗时。
- 编译期开关 `ACES_HAVE_GNU_PARALLEL`：CMake 在 GCC + OpenMP 可用时自动定义并链接
  `OpenMP::OpenMP_CXX`；其它编译器退回 `benchmark/reference_sorts.h` 新增的
  `parallel_ref`（各线程用串行参考实现排好分块，再逐层串行两两归并）。
- 顺带修正 `timsort_ref::binary_insertion` 用 `lower_bound` 导致参考实现本身不稳定的问题，
  改为 `upper_bound`（与库内 1.17.0 的修复同源）。
- README 的并行性能表改为「ACES 并行 vs 参考并行」。

实测（N=1e7、`int`、20 线程、GNU parallel mode）：随机数据 ACES 快 2.2 倍（不稳定）/
2.6 倍（稳定），完全有序快 4.1 / 6.9 倍，完全逆序快 4.0 / 4.3 倍，重复值 1.6~2.3 倍；
近有序与高有序上参考实现更快（ACES 约为其 0.56~0.77 倍），pipe organ 基本持平（0.92~0.97x）。
README 已如实记录这些落后项及其原因（参考实现的多路归并对长 run 更省）。

## 1.23.0

### 并行接口：parallel_sort / parallel_stable_sort

新增两个多线程接口，与串行接口同语义、同契约：

```cpp
aces::parallel_sort(v.begin(), v.end());                            // 自动线程数
aces::parallel_sort(v.begin(), v.end(), std::less<>{}, 8);          // 指定线程数
aces::parallel_stable_sort(v.begin(), v.end());                     // 稳定
aces::parallel_stable_sort(v.begin(), v.end(), comp, threads);
```

`threads = 0`（默认）表示自动：取 `std::thread::hardware_concurrency()`，再按
`PARALLEL_MAX_THREADS(64)` 与「每个线程至少 `PARALLEL_MIN_CHUNK(128K)` 个元素」收敛。

**结构。** 三条路径，按数据形态路由：

1. **并行 LSD 基数排序**：整型键 + 默认 `less` 且数据无结构（随机 / 重复密集 / 锯齿）时启用。
   每趟分三步并行：各线程统计本分片直方图、汇总出每个线程的桶起点、各线程散射本分片。
   线程内从左到右散射、线程间按分片顺序排位，稳定性与串行基数排序一致。
2. **分块串行排序 + 并行归并树**：其余情形（非整型 / 自定义比较器 / 近有序）把区间切成 p 段，
   每段用串行最优路径（pdqsort / 自然 run 归并）排好，再做 ⌈log₂p⌉ 轮两两归并。
   每轮内各对归并的读写区间互不相交，无需加锁；源/目标在数组与缓冲间 ping-pong，每轮 2n 访存。
3. **交回串行**：规模 < `PARALLEL_MIN_SIZE(256K)`、线程数收敛到 1、已升序、严格递减、
   或 pipe organ 这类「极少数超长 run」结构（O(1) 采样候选 + 真实 run 计数确认）时，
   直接调用串行实现——这些数据上串行已接近线性，并行的分块与归并轮次只会更慢。

**与串行接口的关系。** 两者结果逐元素一致（`parallel_stable_sort` 同样稳定）。
`parallel_sort` 在整型无结构数据上会走基数排序，因而比串行的 pdqsort 快一个数量级；
`parallel_stable_sort` 在同一数据上与串行基数排序同源，加速来自分片并行，受内存带宽限制。

**契约与降级。** 入口检查与串行版一致（连续内存、`int` 计数、非重入），不满足时回落
`std::sort` / `std::stable_sort`。O(n) 缓冲分配失败静默回落到串行实现；工作线程中比较器
抛出的异常被捕获、在调用线程重新抛出，元素集合不变。线程创建失败时，未启动的分片由
主线程顺序补完，只损失并行度、不影响结果。

**内存与线程。** 额外内存为一块 n 元素缓冲（归并树还另有各工作线程 ≤ n/p 的
`thread_local` 缓冲）。工作线程是临时创建的，调用结束即回收，不常驻。

**构建。** CMake 目标 `ACES::aces` 通过 `Threads::Threads` 传播线程依赖；不用 CMake 时
Linux 需加 `-pthread`（Windows 无需额外选项）。

**实测。** N=1e7、`int`、20 硬件线程、`-O3`，并行相对 ACES 串行的加速比：
随机 `parallel_sort` 约 20~30x（基数排序对 pdqsort）、重复值 7~11x、锯齿约 5x，
`parallel_stable_sort` 随机约 3x、近有序约 2.5~3.5x；pipe organ 因交回串行约 0.7~0.8x。

**测试与基准。** `tests/test_aces.cpp` 新增「并行接口」分组：线程数 1/2/0、五种数据形态、
稳定语义、字符串与降序比较器、小数组串行回落、deque 回落、分配失败降级、
工作线程异常传播。`benchmark/benchmark.cpp` 新增 `[parallel_sort]` /
`[parallel_stable_sort]` 两组（1.23.1 起对照改为并行参考实现），与本机参考实现对比并输出倍率。测试的分配计数器改为
`std::atomic`，以适配工作线程并发分配。

## 1.22.0

### 动态库形态：C API 导出

库本身仍是 header-only，1.22.0 新增的是**可选的动态库构建**（`ACES_BUILD_DLL=ON`），用于把 ACES 部署给无法直接使用 C++ 头文件的调用方（C / C# / Python(ctypes) / Rust）。

**接口。** 新增 [`dll/aces_dll.h`](dll/aces_dll.h) 与 [`dll/aces_dll.cpp`](dll/aces_dll.cpp)，用显式实例化导出 4 种类型（`int32_t` / `int64_t` / `float` / `double`）的 C 函数，命名规则 `aces_<操作>_<类型>`：

- `aces_sort_*` / `aces_stable_sort_*` / `aces_stable_sort_inplace_*`
- `aces_partial_sort_*` / `aces_nth_element_*`
- `aces_release_buffer_*` / `aces_version()`

比较器为可空的 C 函数指针（返回非 0 表示 `a < b`），传 `NULL` 等价于升序；区间统一为连续内存的 `[data, data + n)`。

**构建与导出。** CMake 新增 `ACES_BUILD_DLL` 选项与 `ACES::shared` 目标；Windows 下 `PREFIX`/`IMPORT_PREFIX` 置空，产物为 `aces.dll` + `libaces.dll.a`，并设置 `CXX_VISIBILITY_PRESET hidden`，导出表只保留 C API。安装规则同时安装 `aces_dll.h`。

**已知限制。** 只接受连续内存；比较器无法内联，比头文件版慢；类型集合固定在上述 4 种。

验证：GCC 编译零告警；用纯 C 冒烟程序链接导入库，覆盖 4 种类型的排序、稳定排序、原地稳定排序（`buffer_bytes = 0`）、`partial_sort`、`nth_element`、空区间与越界索引，全部通过。

## 1.21.1

### 基准计时在虚拟化环境下的可信度修复

这一版不改库代码，只修基准程序的测量方法。此前在虚拟机里跑出的结果出现大量 `0.0` 耗时与 `nan`/`inf` 比值，而算法与数据都没有问题——是计时器读数被判为 0 后又被「取最小值」直接选中。

**症状与根因。** `measure_us` 对 `runs` 次样本取最小值。虚拟化环境下 `steady_clock` 的底层计数器可能不同步，偶发读到 0（时钟没前进）或负增量，最小值于是变成假 0；比值为 `t_std / t_aces`，分母 0 时打印 `inf`/`nan`。另外计时单元上限只有 64 份拷贝，短操作在粒度粗的时钟上本来就测不出来。

**修改。**

- `robust_min`：先丢弃非正样本，再丢弃低于中位数 1/4 的离群值，最后在剩余样本里取最小值
- 计时单元由 `copies` 份互不相同的拷贝组成，份数按 `MIN_MEASURE_US` 自动放大，上限由内存预算决定（`MAX_COPIES` 从 64 提到 16384）
- 每次采样都重新构造一批**未排序**拷贝；复用同一批会退化成「对已排好的数据再排一遍」，测出远小于真实值的假数字
- 打印层：测不出来的值输出 `-`，比值只在两方都有效时给出，不再出现 `0.0` / `inf` / `nan`
- `measure_typed_us` 收敛为 `measure_us` 的小内存预算封装，删掉一份重复的计时实现

**同时清除 Clang 独有告警。** `benchmark.cpp` 的校验 lambda 用 `if constexpr` 分流后，`Record` 实例化中 `comp` 未被使用，Clang 报 `-Wunused-lambda-capture`；补 `(void)comp` 让两种实例化都算作使用，GCC/Clang 均为零告警。

验证：Clang 22.1.7 与 GCC 全量跑完基准，输出中 `nan|inf|0.0` 零命中；N=1e7 各项与 1.20.0 记录的数值一致（完全随机 527.8 ms vs `std::sort` 543.3 ms，完全有序 2.05 ms vs 66.8 ms）。

## 1.21.0

### 工业级加固：入口契约、可重入、异常与 CI

这一版不改排序算法，只把「能不能放心交给别人用」的边界补齐。

**入口回落（不再依赖隐含前提）。** 内部实现一直假定「区间连续、长度装得下 `int`」。超限或不连续时以前是未定义行为；现在入口先做检查，以下三种情况直接转交 `std::sort` / `std::stable_sort`：

- 区间长度超过 `INT_MAX`（内部一律用 `int` 计数）
- 相邻元素地址不连续（`std::deque` 这类分段容器）——基数排序与 ping-pong 归并会对 `&*first` 做指针算术
- 比较器内重入 aces 调用：缓冲是 `thread_local` 的，内层复用/扩容会让外层持有的指针失效。入口用线程内的 depth 计数识别，嵌套调用一律走 std 实现；guard 是 RAII 的，比较器抛异常时 depth 也能正确复原

**类型契约写进 `static_assert`。** 除原有的 nothrow-move，新增：随机访问迭代器；`sort` / `nth_element` 的拷贝构造、拷贝赋值与默认构造（pivot 采样）；`stable_sort` 的默认构造（临时缓冲）。报错信息直接说明缺哪一项，不再是 `vector::resize` 里几百行的模板错误。

**异常语义明确。** 缓冲分配失败不传播给调用方（`sort` 退到原地 pdqsort，`stable_sort` 退到小缓冲、再退到零分配）；用户比较器抛异常则原样传播，元素集合不变，不提供元素级强异常保证。测试新增 `operator new` 失败注入（`g_fail_allocs`，可设为一直失败）与抛出比较器用例。

**测试从 942 项增至 957 项**，新增 `test_robustness`：分配失败（三个入口各一组）、抛出比较器（异常传播 + `is_permutation` 校验）、比较器内重入（外层结果不被内层缓冲复用破坏）、`std::deque` 非连续区间回落。

**CI 与构建。** 新增 `.github/workflows/ci.yml`：Linux 上 GCC/Clang × C++17/C++20 四组，外加 Clang ASan+UBSan 一组（`ASAN_OPTIONS=detect_leaks=0`，因为 thread_local 缓冲是有意保留的）。`CMakeLists.txt` 新增 `ACES_WARNINGS`（默认开，只作用于本仓库开发目标，不通过 INTERFACE 传播给使用者）与 `ACES_ENABLE_SANITIZERS`（默认关）；`project()` 的版本此前停留在 1.17.0，一并修正为 1.21.0。测试文件里全局替换 new/delete 触发的 42 条 `-Wmismatched-new-delete` 误报已局部关闭，`-Wall -Wextra -Wpedantic -Wshadow` 下零告警。

### 新增 C++20 ranges 重载（支持投影）与 `std::pmr`

`__cplusplus >= 202002L` 时新增 `sort(range [, comp] [, proj])`、`stable_sort(range [, comp] [, proj])` 与 `stable_sort_inplace(range [, comp] [, proj] [, buffer_bytes])`。投影参数通过 `std::invoke` 调用，因此成员指针（`&Record::key`）、成员函数与普通可调用体都能直接用；实现上只是把「比较器 + 投影」包成一个二元比较器后转发给原有迭代器版本，不引入新算法路径。约束用 `std::ranges::random_access_range`，与迭代器重载不会产生重载歧义。`partial_sort` / `nth_element` 需要额外传 `mid` / `nth`，不提供 ranges 版本。

`stable_sort_inplace` 增加 `std::pmr::memory_resource*` 重载（`comp`、`buffer_bytes`、`mr`）：小缓冲改由 `std::pmr::vector<T>` 从给定资源分配，构造、析构与异常清理都交给标准库；`buffer_bytes = 0` 时不向资源申请任何内存，`mr = nullptr`、区间不连续或重入时回落 `std::stable_sort`。资源分配失败仍不会传播给调用方，直接退到零分配版本。

测试新增 `test_ranges_and_pmr`：pmr 用计数 resource 断言「缓冲确实来自给定资源」且 `buffer_bytes = 0` 时申请量为 0；ranges 部分在 C++20 下验证 `sort(range)` 与 `stable_sort(range, comp, proj)` 的结果和稳定性。C++17 下 962 项、C++20 下 966 项检查全部通过，两种标准下均零告警。

## 1.20.0

### 稳定排序：非基数路径按需启用 galloping

`stable_sort` 的归并路径此前**无条件**开 galloping：每个元素都要维护一次「本侧连续取走计数」并分支判断，只有计数到 7 才改用一次二分整段搬运。这对结构化数据收益很大（一次二分能搬走一整段长 run），但随机数据每一层都是等长归并，连续取自同一侧的情况罕见，这份计数就是纯开销。

本版让「这一趟是否值得 gallop」由两个廉价信号决定：

- `sampled_descent_ratio`：1024 点采样估算逆序相邻对占比，**< 0.30** 说明数据成簇有序（近有序、锯齿、带结构的重复值）
- 检测出的 run 数 **≤ n/24**：pipe organ 及扰动这类长 run 数据

两者都不满足（随机、均匀重复值）时走无计数、无分支的逐元素归并，其余仍走 galloping 版。两条路径在 `merge_run` 里是热循环外的分支，不影响内层代码生成。

采样点必须放在 `detect_stable_runs` **之前**：run 检测会把短 run 就地排序，之后采样几乎全落在已排好的块内，逆序比恒接近 0，闸门会退化成「永远开」。探针验证（N=4e6）：随机 0.499、完全有序 0.000、锯齿 0.250、100 值重复 0.492，阈值 0.30 能正确区分。

本机 A/B（N=3e6，`int` + 自定义比较器强制走非基数路径，`-O3`，毫秒）：

| 场景 | 总是 galloping | 按需启用 | vs std |
|---|---|---|---|
| 完全随机 | 216 | **187** | 0.83x → **0.96x** |
| 大量重复(100值) | 110 | **95** | 0.80x → **0.91x** |
| 锯齿(period=4) | 22.0 | **20.8** | 0.97x |
| 高度有序(0.1%交换) | 8.2 | 8.7 | 1.94x |
| pipe organ | 3.1 | 3.0 | — |
| 扰动 pipe organ(0.1%) | 11.6 | **10.5** | — |
| 扰动 pipe organ(1%) | 20.9 | 21.4 | — |

随机与大量重复各提升约 13%，结构化场景基本不变；0.1% 与 1% 两档的差异落在噪声内。曾试过「只在左右长度不平衡时才 gallop」与「完全取消 gallop」两个变体，前者让锯齿 22.0 → 26.7 ms、0.1% 8.2 → 12.4 ms，后者让锯齿 28.2 ms、0.1% 15.0 ms 退化——这说明 galloping 对成簇重复与结构化数据确实必要，闸门比一刀切更合适。

### 新增 `stable_sort_inplace`：小缓冲原地稳定排序

公开接口新增 `aces::stable_sort_inplace(first, last [, comp [, buffer_bytes]])`，语义与 `stable_sort` 完全一致（稳定、逐元素结果相同），但只使用一块**上限 64 KB** 的缓冲（`STABLE_INPLACE_BUFFER_BYTES`）：

- 采用的合并策略：任一侧能整段装进缓冲就搬进缓冲、一次线性归并；两侧都超过缓冲时，从较长一侧切半，在另一侧用 `lower_bound`（右半）/ `upper_bound`（左半）定位切分点，旋转后递归到两个更小的同类问题
- 旋转只发生在「两侧都超过缓冲」的上层，比较与移动从 O(n log²n) 回到 O(n log n) 量级；缓冲上限取 `min(n/2, buffer_bytes / sizeof(T))`，更大也用不到
- 相等元素在缓冲归并里先取左段（正向）或先取右段（反向），旋转切分时留在原侧，因此仍然稳定
- 显式传 `buffer_bytes = 0` 则完全不分配，退化为纯旋转版（O(n log²n)，额外空间只有调用栈）
- `stable_sort` 的 O(n) 缓冲分配失败时改为降级到这里（先试 64 KB，仍失败再零分配；此前回落 `std::stable_sort`，而后者在内存耗尽时同样无法分配）
- 两条快路径不变：已升序直接返回，严格递减整体 reverse

纯旋转版此前在随机 N=1e7 上要 4337 ms（0.24x 于 `std::stable_sort`），小缓冲版降到 **957 ms（0.88x）**，快了 4.5 倍；同一台机器上 11 个场景全部落在 0.82x~1.36x，pipe organ 反而快 36%。零分配版也因新增的「两半已就位」边界早退，随机从 4337 ms 降到 3016 ms（pipe organ 234 → 180 ms）。缓冲收益在 16 KB 后基本饱和（随机：16 KB 966 ms、64 KB 956 ms、256 KB 958 ms、1 MB 940 ms），因此默认取 64 KB。

### 测试

`tests/test_aces.cpp` 新增 `test_stable_inplace()`，并对全部用例生效的分配计数断言：

- 边界规模 0/1/2/3/8/16/17/33/64/65/100/1000/5000
- 6 种数据形态下的 `Record` 稳定性比对（与 `std::stable_sort` 逐元素一致）
- 自定义降序比较器、`std::string` 值类型
- 零分配断言：重载全局 `operator new`，显式传 `buffer_bytes = 0` 时 n=4000 的 `int` 与 `Record` 排序期间堆分配次数必须为 0
- 预算断言：默认路径额外分配不超过 1 次；预算 0 / 16 B / 256 B / 64 KB 下结果与 `std::stable_sort` 逐元素一致
- 120 轮随机模糊测试

测试总数 791 → **942 项**，全部通过。

`benchmark/benchmark.cpp` 新增 `[stable_sort_inplace]` 分组。README 同步：接口表增加 `buffer_bytes`、新增原地版本小节与实测表、benchmark 分组表补一行、异常安全与内存说明改为「先试小缓冲再零分配」、非基数路径结论按本次 A/B 更新。

## 1.19.2

### 不稳定排序：2 路分区改用 pdqsort 标准控制流

`pdqsort_two_way` 原实现用显式栈：128 帧的 `Frame` 数组（每帧 24 字节）、每轮循环检查 `top >= MAX_STACK_DEPTH - 2`、弹出时整帧拷贝；叶子块则先全块扫描一次最小值当哨兵，再做无守卫插入。

本版换成 pdqsort 的标准结构——「小的递归、大的循环」：

- 只对较小的一侧递归，大的一侧继续循环（尾递归消除），递归深度不超过 log₂n，显式栈与深度检查全部去掉
- 最左块用带边界检查的插入排序，其余块用无哨兵插入（划分保证其左邻不大于块内所有元素），省掉每块一次的最小值扫描
- 坏划分后打乱采样位置（`bad_allowed` 计数与原语义一致），降低再次取到同样差 pivot 的概率

本机 A/B（N=1e7 全随机，`-O3 -march=native`，同一进程交替各跑 2 轮）：旧 525.9~532.1 ms、新 526.2~527.3 ms，差异落在噪声内，即改造不带来退化；`aces::sort` 与 pdqsort 参考实现持平（1.00x）。完整基准 N=1e7（`-O3`，独占机器）：完全随机 ACES 528.6 ms / `std::sort` 539.9 ms / pdqsort 528.3 ms（vs std 1.02x，vs pdq 1.00x）；791 项正确性测试与对抗基准结果无变化。

改造动机是消除对编译器优化能力的依赖：3 KB 栈数组、整帧拷贝、每轮热循环里的深度检查，在寄存器压力不同的编译器上会生成额外的访存与分支，而参考实现是纯递归 + 尾调用消除。分区逻辑、ninether 采样、`already_partitioned` + partial insertion sort 早退等算法内容均未改动。

另：README 的 `[sort]` 表按本次干净机器上的完整基准重测刷新（旧表在多任务并发下测得，同一份代码的耗时被放大 40% 以上），并在「测量环境与波动」中补记并发负载对同一份代码耗时的影响。

## 1.19.1

### 修复：近有序复核扫描在随机数据上的额外开销

`near_sorted_verified` 旧实现只在逆序对总数超过 `limit·n` 时才退出，随机数据要扫过约 25% 的数组才会失败，对抗性数据（伪造采样点的随机数据）因此付出 1.14x~1.20x 的额外代价。改为**逐前缀判定**——当前前缀的逆序比例一旦超过 `limit·i + 64` 立即返回，随机数据在几百个元素内就会被拒绝，真实近有序数据（逆序比例远低于阈值）不受影响。

对抗基准复跑（N=4e6，两次运行）：全部五档采样欺骗的代价从 0.96x~1.20x 降到 **0.77x~1.09x**（噪声量级），随机数据不再付出可感知的复核开销；同时保持 13x~19x 于 `std::stable_sort`。结构数据保留验证不变：pipe organ 0.99x~1.03x vs timsort、6.3x~6.4x vs std；近有序 0.1% 1.78x~1.82x vs timsort。

另：同步 README 版本号与简介中 stable_sort 的实现描述（自然 run 归并 + galloping），并按两次运行刷新对抗性数据章节的全部表格。

## 1.19.0

### 稳定排序：自然 run 归并 + galloping，路由判据抗欺骗

**性能**

`stable_sort` 的归并路径由「固定块宽 24 的等宽两两归并」改为「自然 run 检测 + 两两归并 + galloping 折叠」。旧实现对数据形态无感知：pipe organ 这种「两个超长 run」的数据也要做 log₂(n/24) ≈ 17 轮全量搬运，而新实现只需 1 轮。N=1e7 实测：

| 场景 | 1.18.2 | 1.19.0 | 变化 | vs timsort |
|---|---|---|---|---|
| pipe organ | 144.0 ms | **12.5 ms** | 快 11.5 倍 | 0.13x → 0.97x |
| 高度有序(0.1%交换) | 153.2 ms | **54.0 ms** | 快 2.8 倍 | 0.89x → 1.63x |
| 扰动 pipe organ(0.1%) | 211.4 ms | **53.5 ms** | 快 4.0 倍 | 0.68x → 1.63x |
| 几乎有序(1%交换) | 206.4 ms | **148.7 ms** | 快 28% | 1.00x → 0.92x |
| 完全随机 | 149.7 ms | **106.1 ms** | 快 29% | 13.82x → 9.49x |

1.18.2 中「timsort 在 pipe organ 上领先 7.6 倍」这一短板已消除（12.5 ms vs 12.2 ms）。无结构数据仍由基数排序数倍领先（随机 8.0x、重复值 16x~21x、锯齿 11.8x 于 `std::stable_sort`）。

实现要点：

- `detect_stable_runs`：扫出自然 run，短于 24 的用二分插入补齐；只有**严格递减**的 run 才整体 reverse，此时 run 内无相等元素，稳定语义安全
- `merge_run`：左块连续取走 7 个后改用 `upper_bound` 一次查出可整段搬运的范围，右块同理用 `lower_bound`，把超长有序段从逐元素比较降为 O(log n)
- run 表一次性 `reserve`，分配失败回落 `std::stable_sort`

**抗欺骗**

1.18.2 的对抗性基准显示：伪造 1024 个采样对或 8192 元素单调前缀，即可把随机数据从基数排序骗到归并，代价 12~16 倍。本版改为「采样只作候选、run 结构作最终判定」：

- 删除 `has_long_monotone_prefix`（局部前缀判据，固定上限 8192，可被极小改动击穿）
- 新增 `near_sorted_verified`：采样判近有序后做全量复核，逆序对比例一旦超阈值立即返回
- 新增 `run_structure_gate`：只数「最大单调段」个数（不是逆序对），超过 n/32 即拒绝归并、退回基数排序。这一步是抗欺骗的关键——伪造采样点改不了真实的 run 数
- 新增 `looks_like_pipe_organ`：作为归并候选条件，与 `sort` 路径判据一致

同样的对抗数据（N=4e6），代价从 12~16 倍降到 0.96x~1.20x，同时仍保持 12x~16x 于 `std::stable_sort` 的优势；真实结构数据未被误挡：pipe organ 5.06 ms（1.07x timsort、6.48x std）、近有序 0.1% 17.0 ms（1.72x timsort、2.04x std）。

**未修复**

`sort` 侧的 pipe organ 误判（代价 1.37x~1.76x，相对 pdqsort 0.69x~0.71x）与重复密度误判（代价约 2x，因 DNF 无 `already_partitioned` 早退）仍在，已在 `benchmark/adversarial.cpp` 中留有阶梯化用例（下降段 150/300 元素、重复采样点 10/40）与 README 记录。

## 1.18.2

### 测试与基准：pdqsort 倍率、对抗性数据基准

库本体无功能改动，本版是 1.18.1 验证工作的延续。

- **基准同步同类型对照**：`benchmark/benchmark.cpp` 的 `[sort]` 组新增 `vs pdq` 列；`[stable_sort]` 组加入 timsort（同为稳定排序）作为同类型对照，新增 `vs tim` 列。与 `std` 相比，同类实现更能反映路由决策的得失。
- **参考实现抽头**：`pdqsort_ref` / `timsort_ref` / `naive_qsort` 移到 `benchmark/reference_sorts.h`，由 `benchmark.cpp` 与 `adversarial.cpp` 共用。
- **新增 `benchmark/adversarial.cpp`**：针对本库路由判据（而非「比较排序」这一大类）构造对抗数据，每项给「对抗数据」与「抹掉对抗特征的对照数据」两行，同进程测量，输出「代价 = 对抗耗时 / 对照耗时」，该比值与编译器、CPU 无关。实测 N=1e6（sort）/ N=4e6（stable_sort）：

  | 场景 | 攻击的判据 | vs pdq | 代价 |
  |---|---|---|---|
  | pipe organ 误判 | 中点后 200 对下降 > 0.6 → 强制碎 run 归并 | 0.70x~0.74x | 1.38x |
  | 重复采样欺骗 → DNF | 40 个采样点同值即判「重复密集」 | 0.82x~0.93x | 1.90x~2.03x |
  | 8192 单调前缀（stable） | `has_long_monotone_prefix` 上限写死 8192 | 0.91x~0.94x（vs std） | **13.7x~15.8x** |
  | 1024 采样对修正（stable） | 固定步长只取 1024 个相邻对 | 0.90x~0.93x（vs std） | **12.2x~15.0x** |

  这三处的共同根因是判定只看局部采样。`stable_sort` 仅改 0.03% 的数据就从基数排序退回归并，10 倍以上的优势被抹平；`sort` 的 pipe organ 判据一旦为真会置 `prefer_merge` 并跳过 run 数判据，等于放弃「碎 run 交给快排」的保护。趋势采样与 run 数阈值经检验不是弱点（被误导仅损失 1%~10%，阈值上归并反而快 0%~5%）。所有对抗数据均通过正确性校验，是「变慢」而非「排序错误」。上述弱点的修复会改动路由判据，尚未实施。
- **CMake 新增 `aces_adversarial` 目标**，README 补充「针对路由判据的对抗性数据」「测量环境与波动」两节，并把 `[stable_sort]` 性能表补齐 timsort 列。

`[stable_sort]` 加 timsort 对照后暴露一个此前被掩盖的短板：timsort 在 pipe organ 这类超长单调段数据上，靠 galloping 折叠在 18.8 ms 内完成，而本库稳定版逐元素归并需 144.0 ms（N=1e7，0.13x）。本库稳定版没有 galloping 实现，这是明确短板。

## 1.18.1

### 测试：值类型、比较器与对抗性输入

库本体无功能改动，本版补齐了三块此前没有覆盖的验证。

- **antiqsort 对抗性输入**（`benchmark/antiqsort.h`）：按 McIlroy「A Killer Adversary for Quicksort」的思路实现，数据不预先生成，而是在每次比较时现场给未定值元素赋值，构造出专门针对比较排序的最坏情况全序。定值一旦写入不再改变，因此对手给出的比较结果始终自洽，构成合法的严格弱序——排序结果仍必须正确。实测 n=20000：

  | 算法 | 耗时 | 比较次数 |
  |---|---|---|
  | naive_qsort（无防护，对照） | 280.4 ms | 199 990 000（= n²/2） |
  | ACES `sort` | 1.51 ms | 481 389（≈1.7 n·log₂n） |
  | `std::sort` | 2.14 ms | 879 334 |
  | ACES `stable_sort` | 0.34 ms | 270 173 |
  | `std::stable_sort` | 0.48 ms | 276 533 |

  朴素快排被精确压到 n²/2 次比较，证明对手有效；ACES 靠坏划分计数回退堆排序，稳定在 O(n log n)，且结果全部通过对手键值校验。测试中以 `30·n·log₂n` 为上限断言，防止将来改动引入平方级退化。

- **值类型覆盖**：`int` / `long long` / `unsigned` / `short` / `signed char` 的基数路径（含负数、全范围随机、全部相等），以及 `double`、`std::string`、自定义 `Record`（含同键载荷，用于校验稳定性）。

- **比较器覆盖**：`std::less<>`、`std::greater<>`、按成员比较、以及「按键函数结果比较」这类会把不同元素判为等价的比较器。此类比较器下不能再用「与 `std::sort` 结果逐元素相同」判定，改为校验「有序 + 是原输入的排列」两个不变量。

- 基准新增两个与规模无关的分组：`[类型与比较器]`（7 种类型/比较器 × 5 种数据形态，同时对比 `sort` 与 `stable_sort`）与 `[antiqsort]`。值类型的计时另加了一道 32MB 的拷贝预算，避免 `std::string` 在短耗时自适应重复时占用过多内存。

### 关于小幅差异（跨环境不可下结论）

本轮新增覆盖最初在本机 `-O2` 下记录了几项「ACES 落后」的结论，后续用同一份对比代码在 4 种配置（`-O2` / `-O3` / `-O2 -march=native` / `-O3 -march=native`）各跑 2 次复核，结论不成立：

- `sort` 在 8 字节值类型全随机数据上的「落后」未复现：`long long` 比值在 1.01x~1.14x，`Record` 在 0.97x~1.12x，最先是 0.79x/0.96x，随后同配置复跑变成 1.06x/1.12x。
- `sort` 搭配 `greater<>`：0.99x~1.12x，方向随配置翻转。
- `stable_sort` 非整型路径：0.72x~0.99x，方向一致（略慢），但幅度不可引用；`-O2` 下 `greater<>` 两次运行分别为 0.78x 与 0.96x。
- `stable_sort` 近有序 `int`：0.72x~0.99x，同样只可作趋势参考。

因此 README 中不再断言 0.8x~1.2x 区间内的优劣，只保留方向稳定的结论：整型基数排序（≥10x）、结构识别（近有序 / pipe organ，数倍到数十倍）、antiqsort 下的 O(n log n) 保证。相关数字的判读规则记录在 README 的「测量环境与波动」一节。

## 1.18.0

### 性能：`stable_sort` 重写

稳定排序此前走「递归归并 + 每层搬回原数组」，在全部中等规模用例上都落后 `std::stable_sort`（实测 0.69x~0.94x）。本版做了三处改动：

- **自底向上归并 + ping-pong 缓冲**：相邻两轮在「主数组」与「临时缓冲」之间交替，每层访存由 3n 降为 2n，末轮才按需搬回一次；小块（16 个元素）用二分插入排序起手，两段若整体已就序（左段最大 ≤ 右段最小）直接整体搬运而不逐个比较。
- **整型基数排序路径**：值为整型且比较器恰为默认 `std::less` 时改走 LSD 基数排序（天然稳定）。11 位数字使 32 位键只需 3 趟；一趟读完成所有趟的桶计数；若某趟全部键落在同一桶（值域极窄，例如只有 10 种取值）则跳过该趟——重复值密集场景因此常只做 1 趟。
- **路由**：用 1024 点相邻对采样估计「逆序相邻对」占比，并检测开头是否存在长单调前缀（pipe organ 的上升段）。规模 ≤ 65536 或数据无结构（随机 / 重复密集 / 锯齿）时走基数排序，规模更大且有结构时走归并——基数排序的固定趟数在小数组、能装进缓存时更快，而归并在有长有序段时更省。

N = 1e7 实测（vs `std::stable_sort`）：完全随机 0.90x → **7.7x**，大量重复 0.84x → **19.9x**，少量重复 0.79x → **15.4x**，锯齿 0.78x → **11.5x**，完全有序 30x，完全逆序 22x。

### 基准与测试

基准程序重构为四个分组，覆盖全部排序接口（`sort` / `stable_sort` / `partial_sort` / `nth_element`），每个分组只与同类标准库接口对比：

- 计时精度由毫秒提升到**微秒**，时钟改为 `steady_clock`
- **数据拷贝移出计时区间**，只测量算法本身
- 每组取多次运行的最快值（原先为累加平均），抗调度抖动
- **短耗时自适应重复**：单次耗时低于 2ms 时串行排序多份独立拷贝并取平均，避免小规模读数被时钟分辨率吞成 `0.0`（此前 N=1e4/5e4 大量出现 `0.0`、`nanx`、`infx`）
- **修正计时污染**：原实现把 O(n) 的 `CheckSorted` 调用放在计时循环内，且返回值被忽略；现在校验在计时之外单独执行并检查结果，失败打印 `!! 结果错误`
- 新增 `partial_sort`（前 k 个与全排序精确比对）与 `nth_element`（元素就位 + 左右分区性质）的专用校验

### 参考实现缺陷修复

基准中作为对照的 pdqsort 与 timsort 参考实现此前未真正校验过（校验返回值被忽略），实测发现两处会漏排的缺陷。修复后两者才成为有效对照，此前 README 里这两列的数字偏慢，已按修复后的实测数据更新：

- **pdqsort_ref**：`pdqsort_loop` 在子区间小于阈值时写成 `if (leftmost) insertion_sort(...)`，非最左子区间被直接跳过而未排序。改为无条件调用。
- **timsort_ref**：`count_run` 的升序/降序分支判断写反（首对降序时进入升序分支并按升序延伸），近有序数据里会把一段降序误判成超长升序 run，从而跳过排序。改为按首对是否降序分支，延伸条件与之一致。
- `DoNotOptimize` 的 GCC 分支由 `"+r,m"`（读写约束）改为 `"r,m"`（输入约束），避免部分版本报 `impossible constraint in 'asm'`。

## 1.17.0

### 修复

- **`stable_sort` 不保证稳定**：`binary_insertion_sort` 使用 `std::lower_bound` 会把新元素插到相等元素之前，导致相等元素的相对顺序被反转。改用 `std::upper_bound`。
- **`three_way_partition` 采样越界**：`step = n / 8` 在 `n` 可被 8 整除时会解引用 `*last`（未定义行为）。对非平凡类型表现为随机 `std::bad_alloc`，例如 `std::string` 排序直接抛异常。改为 `step = (n - 1) / 8`。

### 性能

- `natural_merge_sort` 改为 ping-pong：相邻两轮在「原数组」与「临时缓冲」间交替，每轮访存由 3n 降为 2n，随机数据约快 39%。
- 新增两路分区 pdqsort，与 DNF 三路按重复密度自适应路由。DNF 无法报告 `already_partitioned`，在近有序数据上每层都要完整递归；两路分区配合 `partial_insertion_sort` 可大幅早退。N=1e7 高度有序：205.2ms → 51.9ms。
- run 统计结果改由调用方传入，消除归并路径中一次重复的 O(n) 扫描。
- 路由修正：识别为 pipe organ 结构时强制走归并。扰动 pipe organ 的 run 结构与高度有序相似，但逆转后半段后两半值域重叠，误走快排会产生病态划分（316ms vs 归并 113ms）。

### 其他

- 临时缓冲分配失败时同时捕获 `std::bad_alloc` 与 `std::length_error`，降级到原地 pdqsort 而非崩溃。
- `release_buffer` 改用 swap 语义，确保内存立即归还分配器。
- 基准新增「完全有序」用例；基准程序移入 `benchmark/` 目录。

## 1.16.0

- 首次以 header-only 库形式发布，提供 `sort` / `stable_sort` / `partial_sort` / `nth_element` / `release_buffer` / `version`。
