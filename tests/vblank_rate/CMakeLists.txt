cmake_minimum_required(VERSION 3.20)
project(vblank_rate_test C)
# The vblank rate's rule (vblank_rate.c) is pure: the mode word and the
# environment value are arguments, so the test builds it alone, on every host.
set(CMAKE_C_STANDARD 11)
add_executable(vblank_rate_test test_main.c ../../src/kernel/vblank_rate.c)
target_include_directories(vblank_rate_test PRIVATE ../../src/kernel)
enable_testing()
add_test(NAME vblank_rate_test COMMAND vblank_rate_test)
