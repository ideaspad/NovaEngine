cmake_minimum_required(VERSION 3.22)
project(NovaP19VfxComputeTests LANGUAGES CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_DATA_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}")

add_subdirectory("${NOVA_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/kernel" "${CMAKE_BINARY_DIR}/kernel" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scene" "${CMAKE_BINARY_DIR}/scene" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi/compute" "${CMAKE_BINARY_DIR}/rhi_compute" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/core" "${CMAKE_BINARY_DIR}/render_core" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/camera2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/renderer_2d" "${CMAKE_BINARY_DIR}/renderer2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/renderer_2d/geometry" "${CMAKE_BINARY_DIR}/renderer2d_geometry" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx/compute" "${CMAKE_BINARY_DIR}/vfx_compute" EXCLUDE_FROM_ALL)

add_executable(nova_p19_vfx_compute_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p19_vfx_compute.cpp"
)
target_link_libraries(nova_p19_vfx_compute_tests PRIVATE nova_vfx_compute)
nova_apply_own_target_options(nova_p19_vfx_compute_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p19_vfx_compute_tests PRIVATE -ffp-contract=off)
endif()

add_executable(nova_p19_integration_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p19_integration.cpp"
    "${NOVA_ROOT}/engine/runtime_2d/vfx_canvas_output.cpp"
    "${NOVA_ROOT}/engine/vfx/particle_buffer.cpp"
    "${NOVA_ROOT}/engine/vfx/emitter.cpp"
    "${NOVA_ROOT}/engine/vfx/data/nef1_reader.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_plan.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_cpu_runtime.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_system.cpp"
)
target_compile_definitions(nova_p19_integration_tests PRIVATE NOVA_VFX_SEPARATE_DATA_LOADER_TU=1)
target_include_directories(nova_p19_integration_tests PRIVATE
    "${NOVA_ROOT}/engine/runtime_2d"
    "${NOVA_ROOT}/engine/vfx"
    "${NOVA_ROOT}/engine/vfx/data"
)
target_link_libraries(nova_p19_integration_tests PRIVATE
    nova_vfx_compute
    nova_rhi_compute
    nova_renderer_2d_geometry
    nova_renderer_2d
    nova_camera_2d
    nova_render_core
    nova_rhi
    nova_foundation
)
nova_apply_own_target_options(nova_p19_integration_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p19_integration_tests PRIVATE -ffp-contract=off)
endif()

if(EMSCRIPTEN)
    foreach(target nova_p19_vfx_compute_tests nova_p19_integration_tests)
        target_link_options(${target} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_SIZE=262144
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    endforeach()
endif()
