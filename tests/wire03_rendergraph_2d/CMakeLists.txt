cmake_minimum_required(VERSION 3.22)
project(NovaWire03RenderGraph2D LANGUAGES C CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D KERNEL SCENE PLATFORM UI)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib platform/core kernel scene camera/2d rendering/rhi rendering/core rendering/renderer_2d ui)
    add_subdirectory("${root}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "wire03_rendergraph_2d requires Emscripten wasm32 (WebGL2)")
endif()
set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

add_executable(wire03_rendergraph_2d wire03_${backend}_main.cpp)
target_include_directories(wire03_rendergraph_2d PRIVATE "${SHADER_DIR}/${backend}")
target_link_libraries(wire03_rendergraph_2d PRIVATE
    nova_render_core
    nova_renderer_2d
    nova_ui
    nova_rhi_${backend}
)
nova_apply_own_target_options(wire03_rendergraph_2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(wire03_rendergraph_2d PRIVATE -ffp-contract=off)
endif()
set_target_properties(wire03_rendergraph_2d PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(wire03_rendergraph_2d PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/gpu.map")

target_link_options(wire03_rendergraph_2d PRIVATE
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaWire03RenderGraph2D -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_wire03_run,_wire03_image
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1)
set_target_properties(wire03_rendergraph_2d PROPERTIES SUFFIX ".js")
