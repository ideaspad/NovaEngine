cmake_minimum_required(VERSION 3.22)
project(nova_rhi_gles3_tests LANGUAGES C CXX)

get_filename_component(nova_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${nova_root}")
include("${nova_root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${nova_root}/engine/rendering/rhi" "${CMAKE_CURRENT_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${nova_root}/engine/platform/gles3" "${CMAKE_CURRENT_BINARY_DIR}/gles3")

if(ANDROID)
    add_library(nova_rhi_gles3_android_probe SHARED
        ${CMAKE_CURRENT_LIST_DIR}/android_probe.cpp
    )
    target_link_libraries(nova_rhi_gles3_android_probe PRIVATE nova_rhi_gles3 nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_rhi_gles3_android_probe)
    target_compile_options(nova_rhi_gles3_android_probe PRIVATE -ffp-contract=off)
else()
    add_executable(nova_rhi_gles3_tests
        ${CMAKE_CURRENT_LIST_DIR}/test_gles3_device.cpp
    )
    target_link_libraries(nova_rhi_gles3_tests PRIVATE nova_rhi_gles3 nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_rhi_gles3_tests)
    target_compile_options(nova_rhi_gles3_tests PRIVATE -ffp-contract=off)
    if(MINGW)
        target_link_options(nova_rhi_gles3_tests PRIVATE
            -O2
            -static-libgcc
            -static-libstdc++
            -Wl,--no-insert-timestamp
        )
    endif()
endif()
