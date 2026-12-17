cmake_minimum_required(VERSION 3.22)
project(NovaCheck01BatcherGpu LANGUAGES CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "ADR-0021: check01_batcher_gpu requires Emscripten wasm32 (WebGL2); Native Windows Vulkan runner is retired.")
endif()

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D KERNEL SCENE PLATFORM)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib platform/core kernel scene camera/2d rendering/rhi rendering/core rendering/renderer_2d)
    add_subdirectory("${root}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

add_executable(check01_batcher_gpu check01_webgl2_main.cpp)
target_include_directories(check01_batcher_gpu PRIVATE "${SHADER_DIR}/${backend}")
target_link_libraries(check01_batcher_gpu PRIVATE
    nova_renderer_2d
    nova_rhi_${backend}
)
nova_apply_own_target_options(check01_batcher_gpu)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(check01_batcher_gpu PRIVATE -ffp-contract=off)
endif()
set_target_properties(check01_batcher_gpu PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(check01_batcher_gpu PRIVATE
    -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/gpu.map"
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaCheck01BatcherGpu -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_check01_start,_check01_restore,_check01_image
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1)
set_target_properties(check01_batcher_gpu PROPERTIES SUFFIX ".js")
