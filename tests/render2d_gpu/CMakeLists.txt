cmake_minimum_required(VERSION 3.22)
project(NovaRender2DGpu LANGUAGES CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "ADR-0021: render2d_gpu requires Emscripten wasm32 (WebGL2); Native Windows Vulkan runner is retired.")
endif()

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D VFX KERNEL SCENE PLATFORM)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib platform/core kernel scene camera/2d rendering/rhi rendering/core rendering/renderer_2d vfx)
    add_subdirectory("${root}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

# Zero-STL DynamicGlyphAtlas + DesktopGlyphRasterizer from engine/ui (no RmlUi dependency).
add_library(nova_render2d_gpu_glyph STATIC
    "${root}/engine/ui/glyph_atlas.cpp"
)
target_include_directories(nova_render2d_gpu_glyph PUBLIC "${root}/engine/ui")
target_link_libraries(nova_render2d_gpu_glyph PUBLIC nova_foundation nova_rhi)
nova_apply_own_target_options(nova_render2d_gpu_glyph)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_render2d_gpu_glyph PRIVATE -ffp-contract=off)
endif()

# Zero-STL VFX2D 2D canvas output adapter (CanvasQuadOutput2D + CanvasTrailOutput2D).
add_library(nova_render2d_gpu_vfx_adapter STATIC
    "${root}/tests/vfx2d/canvas_output_2d.cpp"
)
target_include_directories(nova_render2d_gpu_vfx_adapter PUBLIC "${root}/tests/vfx2d")
target_link_libraries(nova_render2d_gpu_vfx_adapter PUBLIC nova_vfx nova_renderer_2d)
nova_apply_own_target_options(nova_render2d_gpu_vfx_adapter)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_render2d_gpu_vfx_adapter PRIVATE -ffp-contract=off)
endif()

add_executable(render2d_gpu render2d_webgl2_main.cpp)
target_include_directories(render2d_gpu PRIVATE "${SHADER_DIR}/${backend}")
target_link_libraries(render2d_gpu PRIVATE
    nova_renderer_2d
    nova_vfx
    nova_render2d_gpu_vfx_adapter
    nova_render2d_gpu_glyph
    nova_rhi_${backend}
)
nova_apply_own_target_options(render2d_gpu)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(render2d_gpu PRIVATE -ffp-contract=off)
endif()
set_target_properties(render2d_gpu PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(render2d_gpu PRIVATE
    -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/gpu.map"
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaRender2DGpu -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_gpu_start,_gpu_restore,_gpu_image
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1)
set_target_properties(render2d_gpu PROPERTIES SUFFIX ".js")
