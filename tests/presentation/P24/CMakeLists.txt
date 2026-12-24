cmake_minimum_required(VERSION 3.22)
project(NovaP24EnhancedTests LANGUAGES C CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

option(NOVA_STRICT_WARNINGS "Treat warnings as errors on Nova targets" ON)
option(NOVA_ENABLE_SPINE "Enable Spine private bridge for P24 enhanced assembly test" ON)

foreach(_mod FOUNDATION PLATFORM KERNEL SCENE CAMERA_2D RHI RENDER_CORE RENDERER_2D VFX VFX_DATA)
    set(NOVA_BUILD_${_mod}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}")

add_subdirectory("${NOVA_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/kernel" "${CMAKE_BINARY_DIR}/kernel" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scene" "${CMAKE_BINARY_DIR}/scene" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/camera2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi/compute" "${CMAKE_BINARY_DIR}/rhi_compute" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/core" "${CMAKE_BINARY_DIR}/render_core" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/renderer_2d" "${CMAKE_BINARY_DIR}/renderer2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/runtime_2d/presentation/time" "${CMAKE_BINARY_DIR}/pres_time" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/runtime_2d/presentation/contract" "${CMAKE_BINARY_DIR}/pres_contract" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/runtime_2d/presentation/assembly" "${CMAKE_BINARY_DIR}/pres_assembly" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/extension/spine" "${CMAKE_BINARY_DIR}/ext_spine" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/bridges/spine_2d" "${CMAKE_BINARY_DIR}/spine_2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx/compute" "${CMAKE_BINARY_DIR}/vfx_compute" EXCLUDE_FROM_ALL)

add_executable(nova_p24_enhanced_assembly_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p24_cpp_assembly.cpp"
    "${NOVA_ROOT}/engine/runtime_2d/vfx_canvas_output.cpp"
    "${NOVA_ROOT}/engine/vfx/particle_buffer.cpp"
    "${NOVA_ROOT}/engine/vfx/emitter.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_system.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_cpu_runtime.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_plan.cpp"
    "${NOVA_ROOT}/engine/vfx/data/nef1_reader.cpp"
)
target_compile_definitions(nova_p24_enhanced_assembly_tests PRIVATE
    NOVA_VFX_SEPARATE_DATA_LOADER_TU=1
)
target_include_directories(nova_p24_enhanced_assembly_tests PRIVATE
    "${NOVA_ROOT}/engine/runtime_2d"
    "${NOVA_ROOT}/engine/vfx"
    "${NOVA_ROOT}/engine/vfx/data"
)
target_link_libraries(nova_p24_enhanced_assembly_tests PRIVATE
    nova_presentation_assembly
    nova_presentation_contract
    nova_vfx_compute
    nova_rhi_compute
    nova_spine_2d_bridge
    nova_presentation_time
    nova_renderer_2d
    nova_camera_2d
    nova_render_core
    nova_rhi
    nova_scene
    nova_foundation
)
nova_apply_own_target_options(nova_p24_enhanced_assembly_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p24_enhanced_assembly_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p24_enhanced_assembly_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

option(NOVA_P24_EMIT_LINK_MAP "Emit linker map file for Shipping/Spine=OFF zero-symbol audit" OFF)
if(NOVA_P24_EMIT_LINK_MAP AND MSVC)
    target_link_options(nova_p24_enhanced_assembly_tests PRIVATE
        "/MAP:${CMAKE_BINARY_DIR}/bin/nova_p24_enhanced_assembly_tests.map"
    )
endif()

option(NOVA_BUILD_P24_D3D12_HW "Build live Windows D3D12 Compute->Draw hardware verification test" OFF)
if(NOVA_BUILD_P24_D3D12_HW)
    set(NOVA_TARGET "windows" CACHE STRING "" FORCE)
    set(NOVA_BACKEND "D3D12" CACHE STRING "" FORCE)
    add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi/backends/d3d12" "${CMAKE_BINARY_DIR}/d3d12_build" EXCLUDE_FROM_ALL)

    add_executable(nova_p24_d3d12_compute_draw_tests
        "${CMAKE_CURRENT_LIST_DIR}/test_p24_d3d12_compute_draw.cpp"
        "${NOVA_ROOT}/engine/runtime_2d/vfx_canvas_output.cpp"
        "${NOVA_ROOT}/engine/vfx/particle_buffer.cpp"
        "${NOVA_ROOT}/engine/vfx/emitter.cpp"
        "${NOVA_ROOT}/engine/vfx/vfx_system.cpp"
        "${NOVA_ROOT}/engine/vfx/vfx_cpu_runtime.cpp"
        "${NOVA_ROOT}/engine/vfx/vfx_plan.cpp"
        "${NOVA_ROOT}/engine/vfx/data/nef1_reader.cpp"
    )
    target_compile_definitions(nova_p24_d3d12_compute_draw_tests PRIVATE
        NOVA_VFX_SEPARATE_DATA_LOADER_TU=1
    )
    target_include_directories(nova_p24_d3d12_compute_draw_tests PRIVATE
        "${NOVA_ROOT}/engine/runtime_2d"
        "${NOVA_ROOT}/engine/vfx"
        "${NOVA_ROOT}/engine/vfx/data"
        "${NOVA_ROOT}/engine/rendering/rhi/backends/d3d12"
    )
    target_link_libraries(nova_p24_d3d12_compute_draw_tests PRIVATE
        nova_presentation_assembly
        nova_presentation_contract
        nova_vfx_compute
        nova_rhi_compute
        nova_rhi_d3d12
        nova_presentation_time
        nova_renderer_2d
        nova_camera_2d
        nova_render_core
        nova_rhi
        nova_scene
        nova_foundation
        d3d12
        dxgi
        user32
    )
    nova_apply_own_target_options(nova_p24_d3d12_compute_draw_tests)
    set_target_properties(nova_p24_d3d12_compute_draw_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
