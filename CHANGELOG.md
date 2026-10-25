# 变更记录

本项目遵循语义化版本：主版本号用于不兼容的接口变更，次版本号用于新增功能与性能改进，修订号用于缺陷修复。

## 未发布

### 基准与测试

基准程序重构为四个分组，覆盖全部排序接口（`sort` / `stable_sort` / `partial_sort` / `nth_element`），每个分组只与同类标准库接口对比：

- 计时精度由毫秒提升到**微秒**，时钟改为 `steady_clock`
- **数据拷贝移出计时区间**，只测量算法本身
- 每组取多次运行的最快值（原先为累加平均），抗调度抖动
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
