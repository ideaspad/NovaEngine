cmake_minimum_required(VERSION 3.22)
project(NovaVulkanAndroidTests LANGUAGES C CXX)

get_filename_component(nova_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${nova_root}")
include("${nova_root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${nova_root}/engine/rendering/rhi" "${CMAKE_CURRENT_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
if(ANDROID)
    add_subdirectory("${nova_root}/engine/rendering/rhi/backends/vulkan" "${CMAKE_CURRENT_BINARY_DIR}/rhi_vulkan")
endif()
add_subdirectory("${nova_root}/engine/platform/vulkan_android" "${CMAKE_CURRENT_BINARY_DIR}/vulkan_android")

if(ANDROID)
    option(NOVA_BUILD_ANDROID_DEVICE_PROBES "Build live Android device CLI probes" OFF)
    add_library(nova_vulkan_android_probe SHARED
        ${CMAKE_CURRENT_LIST_DIR}/android_vk_probe.cpp
    )
    target_link_libraries(nova_vulkan_android_probe PRIVATE nova_vulkan_android nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_vulkan_android_probe)
    target_compile_options(nova_vulkan_android_probe PRIVATE -ffp-contract=off)

    if(NOVA_BUILD_ANDROID_DEVICE_PROBES)
        add_executable(nova_vk_compute_device_probe
            ${CMAKE_CURRENT_LIST_DIR}/android_vk_compute_device_probe.cpp
        )
        target_link_libraries(nova_vk_compute_device_probe PRIVATE nova_rhi_vulkan nova_rhi nova_foundation vulkan)
        nova_apply_own_target_options(nova_vk_compute_device_probe)
        target_compile_options(nova_vk_compute_device_probe PRIVATE -ffp-contract=off)

        add_executable(nova_gles3_device_probe
            ${CMAKE_CURRENT_LIST_DIR}/android_gles3_device_probe.cpp
        )
        target_link_libraries(nova_gles3_device_probe PRIVATE EGL GLESv3)
        nova_apply_own_target_options(nova_gles3_device_probe)
        target_compile_options(nova_gles3_device_probe PRIVATE -ffp-contract=off)
    endif()
else()
    add_executable(nova_vulkan_android_tests
        ${CMAKE_CURRENT_LIST_DIR}/test_vulkan_android.cpp
    )
    target_link_libraries(nova_vulkan_android_tests PRIVATE nova_vulkan_android nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_vulkan_android_tests)
    if(NOT MSVC)
        target_compile_options(nova_vulkan_android_tests PRIVATE -ffp-contract=off)
    endif()
    if(MINGW)
        target_link_options(nova_vulkan_android_tests PRIVATE
            -O2
            -static-libgcc
            -static-libstdc++
            -Wl,--no-insert-timestamp
        )
    endif()
endif()
