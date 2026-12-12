# Insomniac engine (static library). Consumed by the Android JNI library, the
# desktop CLI and the iOS app. Identical sources and optimization flags on
# every platform; see docs/CONSISTENCY.md.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/zlib ${CMAKE_CURRENT_BINARY_DIR}/zlib)

add_library(insomniac_core STATIC src/engine.cpp)
target_include_directories(insomniac_core PUBLIC include)
target_compile_features(insomniac_core PRIVATE cxx_std_17)
set_target_properties(insomniac_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_link_libraries(insomniac_core PRIVATE ins_zlib)
find_package(Threads REQUIRED)
target_link_libraries(insomniac_core PUBLIC Threads::Threads)

set(INS_ENGINE_VERSION "dev" CACHE STRING "Engine version string")
target_compile_definitions(insomniac_core PRIVATE INS_ENGINE_VERSION="${INS_ENGINE_VERSION}")

# Optimization flags are part of the benchmark definition: clang/gcc -O3 with
# FP contraction everywhere. x86-64 targets the x86-64-v2 baseline (SSE4.2,
# 128-bit vectors, same as Android's x86_64 ABI) so x86 and ARM (NEON, 128-bit)
# get comparable vector width; no AVX/AVX-512 auto-vectorization.
if(MSVC AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    message(WARNING "Insomniac release builds use clang-cl; MSVC cl.exe results are not comparable.")
    target_compile_options(insomniac_core PRIVATE /O2 /fp:fast)
elseif(MSVC)  # clang-cl
    target_compile_options(insomniac_core PRIVATE /O2 /clang:-O3 /clang:-ffp-contract=fast)
else()
    target_compile_options(insomniac_core PRIVATE -O3 -ffp-contract=fast -fno-exceptions)
endif()

if(MSVC)
    if(CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X64)$" AND CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        target_compile_options(insomniac_core PRIVATE /clang:-march=x86-64-v2)
    endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND NOT ANDROID AND NOT APPLE)
    target_compile_options(insomniac_core PRIVATE -march=x86-64-v2)
endif()
if(APPLE AND CMAKE_OSX_ARCHITECTURES MATCHES "x86_64")
    target_compile_options(insomniac_core PRIVATE "SHELL:-Xarch_x86_64 -march=x86-64-v2")
endif()
