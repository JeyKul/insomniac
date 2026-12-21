# Host regression tests (Linux).
find_package(Threads REQUIRED)
find_package(JNI QUIET)
if(JNI_INCLUDE_DIRS)
    # Whole-engine smoke test through the real Android JNI bridge.
    add_executable(native_workload_smoke native_workload_smoke.cpp)
    target_include_directories(native_workload_smoke PRIVATE ${JNI_INCLUDE_DIRS} ../core/include ../core/src)
    target_link_libraries(native_workload_smoke PRIVATE ins_zlib insomniac_aes Threads::Threads)
    target_compile_options(native_workload_smoke PRIVATE -O2 -Wall -Wextra -Werror)
    add_test(NAME native_workload_smoke COMMAND native_workload_smoke)

    add_executable(hotplug_probe ../tools/hotplug_probe.cpp)
    target_include_directories(hotplug_probe PRIVATE ${JNI_INCLUDE_DIRS} ../core/include ../core/src)
    target_link_libraries(hotplug_probe PRIVATE ins_zlib insomniac_aes Threads::Threads)
    add_library(fake_hotplug SHARED ../tools/fake_hotplug.c)
    target_link_libraries(fake_hotplug PRIVATE dl)
    add_test(NAME hotplug_sim COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/hotplug_sim.sh)
    set_tests_properties(hotplug_sim PROPERTIES ENVIRONMENT
        "PROBE=$<TARGET_FILE:hotplug_probe>;FAKE_HOTPLUG=$<TARGET_FILE:fake_hotplug>")
else()
    message(STATUS "JNI headers not found: skipping native_workload_smoke and hotplug_sim")
endif()

# The Windows/Apple runner, compiled on Linux so CI exercises it everywhere.
add_executable(portable_runner_test portable_runner_test.cpp ../core/src/engine.cpp)
target_include_directories(portable_runner_test PRIVATE ../core/include ../core/src)
target_compile_definitions(portable_runner_test PRIVATE INS_FORCE_PORTABLE_RUNNER)
target_link_libraries(portable_runner_test PRIVATE ins_zlib insomniac_aes Threads::Threads)
target_compile_options(portable_runner_test PRIVATE -O3 -ffp-contract=fast -Wall -Wextra)
add_test(NAME portable_runner COMMAND portable_runner_test)

add_test(NAME cli_single_workload COMMAND insomniac workload 2 --cpu 0)
