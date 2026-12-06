/*
 * ACES C API 实现：把 header-only 的模板接口显式实例化为固定类型的 C 函数。
 * 只支持连续内存（指针区间），比较器以 C 函数指针传入，NULL 表示升序。
 */

#include "../aces.h"
#include "aces_dll.h"

#include <limits>

namespace {
// 把 C 函数指针包装成 C++ 比较器（返回 true 表示 a < b）
template <typename T, typename Cmp>
struct c_cmp {
    Cmp fn;
    bool operator()(const T& a, const T& b) const { return fn(&a, &b) != 0; }
};

// 防止 data + n 的指针算术溢出；超过 INT_MAX 的合法区间仍交给库回落 std 实现。
inline bool valid_range(const void* data, std::size_t n) noexcept {
    return data != nullptr
        && n >= 2
        && n <= static_cast<std::size_t>((std::numeric_limits<std::ptrdiff_t>::max)());
}

// C ABI 边界不传播任何 C++ 异常；非法参数在调用前已过滤。
template <typename Fn>
void guard_call(Fn&& fn) noexcept {
    try {
        fn();
    } catch (...) {
    }
}
} // namespace

#define ACES_DLL_DEFINE(TYPE, SUFFIX, CMPTYPE)                                             \
    ACES_DLL_API void aces_sort_##SUFFIX(TYPE* data, size_t n, CMPTYPE cmp) {               \
        if (!valid_range(data, n)) return;                                                 \
        guard_call([&] {                                                                   \
            if (cmp != nullptr) aces::sort(data, data + n, c_cmp<TYPE, CMPTYPE>{cmp});      \
            else                aces::sort(data, data + n);                                \
        });                                                                                \
    }                                                                                      \
    ACES_DLL_API void aces_stable_sort_##SUFFIX(TYPE* data, size_t n, CMPTYPE cmp) {        \
        if (!valid_range(data, n)) return;                                                 \
        guard_call([&] {                                                                   \
            if (cmp != nullptr) aces::stable_sort(data, data + n, c_cmp<TYPE, CMPTYPE>{cmp}); \
            else                aces::stable_sort(data, data + n);                         \
        });                                                                                \
    }                                                                                      \
    ACES_DLL_API void aces_stable_sort_inplace_##SUFFIX(TYPE* data, size_t n, CMPTYPE cmp,  \
                                                        size_t buffer_bytes) {             \
        if (!valid_range(data, n)) return;                                                 \
        guard_call([&] {                                                                   \
            if (cmp != nullptr)                                                            \
                aces::stable_sort_inplace(data, data + n, c_cmp<TYPE, CMPTYPE>{cmp},        \
                                          buffer_bytes);                                   \
            else                                                                           \
                aces::stable_sort_inplace(data, data + n, buffer_bytes);                   \
        });                                                                                \
    }                                                                                      \
    ACES_DLL_API void aces_partial_sort_##SUFFIX(TYPE* data, size_t k, size_t n, CMPTYPE cmp) { \
        if (!valid_range(data, n) || k == 0 || k > n) return;                              \
        guard_call([&] {                                                                   \
            if (cmp != nullptr)                                                            \
                aces::partial_sort(data, data + k, data + n, c_cmp<TYPE, CMPTYPE>{cmp});    \
            else                                                                           \
                aces::partial_sort(data, data + k, data + n);                              \
        });                                                                                \
    }                                                                                      \
    ACES_DLL_API void aces_nth_element_##SUFFIX(TYPE* data, size_t nth, size_t n, CMPTYPE cmp) { \
        if (!valid_range(data, n) || nth >= n) return;                                     \
        guard_call([&] {                                                                   \
            if (cmp != nullptr)                                                            \
                aces::nth_element(data, data + nth, data + n, c_cmp<TYPE, CMPTYPE>{cmp});   \
            else                                                                           \
                aces::nth_element(data, data + nth, data + n);                             \
        });                                                                                \
    }                                                                                      \
    ACES_DLL_API void aces_release_buffer_##SUFFIX(void) {                                 \
        aces::release_buffer<TYPE>();                                                      \
    }

extern "C" {

ACES_DLL_API const char* aces_version(void) {
    return aces::version();
}

ACES_DLL_DEFINE(int32_t, i32, aces_cmp_i32)
ACES_DLL_DEFINE(int64_t, i64, aces_cmp_i64)
ACES_DLL_DEFINE(float,   f32, aces_cmp_f32)
ACES_DLL_DEFINE(double,  f64, aces_cmp_f64)

} // extern "C"
