cmake_minimum_required(VERSION 3.22)
project(insomniac LANGUAGES C CXX)

# Single self-contained binaries: static C/C++ runtime on Windows.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release)
endif()

if(WIN32)
    # Target Windows 7 APIs everywhere so nothing newer is linked by accident;
    # newer features (EcoQoS opt-out) are resolved at runtime.
    add_compile_definitions(_WIN32_WINNT=0x0601 WINVER=0x0601 NTDDI_VERSION=0x06010000)
endif()

add_subdirectory(core)

option(INS_BUILD_GPU "Build the GPU benchmark (Vulkan and OpenGL)" ON)
if(INS_BUILD_GPU AND NOT APPLE)
    add_subdirectory(gpu)
endif()

option(INS_BUILD_CLI "Build the desktop command-line benchmark" ON)
# INS_ANDROID_CLI: the CLI for Android too, to run over adb (development aid).
option(INS_ANDROID_CLI "Build the CLI for Android (adb shell)" OFF)
if(INS_BUILD_CLI AND NOT IOS AND (NOT ANDROID OR INS_ANDROID_CLI))
    add_subdirectory(cli)
endif()

if(WIN32)
    add_subdirectory(gui/windows)
endif()

option(INS_BUILD_LINUX_GUI "Build the Linux GUI (needs X11 headers)" ON)
if(INS_BUILD_LINUX_GUI AND CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    add_subdirectory(gui/linux)
endif()

option(INS_BUILD_TESTS "Build host regression tests" ON)
if(INS_BUILD_TESTS AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
    enable_testing()
    add_subdirectory(tests)
endif()
