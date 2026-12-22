cmake_minimum_required(VERSION 3.22.1)
project(throughputbench LANGUAGES C CXX)

# Shared engine from the repository root; identical to desktop and iOS builds.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../../../core ${CMAKE_CURRENT_BINARY_DIR}/core)

# Vulkan GPU scene; Vulkan is loaded at runtime (volk), so API 24 devices without it still start.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../../../gpu ${CMAKE_CURRENT_BINARY_DIR}/gpu)

add_library(throughputbench SHARED jni_bridge.cpp)
target_compile_features(throughputbench PRIVATE cxx_std_17)
# System details for result files, shared with the desktop front ends.
target_include_directories(throughputbench PRIVATE ${CMAKE_CURRENT_LIST_DIR}/../../../../../frontend)
target_link_libraries(throughputbench PRIVATE insomniac_core insomniac_gpu android)
# 16 KB page-size compatibility (Android 15+ devices).
target_link_options(throughputbench PRIVATE "-Wl,-z,max-page-size=16384")
