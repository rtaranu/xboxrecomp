cmake_minimum_required(VERSION 3.20)
project(kernel_cs_tryenter_test C)
# A critical section taken with RtlTryEnterCriticalSection and released with
# RtlLeaveCriticalSection is free for the next thread.
set(CMAKE_C_STANDARD 11)
add_subdirectory(../.. runtime)
add_executable(kernel_cs_tryenter_test test_main.c)
target_include_directories(kernel_cs_tryenter_test PRIVATE ../../src/kernel)
target_link_libraries(kernel_cs_tryenter_test PRIVATE xboxrecomp)
enable_testing()

set(XBE ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/conformance/test.xbe)
add_test(NAME kernel_cs_tryenter COMMAND kernel_cs_tryenter_test ${XBE})
set_tests_properties(kernel_cs_tryenter PROPERTIES TIMEOUT 60)
