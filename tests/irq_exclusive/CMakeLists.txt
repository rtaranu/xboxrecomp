cmake_minimum_required(VERSION 3.20)
project(irq_exclusive_test C)
# Routines that stop the guest threads (kernel_hal.c, RECOMP_IRQ_EXCLUSIVE):
# real threads racing, so it runs for a few seconds.
set(CMAKE_C_STANDARD 11)
add_subdirectory(../.. runtime)
add_executable(irq_exclusive_test test_main.c)
target_include_directories(irq_exclusive_test PRIVATE ../../src/kernel ../../src)
target_link_libraries(irq_exclusive_test PRIVATE xboxrecomp)
enable_testing()
add_test(NAME irq_exclusive_test COMMAND irq_exclusive_test)
