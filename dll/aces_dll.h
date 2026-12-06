/*
 * ACES C API — 动态库导出接口（aces.dll / libaces.so）
 *
 * 面向 C、C#、Python(ctypes)、Rust 等非 C++ 调用方。C++ 项目建议直接
 * include aces.h（header-only，可在调用点内联，通常更快）。
 *
 * 约定：
 *   - 数据区间统一为半开区间 [data, data + n)，data 必须是连续内存
 *   - cmp 为可空比较器：返回非 0 表示 a < b；传 NULL 等价于升序（std::less）
 *   - n / k / nth 用 size_t；超过 INT_MAX 的区间由库内部回落到标准库实现
 *   - 非法参数（data == NULL、n < 2、k == 0 或 k > n、nth >= n）安全返回，
 *     数组保持不变；本 API 不返回错误码
 *   - C ABI 边界捕获所有 C++ 异常：即使比较器是 C++ 回调并抛出异常，也不会
 *     跨 extern "C" 传播（数组内容可能为部分排序状态）
 *   - 线程安全：可多线程并发调用，缓冲按线程独立缓存
 *   - 每线程的临时缓冲可用 aces_release_buffer_<类型>() 主动回收
 *   - 定义 ACES_DLL_STATIC 后不添加 dllimport/dllexport 修饰，便于静态链接测试
 *
 * 链接方式（Windows）：
 *   GCC/MinGW : 在链接命令里加 -laces（使用 libaces.dll.a），运行时需要 aces.dll
 *   MSVC      : 链接 aces.lib，运行时需要 aces.dll
 */

#ifndef ACES_DLL_H
#define ACES_DLL_H

#include <stddef.h>
#include <stdint.h>

#if defined(ACES_DLL_STATIC)
#  define ACES_DLL_API
#elif defined(_WIN32)
#  ifdef ACES_DLL_EXPORTS
#    define ACES_DLL_API __declspec(dllexport)
#  else
#    define ACES_DLL_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && __GNUC__ >= 4
#  define ACES_DLL_API __attribute__((visibility("default")))
#else
#  define ACES_DLL_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* ---------- 比较器类型（返回非 0 表示 a < b） ---------- */
typedef int (*aces_cmp_i32)(const int32_t* a, const int32_t* b);
typedef int (*aces_cmp_i64)(const int64_t* a, const int64_t* b);
typedef int (*aces_cmp_f32)(const float*   a, const float*   b);
typedef int (*aces_cmp_f64)(const double*  a, const double*  b);

/* ---------- 版本 ---------- */
ACES_DLL_API const char* aces_version(void);

/* ---------- int32_t ---------- */
ACES_DLL_API void aces_sort_i32(int32_t* data, size_t n, aces_cmp_i32 cmp);
ACES_DLL_API void aces_stable_sort_i32(int32_t* data, size_t n, aces_cmp_i32 cmp);
ACES_DLL_API void aces_stable_sort_inplace_i32(int32_t* data, size_t n, aces_cmp_i32 cmp,
                                               size_t buffer_bytes);
ACES_DLL_API void aces_partial_sort_i32(int32_t* data, size_t k, size_t n, aces_cmp_i32 cmp);
ACES_DLL_API void aces_nth_element_i32(int32_t* data, size_t nth, size_t n, aces_cmp_i32 cmp);
ACES_DLL_API void aces_release_buffer_i32(void);

/* ---------- int64_t ---------- */
ACES_DLL_API void aces_sort_i64(int64_t* data, size_t n, aces_cmp_i64 cmp);
ACES_DLL_API void aces_stable_sort_i64(int64_t* data, size_t n, aces_cmp_i64 cmp);
ACES_DLL_API void aces_stable_sort_inplace_i64(int64_t* data, size_t n, aces_cmp_i64 cmp,
                                               size_t buffer_bytes);
ACES_DLL_API void aces_partial_sort_i64(int64_t* data, size_t k, size_t n, aces_cmp_i64 cmp);
ACES_DLL_API void aces_nth_element_i64(int64_t* data, size_t nth, size_t n, aces_cmp_i64 cmp);
ACES_DLL_API void aces_release_buffer_i64(void);

/* ---------- float ---------- */
ACES_DLL_API void aces_sort_f32(float* data, size_t n, aces_cmp_f32 cmp);
ACES_DLL_API void aces_stable_sort_f32(float* data, size_t n, aces_cmp_f32 cmp);
ACES_DLL_API void aces_stable_sort_inplace_f32(float* data, size_t n, aces_cmp_f32 cmp,
                                               size_t buffer_bytes);
ACES_DLL_API void aces_partial_sort_f32(float* data, size_t k, size_t n, aces_cmp_f32 cmp);
ACES_DLL_API void aces_nth_element_f32(float* data, size_t nth, size_t n, aces_cmp_f32 cmp);
ACES_DLL_API void aces_release_buffer_f32(void);

/* ---------- double ---------- */
ACES_DLL_API void aces_sort_f64(double* data, size_t n, aces_cmp_f64 cmp);
ACES_DLL_API void aces_stable_sort_f64(double* data, size_t n, aces_cmp_f64 cmp);
ACES_DLL_API void aces_stable_sort_inplace_f64(double* data, size_t n, aces_cmp_f64 cmp,
                                               size_t buffer_bytes);
ACES_DLL_API void aces_partial_sort_f64(double* data, size_t k, size_t n, aces_cmp_f64 cmp);
ACES_DLL_API void aces_nth_element_f64(double* data, size_t nth, size_t n, aces_cmp_f64 cmp);
ACES_DLL_API void aces_release_buffer_f64(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* ACES_DLL_H */
