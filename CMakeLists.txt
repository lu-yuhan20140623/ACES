cmake_minimum_required(VERSION 3.14)

project(ACES
        VERSION 1.24.6
        DESCRIPTION "Almost-sorted Optimization Sorting Library (header-only)"
        LANGUAGES CXX)

find_package(Threads REQUIRED)

# ---- header-only 库目标 ----
add_library(aces INTERFACE)
add_library(ACES::aces ALIAS aces)

target_include_directories(aces INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(aces INTERFACE cxx_std_17)
# 并行接口使用 std::thread；Linux 下需要 pthread，由 Threads::Threads 传播给使用者
target_link_libraries(aces INTERFACE Threads::Threads)

# ---- 安装规则 ----
include(GNUInstallDirs)
install(FILES aces.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(TARGETS aces EXPORT ACESTargets)
install(EXPORT ACESTargets
        NAMESPACE ACES::
        DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ACES)

# ---- 可选目标 ----
option(ACES_BUILD_EXAMPLES  "Build ACES examples"   ON)
option(ACES_BUILD_TESTS     "Build ACES tests"      ON)
option(ACES_BUILD_BENCHMARK "Build ACES benchmark"  ON)
option(ACES_WARNINGS        "Build dev targets with strict warnings" ON)
option(ACES_ENABLE_SANITIZERS "Build with AddressSanitizer + UndefinedBehaviorSanitizer" OFF)

if(MSVC)
    # 源码与执行字符集统一为 UTF-8，保证示例与测试中的中文正常输出
    add_compile_options(/utf-8)
endif()

# 严格告警只作用于本仓库的开发目标（测试/基准/示例），不通过 INTERFACE 传播给使用者
set(ACES_DEV_WARNINGS "")
if(ACES_WARNINGS)
    if(MSVC)
        set(ACES_DEV_WARNINGS /W4)
    else()
        set(ACES_DEV_WARNINGS -Wall -Wextra -Wpedantic -Wshadow)
    endif()
endif()

if(ACES_ENABLE_SANITIZERS)
    if(NOT MSVC)
        add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=address,undefined)
    else()
        message(WARNING "ACES_ENABLE_SANITIZERS 仅支持 GCC/Clang")
    endif()
endif()

if(ACES_BUILD_EXAMPLES)
    add_executable(aces_example examples/basic.cpp)
    target_link_libraries(aces_example PRIVATE ACES::aces)
    target_compile_options(aces_example PRIVATE ${ACES_DEV_WARNINGS})
endif()

if(ACES_BUILD_TESTS)
    enable_testing()
    add_executable(aces_tests tests/test_aces.cpp)
    target_link_libraries(aces_tests PRIVATE ACES::aces)
    target_compile_options(aces_tests PRIVATE ${ACES_DEV_WARNINGS})
    add_test(NAME aces_tests COMMAND aces_tests)

    # C API 同样纳入测试：静态链接 dll/aces_dll.cpp，不需要真正构建/加载动态库
    add_executable(aces_c_api_tests tests/test_aces.cpp dll/aces_dll.cpp)
    target_compile_definitions(aces_c_api_tests PRIVATE ACES_TEST_C_API ACES_DLL_STATIC)
    target_link_libraries(aces_c_api_tests PRIVATE ACES::aces)
    target_compile_options(aces_c_api_tests PRIVATE ${ACES_DEV_WARNINGS})
    add_test(NAME aces_c_api_tests COMMAND aces_c_api_tests)
endif()

if(ACES_BUILD_BENCHMARK)
    add_executable(aces_benchmark benchmark/benchmark.cpp)
    target_link_libraries(aces_benchmark PRIVATE ACES::aces)
    target_compile_options(aces_benchmark PRIVATE ${ACES_DEV_WARNINGS})

    # GNU parallel mode 作为并行接口的对照实现（仅 GCC 提供 <parallel/algorithm>）
    if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        find_package(OpenMP COMPONENTS CXX)
        if(OpenMP_CXX_FOUND)
            target_link_libraries(aces_benchmark PRIVATE OpenMP::OpenMP_CXX)
            target_compile_definitions(aces_benchmark PRIVATE ACES_HAVE_GNU_PARALLEL)
        endif()
    endif()

    add_executable(aces_adversarial benchmark/adversarial.cpp)
    target_link_libraries(aces_adversarial PRIVATE ACES::aces)
    target_compile_options(aces_adversarial PRIVATE ${ACES_DEV_WARNINGS})
endif()

# ---- 可选：动态库（C API） ----
option(ACES_BUILD_DLL "Build the ACES shared library exporting a C API" OFF)
if(ACES_BUILD_DLL)
    add_library(aces_shared SHARED dll/aces_dll.cpp)
    add_library(ACES::shared ALIAS aces_shared)

    target_include_directories(aces_shared PUBLIC
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/dll>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    target_compile_features(aces_shared PUBLIC cxx_std_17)
    target_compile_definitions(aces_shared PRIVATE ACES_DLL_EXPORTS)
    target_compile_options(aces_shared PRIVATE ${ACES_DEV_WARNINGS})

    # 只导出 C API：模板实例与标准库符号不进入导出表
    set_target_properties(aces_shared PROPERTIES
        OUTPUT_NAME aces
        VERSION ${PROJECT_VERSION}
        SOVERSION 1
        CXX_VISIBILITY_PRESET hidden
        VISIBILITY_INLINES_HIDDEN ON)
    if(WIN32)
        set_target_properties(aces_shared PROPERTIES PREFIX "" IMPORT_PREFIX "")
    endif()

    install(TARGETS aces_shared EXPORT ACESTargets
            RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
            LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
            ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(FILES dll/aces_dll.h DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
endif()
