cmake_minimum_required(VERSION 3.22.1)
project(throughputbench LANGUAGES C CXX)

# Shared engine from the repository root; identical to desktop and iOS builds.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../../../../core ${CMAKE_CURRENT_BINARY_DIR}/core)

add_library(throughputbench SHARED jni_bridge.cpp)
target_compile_features(throughputbench PRIVATE cxx_std_17)
target_link_libraries(throughputbench PRIVATE insomniac_core)
# 16 KB page-size compatibility (Android 15+ devices).
target_link_options(throughputbench PRIVATE "-Wl,-z,max-page-size=16384")
