cmake_minimum_required(VERSION 3.22)
project(NovaWire05ShaderPrewarm LANGUAGES CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
foreach(component FOUNDATION RHI SHADER)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${root}/engine/rendering/rhi" "engine/rendering/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/rendering/shader" "engine/rendering/shader" EXCLUDE_FROM_ALL)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "wire05_shader_prewarm requires Emscripten wasm32 (WebGL2)")
endif()
set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

add_executable(wire05_shader_prewarm
    wire05_${backend}_main.cpp
    "${root}/engine/rendering/core/pipeline_cache.cpp"
)
target_include_directories(wire05_shader_prewarm PRIVATE
    "${PACKED_DIR}/${backend}"
    "${root}/engine/rendering"
)
target_link_libraries(wire05_shader_prewarm PRIVATE
    nova_shader_runtime
    nova_rhi_${backend}
)
nova_apply_own_target_options(wire05_shader_prewarm)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(wire05_shader_prewarm PRIVATE -ffp-contract=off)
endif()
set_target_properties(wire05_shader_prewarm PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(wire05_shader_prewarm PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/gpu.map")

target_link_options(wire05_shader_prewarm PRIVATE
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaWire05ShaderPrewarm -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_wire05_run,_wire05_image
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1)
set_target_properties(wire05_shader_prewarm PROPERTIES SUFFIX ".js")
