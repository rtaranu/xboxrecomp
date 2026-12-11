cmake_minimum_required(VERSION 3.20)
project(input_rumble_map_regression C)
# The console-like rumble mapping (src/input/rumble_map.c): the curve below
# each motor's start, values from the start up unchanged, the environment
# settings and defaults, and the pad test's sends. The pad is a stub, so it
# builds and runs on every host.
set(CMAKE_C_STANDARD 11)
enable_testing()
add_executable(input_rumble_map_test test_main.c ../../src/input/rumble_map.c)
target_include_directories(input_rumble_map_test PRIVATE ../../src/input ../../src)
if(MSVC)
    target_compile_definitions(input_rumble_map_test PRIVATE _CRT_SECURE_NO_WARNINGS)
else()
    target_link_libraries(input_rumble_map_test PRIVATE m)
endif()
add_test(NAME input_rumble_map COMMAND input_rumble_map_test)
