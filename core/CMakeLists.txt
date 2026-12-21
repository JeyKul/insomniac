# Insomniac engine (static library). Consumed by the Android JNI library, the
# desktop CLI and the iOS app. Identical sources and optimization flags on
# every platform; see docs/CONSISTENCY.md.
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../third_party/zlib ${CMAKE_CURRENT_BINARY_DIR}/zlib)

# Hardware AES-256 CTR kernels (workload 2). Each one is compiled with the
# extra ISA flags it needs in its own translation unit and is only called
# after a run-time CPU feature check, so the rest of the engine keeps the
# baseline ISA and CPUs without AES instructions use the portable T-table AES.
if(ANDROID_ABI)
    set(INS_AES_ARCH ${ANDROID_ABI})
elseif(APPLE AND CMAKE_OSX_ARCHITECTURES)
    set(INS_AES_ARCH apple-universal)
elseif(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(ARM64|arm64)$")
    set(INS_AES_ARCH arm64-v8a)
elseif(MSVC AND CMAKE_CXX_COMPILER_ARCHITECTURE_ID MATCHES "^(x64|X64)$")
    set(INS_AES_ARCH x86_64)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
    set(INS_AES_ARCH arm64-v8a)
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(INS_AES_ARCH x86_64)
else()
    set(INS_AES_ARCH none)
endif()

set(INS_AES_SOURCES "")
if(INS_AES_ARCH STREQUAL "arm64-v8a")
    set(INS_AES_SOURCES src/aes_armv8.cpp)
    if(MSVC)
        set_source_files_properties(src/aes_armv8.cpp PROPERTIES COMPILE_OPTIONS "/clang:-march=armv8-a+crypto")
    else()
        set_source_files_properties(src/aes_armv8.cpp PROPERTIES COMPILE_OPTIONS "-march=armv8-a+crypto")
    endif()
elseif(INS_AES_ARCH STREQUAL "armeabi-v7a")
    # AArch32 Crypto Extensions exist only on ARMv8 cores running 32-bit code;
    # the dispatcher enables this path only when HWCAP2_AES is reported.
    set(INS_AES_SOURCES src/aes_armv8.cpp)
    set_source_files_properties(src/aes_armv8.cpp PROPERTIES
        COMPILE_OPTIONS "-march=armv8-a;-mfpu=crypto-neon-fp-armv8")
elseif(INS_AES_ARCH STREQUAL "x86_64")
    set(INS_AES_SOURCES src/aes_x86.cpp)
    if(MSVC)
        set_source_files_properties(src/aes_x86.cpp PROPERTIES COMPILE_OPTIONS "/clang:-maes;/clang:-msse4.1")
    else()
        set_source_files_properties(src/aes_x86.cpp PROPERTIES COMPILE_OPTIONS "-maes;-msse4.1")
    endif()
elseif(INS_AES_ARCH STREQUAL "apple-universal")
    # One compiler run per slice: each kernel compiles to nothing on the
    # other architecture (see the guards in the sources).
    set(INS_AES_SOURCES src/aes_armv8.cpp src/aes_x86.cpp)
    set_source_files_properties(src/aes_armv8.cpp PROPERTIES COMPILE_OPTIONS "SHELL:-Xarch_arm64 -march=armv8-a+crypto")
    set_source_files_properties(src/aes_x86.cpp PROPERTIES COMPILE_OPTIONS "SHELL:-Xarch_x86_64 -maes;SHELL:-Xarch_x86_64 -msse4.1")
endif()

# Separate object library so host tests that compile engine.cpp themselves
# link the same kernels (and get INSOMNIAC_HAVE_AES_HW through it).
add_library(insomniac_aes INTERFACE)
if(INS_AES_SOURCES)
    add_library(insomniac_aes_hw OBJECT ${INS_AES_SOURCES})
    target_compile_features(insomniac_aes_hw PRIVATE cxx_std_17)
    set_target_properties(insomniac_aes_hw PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_sources(insomniac_aes INTERFACE $<TARGET_OBJECTS:insomniac_aes_hw>)
    target_compile_definitions(insomniac_aes INTERFACE INSOMNIAC_HAVE_AES_HW=1)
endif()

add_library(insomniac_core STATIC src/engine.cpp)
target_link_libraries(insomniac_core PRIVATE insomniac_aes)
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
