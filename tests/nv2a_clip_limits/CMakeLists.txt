cmake_minimum_required(VERSION 3.20)
project(nv2a_clip_limits_regression C)
enable_testing()
add_executable(nv2a-clip-limits-test clip_limits_test.c
    ../../src/kernel/nv2a_pb_exec.c
    ../../src/kernel/nv2a_vsh_interp.c
    ../../src/kernel/nv2a_combiner.c
    ../../src/kernel/nv2a_flip_hold.c
    ../../src/kernel/nv2a_perf.c)
target_include_directories(nv2a-clip-limits-test PRIVATE ../../src/kernel ../../src)
if(MSVC)
    target_compile_definitions(nv2a-clip-limits-test PRIVATE _CRT_SECURE_NO_WARNINGS)
elseif(NOT WIN32)
    target_link_libraries(nv2a-clip-limits-test PRIVATE m pthread)
endif()
add_test(NAME nv2a-clip-limits COMMAND nv2a-clip-limits-test)
