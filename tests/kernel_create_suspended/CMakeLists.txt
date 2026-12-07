cmake_minimum_required(VERSION 3.20)
project(kernel_create_suspended_test C)
# A thread made with CreateSuspended does not run before its first resume.
set(CMAKE_C_STANDARD 11)
add_subdirectory(../.. runtime)
add_executable(kernel_create_suspended_test test_main.c)
target_include_directories(kernel_create_suspended_test PRIVATE ../../src/kernel)
target_link_libraries(kernel_create_suspended_test PRIVATE xboxrecomp)
enable_testing()

add_test(NAME kernel_create_suspended
         COMMAND kernel_create_suspended_test
                 ${CMAKE_CURRENT_SOURCE_DIR}/../../tools/conformance/test.xbe)
set_tests_properties(kernel_create_suspended PROPERTIES
    PASS_REGULAR_EXPRESSION "create-suspended PASS"
    FAIL_REGULAR_EXPRESSION "FAIL"
    TIMEOUT 60)
