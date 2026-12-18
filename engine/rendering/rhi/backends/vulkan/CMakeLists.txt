# Android Vulkan 1.1 baseline and optional 1.3 path with VMA (ADR-0028).
# The parent RHI stays SDK-free.
cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaVulkan LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_BUILD_RHI_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    add_subdirectory(../.. rhi)
endif()
if(NOT ANDROID)
    message(FATAL_ERROR "nova_rhi_vulkan targets Android Native Vulkan (ADR-0026)")
endif()
find_path(NOVA_VMA_INCLUDE vk_mem_alloc.h REQUIRED)
add_library(nova_rhi_vulkan STATIC vulkan_device.cpp vma.cpp)
# The Android loader stubs at the app's minimum API lack direct 1.2/1.3
# exports. VMA must use the very same instance and device dispatch as the RHI.
target_compile_definitions(nova_rhi_vulkan PRIVATE VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
target_include_directories(nova_rhi_vulkan SYSTEM PRIVATE "${NOVA_VMA_INCLUDE}")
target_include_directories(nova_rhi_vulkan PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# The enhanced path needs modern headers even for a Vulkan 1.1 runtime.
find_package(Vulkan 1.3 QUIET)
if(TARGET Vulkan::Vulkan)
    target_link_libraries(nova_rhi_vulkan PUBLIC nova_rhi PRIVATE Vulkan::Vulkan android)
else()
    target_link_libraries(nova_rhi_vulkan PUBLIC nova_rhi PRIVATE vulkan android)
endif()
nova_apply_own_target_options(nova_rhi_vulkan)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    add_executable(nova_vulkan_requirements test_vulkan_requirements.cpp)
    nova_apply_own_target_options(nova_vulkan_requirements)
    # Static archives can hide missing Android loader symbols. Link every
    # backend object into this standalone check even if main uses no driver.
    target_link_libraries(nova_vulkan_requirements PRIVATE
        "-Wl,--no-gc-sections" "-Wl,--whole-archive" nova_rhi_vulkan "-Wl,--no-whole-archive")
endif()
