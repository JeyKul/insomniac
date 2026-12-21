cmake_minimum_required(VERSION 3.22.1)
project(throughputbench LANGUAGES C CXX)

# ---------------------------------------------------------------------------
# Bundled zlib 1.3.1 (third_party/zlib, unmodified upstream sources).
#
# The compression workload used to link the device's system libz, whose
# implementation differs between Android releases and vendors (AOSP ships a
# Chromium-derived zlib with SIMD paths on newer versions). Building our own
# copy makes the workload measure the CPU, not the OS. Z_PREFIX renames every
# zlib symbol to z_*, so it can never bind to the system library by accident.
# ---------------------------------------------------------------------------
set(INSOMNIAC_ZLIB_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/zlib)
add_library(insomniac_zlib STATIC
    ${INSOMNIAC_ZLIB_DIR}/adler32.c
    ${INSOMNIAC_ZLIB_DIR}/compress.c
    ${INSOMNIAC_ZLIB_DIR}/crc32.c
    ${INSOMNIAC_ZLIB_DIR}/deflate.c
    ${INSOMNIAC_ZLIB_DIR}/inffast.c
    ${INSOMNIAC_ZLIB_DIR}/inflate.c
    ${INSOMNIAC_ZLIB_DIR}/inftrees.c
    ${INSOMNIAC_ZLIB_DIR}/trees.c
    ${INSOMNIAC_ZLIB_DIR}/uncompr.c
    ${INSOMNIAC_ZLIB_DIR}/zutil.c)
target_compile_definitions(insomniac_zlib PUBLIC Z_PREFIX)
target_include_directories(insomniac_zlib BEFORE PUBLIC ${INSOMNIAC_ZLIB_DIR})
target_compile_options(insomniac_zlib PRIVATE -O3 -fvisibility=hidden -w)
set_target_properties(insomniac_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON)

# ---------------------------------------------------------------------------
# Hardware AES kernels. Each one is compiled with the extra ISA flags it needs
# in its own translation unit; the engine checks the CPU at run time (HWCAP /
# CPUID) and falls back to the portable software AES when the extension is
# missing, so the APK still runs on every ARMv7 / ARMv8 / x86_64 device.
# ---------------------------------------------------------------------------
if(ANDROID_ABI)
    set(INSOMNIAC_ABI ${ANDROID_ABI})
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(INSOMNIAC_ABI "arm64-v8a")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^arm")
    set(INSOMNIAC_ABI "armeabi-v7a")
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
    set(INSOMNIAC_ABI "x86_64")
else()
    set(INSOMNIAC_ABI "unknown")
endif()

set(INSOMNIAC_AES_HW_SOURCES "")
if(INSOMNIAC_ABI STREQUAL "arm64-v8a")
    set(INSOMNIAC_AES_HW_SOURCES aes_armv8.cpp)
    set_source_files_properties(aes_armv8.cpp PROPERTIES
        COMPILE_OPTIONS "-march=armv8-a+crypto")
elseif(INSOMNIAC_ABI STREQUAL "armeabi-v7a")
    # AArch32 Crypto Extensions exist only on ARMv8 cores running 32-bit code;
    # the dispatcher enables this path only when HWCAP2_AES is reported.
    set(INSOMNIAC_AES_HW_SOURCES aes_armv8.cpp)
    set_source_files_properties(aes_armv8.cpp PROPERTIES
        COMPILE_OPTIONS "-march=armv8-a;-mfpu=crypto-neon-fp-armv8")
elseif(INSOMNIAC_ABI STREQUAL "x86_64")
    set(INSOMNIAC_AES_HW_SOURCES aes_x86.cpp)
    set_source_files_properties(aes_x86.cpp PROPERTIES
        COMPILE_OPTIONS "-maes;-msse4.1")
endif()

add_library(throughputbench SHARED benchmark_engine.cpp ${INSOMNIAC_AES_HW_SOURCES})
target_compile_features(throughputbench PRIVATE cxx_std_17)
target_compile_options(throughputbench PRIVATE -O3 -ffp-contract=fast -fno-exceptions)
if(INSOMNIAC_AES_HW_SOURCES)
    target_compile_definitions(throughputbench PRIVATE INSOMNIAC_HAVE_AES_HW=1)
endif()
find_library(log-lib log)
target_link_libraries(throughputbench PRIVATE insomniac_zlib ${log-lib})
