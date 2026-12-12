# Linux GUI: one portable binary. Dear ImGui and GLFW (X11 backend) are built
# in; GLFW loads libX11 and libGL at runtime, so only glibc is linked.
set(GLFW_BUILD_WAYLAND OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_X11 ON CACHE BOOL "" FORCE)
set(GLFW_BUILD_DOCS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(GLFW_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
set(GLFW_INSTALL OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
add_subdirectory(${CMAKE_CURRENT_LIST_DIR}/../../third_party/glfw ${CMAKE_CURRENT_BINARY_DIR}/glfw EXCLUDE_FROM_ALL)

set(IMGUI ${CMAKE_CURRENT_LIST_DIR}/../../third_party/imgui)
add_executable(insomniac_gui_linux main.cpp
    ${IMGUI}/imgui.cpp ${IMGUI}/imgui_draw.cpp ${IMGUI}/imgui_tables.cpp ${IMGUI}/imgui_widgets.cpp
    ${IMGUI}/backends/imgui_impl_glfw.cpp ${IMGUI}/backends/imgui_impl_opengl3.cpp)
set_target_properties(insomniac_gui_linux PROPERTIES OUTPUT_NAME "insomniac-gui")
target_compile_features(insomniac_gui_linux PRIVATE cxx_std_17)
target_include_directories(insomniac_gui_linux PRIVATE ../../frontend ${IMGUI})
target_compile_definitions(insomniac_gui_linux PRIVATE IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS GLFW_INCLUDE_NONE)
target_link_libraries(insomniac_gui_linux PRIVATE insomniac_core glfw ${CMAKE_DL_LIBS})
if(TARGET insomniac_gpu)
    target_link_libraries(insomniac_gui_linux PRIVATE insomniac_gpu)
    target_compile_definitions(insomniac_gui_linux PRIVATE INS_HAVE_GPU)
endif()
target_link_options(insomniac_gui_linux PRIVATE -static-libstdc++ -static-libgcc)
install(TARGETS insomniac_gui_linux RUNTIME DESTINATION .)
