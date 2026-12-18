cmake_minimum_required(VERSION 3.22)
project(NovaBud02MemoryAttribution LANGUAGES C CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
foreach(component FOUNDATION PLATFORM KERNEL SCENE CAMERA_2D RHI RENDER_CORE RENDERER_2D ASSET DIAGNOSTICS UI)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "bud02_memory_attribution requires Emscripten wasm32 (WebGL2)")
endif()

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib
    platform/core
    kernel
    scene
    camera/2d
    rendering/rhi
    rendering/core
    rendering/renderer_2d
    asset
    diagnostics
    ui
)
    add_subdirectory("${root}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

set(backend webgl2)
add_subdirectory("${root}/engine/rendering/rhi/backends/${backend}" backend EXCLUDE_FROM_ALL)

add_executable(bud02_memory_attribution bud02_${backend}_main.cpp)
target_include_directories(bud02_memory_attribution PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${root}/engine/runtime_2d/shaders/generated/${backend}"
)
target_link_libraries(bud02_memory_attribution PRIVATE
    nova_foundation
    nova_scene
    nova_asset_hydration
    nova_asset
    nova_diagnostics
    nova_renderer_2d
    nova_ui
    nova_rhi_${backend}
)
nova_apply_own_target_options(bud02_memory_attribution)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(bud02_memory_attribution PRIVATE -ffp-contract=off)
endif()
set_target_properties(bud02_memory_attribution PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
target_link_options(bud02_memory_attribution PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/bud02.map")

target_link_options(bud02_memory_attribution PRIVATE
    --no-entry
    -sMODULARIZE=1
    -sEXPORT_NAME=createNovaBud02MemoryAttribution
    -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_bud02_run,_bud02_image,_bud02_json_ptr,_bud02_json_len
    -sEXPORTED_RUNTIME_METHODS=HEAPU8,UTF8ToString
    -sMIN_WEBGL_VERSION=2
    -sMAX_WEBGL_VERSION=2
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=67108864
    -sMAXIMUM_MEMORY=268435456
    -sSTACK_SIZE=2097152
    -sENVIRONMENT=web
    -sEXIT_RUNTIME=0
    -sASSERTIONS=1
)
set_target_properties(bud02_memory_attribution PROPERTIES SUFFIX ".js")
