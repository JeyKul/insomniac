cmake_minimum_required(VERSION 3.22)
project(insomniac LANGUAGES C CXX)

# Single self-contained binaries: static C/C++ runtime on Windows.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

add_subdirectory(core)

option(INS_BUILD_CLI "Build the desktop command-line benchmark" ON)
if(INS_BUILD_CLI AND NOT IOS AND NOT ANDROID)
    add_subdirectory(cli)
endif()

option(INS_BUILD_TESTS "Build host regression tests" ON)
if(INS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    enable_testing()
    add_subdirectory(tests)
endif()
