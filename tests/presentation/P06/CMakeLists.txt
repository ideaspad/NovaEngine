cmake_minimum_required(VERSION 3.22)
project(nova_p06_rhi_graph_tests LANGUAGES C CXX)

get_filename_component(nova_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${nova_root}")
include("${nova_root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${nova_root}/engine/rendering/rhi" "${CMAKE_CURRENT_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${nova_root}/engine/rendering/core" "${CMAKE_CURRENT_BINARY_DIR}/render_core" EXCLUDE_FROM_ALL)

# Compile GLES3 device in host mock contract mode with compiler-portable flags.
add_library(nova_p06_gles3 STATIC
    "${nova_root}/engine/platform/gles3/gles3_device.cpp"
)
target_include_directories(nova_p06_gles3 PUBLIC "${nova_root}/engine/platform/gles3")
target_link_libraries(nova_p06_gles3 PUBLIC nova_rhi nova_foundation)
nova_apply_own_target_options(nova_p06_gles3)
if(NOT MSVC)
    target_compile_options(nova_p06_gles3 PRIVATE -ffp-contract=off)
endif()

add_executable(nova_p06_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p06_rhi_graph.cpp"
)
target_include_directories(nova_p06_tests PRIVATE
    "${nova_root}/engine/rendering/rhi"
    "${nova_root}/engine/rendering"
    "${nova_root}/engine/platform/gles3"
)
target_link_libraries(nova_p06_tests PRIVATE
    nova_render_core
    nova_p06_gles3
    nova_rhi
    nova_foundation
)
nova_apply_own_target_options(nova_p06_tests)
if(NOT MSVC)
    target_compile_options(nova_p06_tests PRIVATE -ffp-contract=off)
endif()
