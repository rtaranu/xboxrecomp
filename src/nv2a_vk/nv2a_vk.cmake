# The Vulkan rasteriser (nv2a_vk.h) as part of another target: it calls the
# executor and the executor calls it, so it is not a library of its own.
#   XBOXRECOMP_NV2A_VK          build it (then RECOMP_NV2A_VK=1 turns it on)
#   XBOXRECOMP_VULKAN_INCLUDE   folder with vulkan/vulkan_core.h
#   XBOXRECOMP_IMGUI            on Windows, the performance panel and the menu too:
#                               Dear ImGui's folder (1.92 or later). It is C++, so
#                               the project that links the toolkit enables that too.
option(XBOXRECOMP_NV2A_VK "Build the Vulkan rasteriser for the pushbuffer executor" OFF)
set(NV2A_VK_DIR "${CMAKE_CURRENT_LIST_DIR}")
if(XBOXRECOMP_NV2A_VK)
    set(XBOXRECOMP_IMGUI "" CACHE PATH "Dear ImGui's folder, for the panel and the menu")
    find_path(XBOXRECOMP_VULKAN_INCLUDE vulkan/vulkan_core.h
        PATHS "$ENV{VULKAN_SDK}/Include" "$ENV{VULKAN_SDK}/include")
    if(NOT XBOXRECOMP_VULKAN_INCLUDE)
        message(FATAL_ERROR "XBOXRECOMP_NV2A_VK: set XBOXRECOMP_VULKAN_INCLUDE to the "
                            "folder that holds vulkan/vulkan_core.h (Vulkan-Headers)")
    endif()
    if(WIN32 AND XBOXRECOMP_IMGUI)
        enable_language(CXX)
    endif()
endif()

function(nv2a_vk_add_to target)
    target_sources(${target} PRIVATE
        ${NV2A_VK_DIR}/nv2a_vk.c ${NV2A_VK_DIR}/nv2a_vk_api.c ${NV2A_VK_DIR}/nv2a_vk_tex.c
        ${NV2A_VK_DIR}/nv2a_vk_vtx.c ${NV2A_VK_DIR}/nv2a_vk_present.c
        ${NV2A_VK_DIR}/nv2a_vk_settings.c ${NV2A_VK_DIR}/nv2a_vk_pipeline_cache.c)
    target_include_directories(${target} PRIVATE
        ${NV2A_VK_DIR} ${XBOXRECOMP_VULKAN_INCLUDE})
    target_compile_definitions(${target} PRIVATE XBOXRECOMP_NV2A_VK)
    if(WIN32 AND XBOXRECOMP_IMGUI)
        target_sources(${target} PRIVATE ${NV2A_VK_DIR}/nv2a_vk_panel.cpp
            ${NV2A_VK_DIR}/nv2a_vk_menu.cpp ${NV2A_VK_DIR}/nv2a_vk_audio.cpp
            ${NV2A_VK_DIR}/nv2a_vk_rumble.cpp
            ${XBOXRECOMP_IMGUI}/imgui.cpp ${XBOXRECOMP_IMGUI}/imgui_draw.cpp
            ${XBOXRECOMP_IMGUI}/imgui_tables.cpp ${XBOXRECOMP_IMGUI}/imgui_widgets.cpp
            ${XBOXRECOMP_IMGUI}/backends/imgui_impl_vulkan.cpp)
        target_include_directories(${target} PRIVATE ${XBOXRECOMP_IMGUI})
        target_compile_definitions(${target} PRIVATE XBOXRECOMP_IMGUI
            IMGUI_IMPL_VULKAN_NO_PROTOTYPES)
        set_target_properties(${target} PROPERTIES CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON)
    endif()
endfunction()
