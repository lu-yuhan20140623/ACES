// ACES 基本用法示例
//
// 编译：
//   g++ examples/basic.cpp -I. -o basic -std=c++17 -O2
//   或使用 CMake：cmake -B build && cmake --build build --target aces_example

#if defined(_MSC_VER)
    #pragma execution_character_set("utf-8")  // 仅 MSVC 需要；GCC/Clang 默认按 UTF-8 处理源码
#endif

#include "../aces.h"

#include <algorithm>
#include <iostream>
#include <string>
#include <vector>

#if defined(_WIN32)
    #include <windows.h>
    #include <conio.h>
#endif

// 发行版编译（-DACES_PAUSE_ON_EXIT）：双击运行时等一次按键再退出
#if defined(_WIN32) && defined(ACES_PAUSE_ON_EXIT)
static void wait_before_exit() {
    std::cout << "\n按任意键退出..." << std::flush;
    _getch();
}
#else
static void wait_before_exit() {}
#endif

template <typename T>
void show(const std::string& label, const std::vector<T>& v) {
    std::cout << label;
    for (const auto& x : v) std::cout << x << ' ';
    std::cout << '\n';
}

int main() {
#if defined(_WIN32)
    SetConsoleOutputCP(CP_UTF8);  // 控制台按 UTF-8 解释输出，避免中文乱码
#endif

    // 1. 基本排序
    std::vector<int> a{5, 3, 8, 1, 9, 2, 7};
    aces::sort(a.begin(), a.end());
    show("sort              : ", a);

    // 2. 自定义比较器（降序）
    std::vector<int> b{5, 3, 8, 1, 9, 2, 7};
    aces::sort(b.begin(), b.end(), std::greater<>{});
    show("sort + greater<>  : ", b);

    // 3. 稳定排序：相等元素保持原始相对顺序
    struct Task { int priority; std::string name; };
    std::vector<Task> tasks{{2, "write"}, {1, "read"}, {3, "review"},
                            {1, "plan"},  {2, "test"}};
    aces::stable_sort(tasks.begin(), tasks.end(),
                      [](const Task& x, const Task& y) { return x.priority < y.priority; });
    std::cout << "stable_sort       : ";
    for (const auto& t : tasks) std::cout << t.name << '(' << t.priority << ") ";
    std::cout << "\n  -> priority=1 的 read 仍在 plan 之前，顺序被保留\n";

    // 4. 只取前 k 小且有序
    std::vector<int> c{5, 3, 8, 1, 9, 2, 7, 4, 6, 0};
    aces::partial_sort(c.begin(), c.begin() + 3, c.end());
    std::cout << "partial_sort 前3  : " << c[0] << ' ' << c[1] << ' ' << c[2] << '\n';

    // 5. 只要第 n 小，不要求整体有序
    std::vector<int> d{5, 3, 8, 1, 9, 2, 7, 4, 6, 0};
    aces::nth_element(d.begin(), d.begin() + 4, d.end());
    std::cout << "nth_element 第5小 : " << d[4] << '\n';

    // 6. 近有序数据：ACES 的主场景
    std::vector<int> e(1000000);
    for (size_t i = 0; i < e.size(); ++i) e[i] = static_cast<int>(i);
    std::swap(e[10], e[999999]);          // 只扰动两个位置
    aces::sort(e.begin(), e.end());
    std::cout << "近有序 100 万元素 : " << (std::is_sorted(e.begin(), e.end()) ? "已有序" : "排序失败")
              << '\n';

    // 7. 释放线程局部缓冲（排过超大数组后如需回收内存）
    aces::release_buffer<int>();

    std::cout << "\nACES version " << aces::version() << '\n';
    wait_before_exit();
    return 0;
}
