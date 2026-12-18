cmake_minimum_required(VERSION 3.22)

add_library(nova_vulkan_android STATIC
    ${CMAKE_CURRENT_LIST_DIR}/android_vulkan_surface.cpp
)
target_include_directories(nova_vulkan_android PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_vulkan_android PUBLIC nova_rhi nova_foundation)
if(ANDROID AND TARGET nova_rhi_vulkan)
    target_compile_definitions(nova_vulkan_android PUBLIC NOVA_ANDROID_VULKAN_DRIVER=1)
    target_link_libraries(nova_vulkan_android PUBLIC nova_rhi_vulkan PRIVATE android)
endif()
nova_apply_own_target_options(nova_vulkan_android)
if(NOT MSVC)
    target_compile_options(nova_vulkan_android PRIVATE -ffp-contract=off)
endif()
