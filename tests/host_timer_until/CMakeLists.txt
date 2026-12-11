cmake_minimum_required(VERSION 3.20)
project(host_timer_until_test C)
# The timer thread's exact sleep (host_time.c) needs nothing but the host's
# clock and wait, so the test builds it alone, on every host.
set(CMAKE_C_STANDARD 11)
add_executable(host_timer_until_test test_main.c ../../src/platform/host_time.c)
target_include_directories(host_timer_until_test PRIVATE ../../src/platform)
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(host_timer_until_test PRIVATE Threads::Threads)
endif()
enable_testing()
add_test(NAME host_timer_until_test COMMAND host_timer_until_test)
