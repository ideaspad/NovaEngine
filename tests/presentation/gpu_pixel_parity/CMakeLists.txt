cmake_minimum_required(VERSION 3.22)
set(CMAKE_CXX_LINKER_DEPFILE_SUPPORTED FALSE)
project(NovaGpuPixelParity LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D SCENE)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

set(_saved_source_dir "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_source_dir}")

set(_parity_engine_deps
    "scene:nova_scene"
    "camera/2d:nova_camera_2d"
    "rendering/rhi:nova_rhi"
    "rendering/core:nova_render_core"
    "rendering/renderer_2d:nova_renderer_2d"
)
foreach(_entry ${_parity_engine_deps})
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _sub)
    list(GET _parts 1 _tgt)
    if(NOT TARGET ${_tgt})
        add_subdirectory("${NOVA_REPO_ROOT}/engine/${_sub}" "${CMAKE_CURRENT_BINARY_DIR}/engine/${_sub}" EXCLUDE_FROM_ALL)
    endif()
endforeach()

if(NOT TARGET nova_renderer_2d_geometry)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry"
                     "${CMAKE_CURRENT_BINARY_DIR}/engine/rendering/renderer_2d/geometry" EXCLUDE_FROM_ALL)
endif()

if(NOT TARGET nova_presentation_sprites)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/sprites"
                     "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/sprites" EXCLUDE_FROM_ALL)
endif()

set(NOVA_PARITY_GENERATED_DIR "${CMAKE_BINARY_DIR}/generated" CACHE PATH "Out-of-tree generated shader header directory")

if(EMSCRIPTEN)
    if(NOT TARGET nova_rhi_webgl2)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2"
                         "${CMAKE_CURRENT_BINARY_DIR}/engine/rendering/rhi/backends/webgl2" EXCLUDE_FROM_ALL)
    endif()

    add_executable(nova_gpu_pixel_parity_webgl2
        "${CMAKE_CURRENT_LIST_DIR}/parity_webgl2_main.cpp"
    )
    target_include_directories(nova_gpu_pixel_parity_webgl2 PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
        "${NOVA_PARITY_GENERATED_DIR}"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2"
    )
    target_link_libraries(nova_gpu_pixel_parity_webgl2 PRIVATE
        nova_rhi_webgl2
        nova_presentation_sprites
        nova_renderer_2d_geometry
        nova_renderer_2d
        nova_render_core
        nova_camera_2d
        nova_scene
        nova_rhi
        nova_foundation
    )
    nova_apply_own_target_options(nova_gpu_pixel_parity_webgl2)
    target_compile_options(nova_gpu_pixel_parity_webgl2 PRIVATE -ffp-contract=off)
    target_link_options(nova_gpu_pixel_parity_webgl2 PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaParityWebGL2
        -sINVOKE_RUN=0
        -sEXPORTED_FUNCTIONS=_nova_parity_run_all,_nova_parity_get_scene_count,_nova_parity_get_scene_name,_nova_parity_get_scene_width,_nova_parity_get_scene_height,_nova_parity_get_gpu_ptr,_nova_parity_get_ref_ptr,_nova_parity_get_report_json,_nova_parity_shutdown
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
    set_target_properties(nova_gpu_pixel_parity_webgl2 PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
elseif(WIN32)
    set(NOVA_TARGET "windows" CACHE STRING "" FORCE)
    set(NOVA_BACKEND "D3D12" CACHE STRING "" FORCE)
    if(NOT TARGET nova_rhi_d3d12)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12"
                         "${CMAKE_CURRENT_BINARY_DIR}/engine/rendering/rhi/backends/d3d12" EXCLUDE_FROM_ALL)
    endif()

    add_executable(nova_gpu_pixel_parity_d3d12
        "${CMAKE_CURRENT_LIST_DIR}/parity_d3d12_main.cpp"
    )
    target_include_directories(nova_gpu_pixel_parity_d3d12 PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
        "${NOVA_PARITY_GENERATED_DIR}"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12"
    )
    target_link_libraries(nova_gpu_pixel_parity_d3d12 PRIVATE
        nova_rhi_d3d12
        nova_presentation_sprites
        nova_renderer_2d_geometry
        nova_renderer_2d
        nova_render_core
        nova_camera_2d
        nova_scene
        nova_rhi
        nova_foundation
        d3d12
        dxgi
        user32
    )
    nova_apply_own_target_options(nova_gpu_pixel_parity_d3d12)
    if(MSVC)
        target_compile_definitions(nova_gpu_pixel_parity_d3d12 PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
    set_target_properties(nova_gpu_pixel_parity_d3d12 PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
