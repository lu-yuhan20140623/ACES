cmake_minimum_required(VERSION 3.14)

project(ACES
        VERSION 1.17.0
        DESCRIPTION "Almost-sorted Optimization Sorting Library (header-only)"
        LANGUAGES CXX)

# ---- header-only 库目标 ----
add_library(aces INTERFACE)
add_library(ACES::aces ALIAS aces)

target_include_directories(aces INTERFACE
    $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
    $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
target_compile_features(aces INTERFACE cxx_std_17)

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

if(MSVC)
    # 源码与执行字符集统一为 UTF-8，保证示例与测试中的中文正常输出
    add_compile_options(/utf-8)
endif()

if(ACES_BUILD_EXAMPLES)
    add_executable(aces_example examples/basic.cpp)
    target_link_libraries(aces_example PRIVATE ACES::aces)
endif()

if(ACES_BUILD_TESTS)
    enable_testing()
    add_executable(aces_tests tests/test_aces.cpp)
    target_link_libraries(aces_tests PRIVATE ACES::aces)
    add_test(NAME aces_tests COMMAND aces_tests)
endif()

if(ACES_BUILD_BENCHMARK)
    add_executable(aces_benchmark benchmark/benchmark.cpp)
    target_link_libraries(aces_benchmark PRIVATE ACES::aces)

    add_executable(aces_adversarial benchmark/adversarial.cpp)
    target_link_libraries(aces_adversarial PRIVATE ACES::aces)
endif()
