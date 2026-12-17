cmake_minimum_required(VERSION 3.22)
project(NovaProbe08Gpu LANGUAGES C CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
foreach(component FOUNDATION CAMERA_2D INPUT RHI RENDER_CORE RENDERER_2D UI KERNEL SCENE PLATFORM DIAGNOSTICS AI_PROBE EXTENSION SCRIPTING REFLECTION)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib platform/core kernel scene camera/2d input extension reflection scripting diagnostics ai_probe rendering/rhi rendering/core rendering/renderer_2d ui)
    add_subdirectory("${root}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "probe08_gpu requires Emscripten wasm32 (WebGL2)")
endif()
set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

add_executable(probe08_gpu probe08_${backend}_main.cpp)
target_include_directories(probe08_gpu PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${SHADER_DIR}/${backend}"
)
target_link_libraries(probe08_gpu PRIVATE
    nova_ai_probe
    nova_ui
    nova_renderer_2d
    nova_rhi_${backend}
)
nova_apply_own_target_options(probe08_gpu)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(probe08_gpu PRIVATE -ffp-contract=off)
endif()
set_target_properties(probe08_gpu PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(probe08_gpu PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/probe08_gpu.map")

target_link_options(probe08_gpu PRIVATE
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaProbe08Gpu -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_probe08_run,_probe08_report_ptr,_probe08_report_len
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=67108864 -sSTACK_SIZE=2097152
    -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1)
set_target_properties(probe08_gpu PROPERTIES SUFFIX ".js")
