# GPU benchmark: Vulkan 1.1 and OpenGL (ES 3.1 / 4.3 core) backends. Both APIs
# are loaded at runtime (volk; EGL/WGL + GetProcAddress), so binaries never
# link vulkan-1.dll, libvulkan.so, opengl32.dll or libGL and start without them.
# CC0 texture pack, embedded as a C array (single-file binaries, no Python at build time).
set(INS_PACK ${CMAKE_CURRENT_LIST_DIR}/../assets/textures/sakura.pack)
set(INS_PACK_C ${CMAKE_CURRENT_BINARY_DIR}/sakura_pack.c)
add_custom_command(OUTPUT ${INS_PACK_C}
    COMMAND ${CMAKE_COMMAND} -DINPUT=${INS_PACK} -DOUTPUT=${INS_PACK_C} -DSYMBOL=ins_sakura_pack
            -P ${CMAKE_CURRENT_LIST_DIR}/../cmake/embed_file.cmake
    DEPENDS ${INS_PACK} ${CMAKE_CURRENT_LIST_DIR}/../cmake/embed_file.cmake
    COMMENT "Embedding GPU texture pack")

add_library(insomniac_gpu STATIC
    src/gpu_api.cpp
    src/vk_engine.cpp
    src/gl_engine.cpp
    src/sakura_geometry.cpp
    ${INS_PACK_C}
    ${CMAKE_CURRENT_LIST_DIR}/../third_party/volk/volk.c)
target_include_directories(insomniac_gpu
    PUBLIC include
    PRIVATE src ${CMAKE_CURRENT_LIST_DIR}/../third_party/vulkan/include ${CMAKE_CURRENT_LIST_DIR}/../third_party/volk)
target_compile_features(insomniac_gpu PRIVATE cxx_std_17)
set_target_properties(insomniac_gpu PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(insomniac_gpu PRIVATE VK_NO_PROTOTYPES)
if(WIN32)
    target_compile_definitions(insomniac_gpu PRIVATE VK_USE_PLATFORM_WIN32_KHR)
elseif(ANDROID)
    target_compile_definitions(insomniac_gpu PRIVATE VK_USE_PLATFORM_ANDROID_KHR)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # XCB headers only; libxcb is dlopen'd when onscreen mode is used.
    target_compile_definitions(insomniac_gpu PRIVATE VK_USE_PLATFORM_XCB_KHR)
endif()
target_link_libraries(insomniac_gpu PRIVATE ins_zlib)
if(NOT WIN32)
    target_link_libraries(insomniac_gpu PRIVATE ${CMAKE_DL_LIBS})
endif()
if(MSVC)
    target_compile_options(insomniac_gpu PRIVATE /EHsc)
endif()
