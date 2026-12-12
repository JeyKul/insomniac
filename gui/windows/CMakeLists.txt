# Windows GUI: one self-contained exe using only DLLs that ship with Windows 7+.
add_executable(insomniac_gui WIN32 main.cpp insomniac.rc)
set_target_properties(insomniac_gui PROPERTIES OUTPUT_NAME "Insomniac")
target_compile_features(insomniac_gui PRIVATE cxx_std_17)
target_include_directories(insomniac_gui PRIVATE ../../frontend)
target_link_libraries(insomniac_gui PRIVATE insomniac_core comctl32 comdlg32 shell32 advapi32 user32 gdi32)
target_compile_definitions(insomniac_gui PRIVATE UNICODE _UNICODE)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ins_version.h "#define INS_VERSION_STRING \"${INS_ENGINE_VERSION}\"\n")
target_include_directories(insomniac_gui PRIVATE ${CMAKE_CURRENT_BINARY_DIR})
if(MSVC)
    # The rc manifest is the only one; don't let the linker add a second.
    target_link_options(insomniac_gui PRIVATE /MANIFEST:NO)
    # Windows 7 = subsystem 6.01.
    target_link_options(insomniac_gui PRIVATE /SUBSYSTEM:WINDOWS,6.01)
elseif(MINGW)
    target_link_options(insomniac_gui PRIVATE -static -municode)
endif()
install(TARGETS insomniac_gui RUNTIME DESTINATION .)
