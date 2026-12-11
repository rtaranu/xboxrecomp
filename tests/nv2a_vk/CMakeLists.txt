cmake_minimum_required(VERSION 3.20)
project(nv2a_vk_test C)
enable_testing()
set(CMAKE_C_STANDARD 11)
set(K ${CMAKE_CURRENT_SOURCE_DIR}/../../src/kernel)
set(V ${CMAKE_CURRENT_SOURCE_DIR}/../../src/nv2a_vk)

# Texture decode: no Vulkan needed.
add_executable(nv2a-vk-tex-test nv2a_vk_tex_test.c ${V}/nv2a_vk_tex.c)
target_include_directories(nv2a-vk-tex-test PRIVATE ${K} ${V})
add_test(NAME nv2a-vk-tex COMMAND nv2a-vk-tex-test)

# Draws through the executor, read back (-DXBOXRECOMP_NV2A_VK=ON): 77, skipped,
# where there is no Vulkan 1.3 device. The window output's test has the
# performance panel with -DXBOXRECOMP_IMGUI=<Dear ImGui's folder>.
include(${V}/nv2a_vk.cmake)
if(XBOXRECOMP_NV2A_VK)
    add_executable(nv2a-vk-draw-test nv2a_vk_draw_test.c ${K}/nv2a_pb_exec.c
        ${K}/nv2a_vsh_interp.c ${K}/nv2a_combiner.c ${K}/nv2a_flip_hold.c ${K}/nv2a_perf.c
        ${K}/guest_guard.c ${K}/nv2a_capture.c)
    nv2a_vk_add_to(nv2a-vk-draw-test)
    target_include_directories(nv2a-vk-draw-test PRIVATE ${K} ${K}/..)
    target_compile_definitions(nv2a-vk-draw-test PRIVATE NV2A_PERF_NO_SAMPLER)
    if(NOT WIN32)
        target_link_libraries(nv2a-vk-draw-test PRIVATE m pthread dl)
    endif()
    # Each test on its own, from a fresh start, so they run side by side and
    # none depends on what another left: once as it is, once with every
    # pipeline of a state's own made before its draw.
    file(STRINGS nv2a_vk_draw_test.c runs REGEX "RUN\\(test_[a-z0-9_]+\\)")
    string(REGEX MATCHALL "test_[a-z0-9_]+" runs "${runs}")
    list(REMOVE_DUPLICATES runs)
    # The limit only catches a hang. Measured worst on an RTX 3080, four at
    # once: 42 s with the driver's shader cache empty (shader-compile.
    # test_combiners), 36 s for an unexplained stall; 9 s as a rule.
    set(limit 120)
    # Each test keeps its compiled pipelines in a file of its own. The
    # driver's cache does not do: NVIDIA's keeps several files per exe, and a
    # copy started beside 8 others got one without its pipelines (test_combiners
    # 35 s, not 0.6 s).
    set(cache ${CMAKE_CURRENT_BINARY_DIR}/pipelines)
    file(MAKE_DIRECTORY ${cache})
    foreach(t IN LISTS runs)
        add_test(NAME nv2a-vk-draw.${t} COMMAND nv2a-vk-draw-test ${t})
        add_test(NAME nv2a-vk-shader-compile.${t} COMMAND nv2a-vk-draw-test ${t})
        set_tests_properties(nv2a-vk-draw.${t} nv2a-vk-shader-compile.${t} PROPERTIES
            SKIP_RETURN_CODE 77 TIMEOUT ${limit})
        set_tests_properties(nv2a-vk-draw.${t} PROPERTIES
            ENVIRONMENT RECOMP_NV2A_VK_PIPELINE_CACHE=${cache}/draw.${t}.cache)
        set_tests_properties(nv2a-vk-shader-compile.${t} PROPERTIES ENVIRONMENT
            "RECOMP_NV2A_VK_SHADER_COMPILE=sync;RECOMP_NV2A_VK_PIPELINE_CACHE=${cache}/shader-compile.${t}.cache")
    endforeach()
    if(WIN32)                           # opens a window, off the screen
        add_test(NAME nv2a-vk-present COMMAND nv2a-vk-draw-test present)
        set_tests_properties(nv2a-vk-present PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT ${limit})
    endif()
endif()
if(MSVC)
    target_compile_definitions(nv2a-vk-tex-test PRIVATE _CRT_SECURE_NO_WARNINGS)
    if(TARGET nv2a-vk-draw-test)
        target_compile_definitions(nv2a-vk-draw-test PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endif()
