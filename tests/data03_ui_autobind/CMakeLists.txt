cmake_minimum_required(VERSION 3.22)
project(NovaData03UiAutobind LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
foreach(component FOUNDATION CAMERA_2D INPUT RHI RENDER_CORE RENDERER_2D UI KERNEL SCENE PLATFORM REFLECTION)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "NovaData03UiAutobind requires Emscripten wasm32 (WebGL2)")
endif()

option(NOVA_DATA03_BUILD_GPU "Build WebGL2 hardware GPU DATA-03 UI autobind suite" OFF)
set(NOVA_DATA03_GENERATED_DIR "" CACHE PATH "Directory containing generated das_bindings.hpp and engine_c_api.h")
set(NOVA_DATA03_SHADER_DIR "" CACHE PATH "Directory containing compiled webgl2 ui_mesh_shaders.hpp")

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection" engine/reflection EXCLUDE_FROM_ALL)

# Stage 1: Single-source-of-truth ClassDB schema emitter for tools/binding_generator/.
add_executable(nova_data03_schema_tool
    ${CMAKE_CURRENT_LIST_DIR}/data03_schema_tool.cpp
)
target_include_directories(nova_data03_schema_tool PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(nova_data03_schema_tool PRIVATE
    nova_reflection
    nova_foundation
)
nova_apply_own_target_options(nova_data03_schema_tool)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_data03_schema_tool PRIVATE -ffp-contract=off)
endif()

target_link_options(nova_data03_schema_tool PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=33554432
    -sSTACK_OVERFLOW_CHECK=2
)
set_target_properties(nova_data03_schema_tool PROPERTIES SUFFIX ".js")

if(NOVA_DATA03_BUILD_GPU)
    if(NOT NOVA_DATA03_GENERATED_DIR OR NOT EXISTS "${NOVA_DATA03_GENERATED_DIR}/das_bindings.hpp")
        message(FATAL_ERROR "NOVA_DATA03_GENERATED_DIR must contain generated das_bindings.hpp: '${NOVA_DATA03_GENERATED_DIR}'")
    endif()
    if(NOT NOVA_DATA03_SHADER_DIR)
        message(FATAL_ERROR "NOVA_DATA03_SHADER_DIR must point to compiled offline shaders directory")
    endif()

    set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH
        "Locked RmlUi 6.1 source directory (pass -DRMLUI_SOURCE_DIR=... or set RMLUI_SOURCE_DIR)")
    if(NOT RMLUI_SOURCE_DIR AND NOT "$ENV{RMLUI_SOURCE_DIR}" STREQUAL "")
        set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}")
    endif()
    if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "RMLUI_SOURCE_DIR must point to a valid locked RmlUi 6.1 checkout: '${RMLUI_SOURCE_DIR}'")
    endif()

    foreach(lib platform/core kernel scene camera/2d rendering/rhi rendering/core rendering/renderer_2d ui)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
    endforeach()

    set(NOVA_DATA03_BACKEND webgl2)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/${NOVA_DATA03_BACKEND}" backend EXCLUDE_FROM_ALL)

    add_executable(data03_ui_autobind_gpu
        ${CMAKE_CURRENT_LIST_DIR}/data03_${NOVA_DATA03_BACKEND}_main.cpp
    )
    target_include_directories(data03_ui_autobind_gpu PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${NOVA_DATA03_GENERATED_DIR}
        ${NOVA_DATA03_SHADER_DIR}/${NOVA_DATA03_BACKEND}
    )
    target_link_libraries(data03_ui_autobind_gpu PRIVATE
        nova_ui
        nova_renderer_2d
        nova_rhi_${NOVA_DATA03_BACKEND}
        nova_foundation
    )
    nova_apply_own_target_options(data03_ui_autobind_gpu)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(data03_ui_autobind_gpu PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(data03_ui_autobind_gpu PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    target_link_options(data03_ui_autobind_gpu PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/data03_ui_autobind_gpu.map")

    target_link_options(data03_ui_autobind_gpu PRIVATE
        --no-entry
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaData03Gpu
        -sINVOKE_RUN=0
        -sEXPORTED_FUNCTIONS=_data03_run,_data03_report_ptr,_data03_report_len
        -sMIN_WEBGL_VERSION=2
        -sMAX_WEBGL_VERSION=2
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=67108864
        -sSTACK_OVERFLOW_CHECK=2
        -sENVIRONMENT=web
        -sEXIT_RUNTIME=0
        -sASSERTIONS=1
    )
    set_target_properties(data03_ui_autobind_gpu PROPERTIES SUFFIX ".js")
endif()
