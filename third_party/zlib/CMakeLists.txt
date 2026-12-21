# zlib 1.3.1, vendored (sha256 of upstream tarball:
# 9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23).
# Built statically from source on every platform so the compression workload
# runs identical code everywhere instead of whatever zlib the OS ships.
add_library(ins_zlib STATIC
    adler32.c compress.c crc32.c deflate.c infback.c inffast.c inflate.c
    inftrees.c trees.c uncompr.c zutil.c)
target_include_directories(ins_zlib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
# Z_PREFIX renames every zlib symbol to z_*, so the engine can never bind to
# a system libz by accident (Android ships its own, vendor-modified one).
target_compile_definitions(ins_zlib PUBLIC Z_PREFIX)
set_target_properties(ins_zlib PROPERTIES POSITION_INDEPENDENT_CODE ON C_VISIBILITY_PRESET hidden)
if(MSVC)
    target_compile_definitions(ins_zlib PRIVATE _CRT_SECURE_NO_DEPRECATE _CRT_NONSTDC_NO_DEPRECATE)
    target_compile_options(ins_zlib PRIVATE /w)
else()
    target_compile_definitions(ins_zlib PRIVATE HAVE_UNISTD_H)
    target_compile_options(ins_zlib PRIVATE -w)
endif()
