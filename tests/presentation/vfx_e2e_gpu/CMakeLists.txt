cmake_minimum_required(VERSION 3.22)
project(NovaVfxE2EGpuTests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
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

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

set(_saved_source_dir "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_source_dir}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" "${CMAKE_BINARY_DIR}/kernel" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" "${CMAKE_BINARY_DIR}/scene" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/compute" "${CMAKE_BINARY_DIR}/rhi_compute" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" "${CMAKE_BINARY_DIR}/render_core" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/camera2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" "${CMAKE_BINARY_DIR}/renderer2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry" "${CMAKE_BINARY_DIR}/renderer2d_geometry" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/vfx" "${CMAKE_BINARY_DIR}/vfx" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/vfx/analytic" "${CMAKE_BINARY_DIR}/vfx_analytic" EXCLUDE_FROM_ALL)
if(MSVC)
    # engine/vfx/analytic/analytic_birth_page.hpp uses alignas(64) on AnalyticLogicalSlot (triggers MSVC C4324 under /W4 /WX).
    target_compile_options(nova_vfx_analytic PRIVATE /wd4324)
endif()

if(NOT EMSCRIPTEN)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/vfx/compute" "${CMAKE_BINARY_DIR}/vfx_compute" EXCLUDE_FROM_ALL)

    set(NOVA_TARGET "windows" CACHE STRING "" FORCE)
    set(NOVA_BACKEND "D3D12" CACHE STRING "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12" "${CMAKE_BINARY_DIR}/rhi_d3d12" EXCLUDE_FROM_ALL)

    add_executable(nova_vfx_d3d12_e2e
        "${CMAKE_CURRENT_LIST_DIR}/vfx_d3d12_e2e.cpp"
        "${NOVA_REPO_ROOT}/engine/vfx/data/nef1_compiler.cpp"
    )
    target_include_directories(nova_vfx_d3d12_e2e PRIVATE
        "${NOVA_REPO_ROOT}/engine/rendering"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/tests"
        "${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry"
        "${NOVA_REPO_ROOT}/engine/vfx"
        "${NOVA_REPO_ROOT}/engine/vfx/data"
        "${NOVA_REPO_ROOT}/engine/vfx/analytic"
        "${NOVA_REPO_ROOT}/engine/vfx/compute"
    )
    target_link_libraries(nova_vfx_d3d12_e2e PRIVATE
        nova_vfx_analytic
        nova_vfx_compute
        nova_vfx
        nova_renderer_2d_geometry
        nova_renderer_2d
        nova_camera_2d
        nova_render_core
        nova_rhi_d3d12
        nova_rhi_compute
        nova_rhi
        nova_foundation
        d3d12
        dxgi
        user32
    )
    nova_apply_own_target_options(nova_vfx_d3d12_e2e)
    set_target_properties(nova_vfx_d3d12_e2e PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
else()
    set(NOVA_VFX_E2E_SHADER_INCLUDE_DIR "" CACHE PATH "Out-of-tree generated WebGL2 analytic shader header directory")
    if(NOT NOVA_VFX_E2E_SHADER_INCLUDE_DIR)
        message(FATAL_ERROR "NOVA_VFX_E2E_SHADER_INCLUDE_DIR must point to generated vfx_analytic_webgl2_shaders.hpp")
    endif()

    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2" "${CMAKE_BINARY_DIR}/rhi_webgl2" EXCLUDE_FROM_ALL)

    add_executable(nova_vfx_webgl2_e2e
        "${CMAKE_CURRENT_LIST_DIR}/vfx_webgl2_e2e.cpp"
    )
    target_include_directories(nova_vfx_webgl2_e2e PRIVATE
        "${NOVA_VFX_E2E_SHADER_INCLUDE_DIR}"
        "${NOVA_REPO_ROOT}/engine/rendering"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2"
        "${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry"
        "${NOVA_REPO_ROOT}/engine/vfx"
        "${NOVA_REPO_ROOT}/engine/vfx/data"
        "${NOVA_REPO_ROOT}/engine/vfx/analytic"
    )
    target_link_libraries(nova_vfx_webgl2_e2e PRIVATE
        nova_vfx_analytic
        nova_vfx
        nova_renderer_2d_geometry
        nova_renderer_2d
        nova_camera_2d
        nova_render_core
        nova_rhi_webgl2
        nova_rhi
        nova_foundation
    )
    nova_apply_own_target_options(nova_vfx_webgl2_e2e)
    target_compile_options(nova_vfx_webgl2_e2e PRIVATE -ffp-contract=off)
    target_link_options(nova_vfx_webgl2_e2e PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaVfxWebGL2
        -sINVOKE_RUN=0
        -sEXPORTED_FUNCTIONS=_nova_vfx_webgl2_run,_nova_vfx_webgl2_get_png_ptr,_nova_vfx_webgl2_get_png_size
        -sEXPORTED_RUNTIME_METHODS=UTF8ToString,HEAPU8
        -sMIN_WEBGL_VERSION=2
        -sMAX_WEBGL_VERSION=2
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=524288
        -sENVIRONMENT=web
        -sEXIT_RUNTIME=0
        -sASSERTIONS=1
        -sFORCE_FILESYSTEM=0
    )
    set_target_properties(nova_vfx_webgl2_e2e PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
endif()
