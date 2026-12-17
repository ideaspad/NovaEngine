cmake_minimum_required(VERSION 3.22)
project(NovaE2eScriptUi LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_REFLECTION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_LOCALIZATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH
    "Locked RmlUi 6.1 source directory (pass -DRMLUI_SOURCE_DIR=... or set RMLUI_SOURCE_DIR)")
if(NOT RMLUI_SOURCE_DIR AND NOT "$ENV{RMLUI_SOURCE_DIR}" STREQUAL "")
    set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}")
endif()
if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "RMLUI_SOURCE_DIR must point to a valid locked RmlUi 6.1 checkout containing CMakeLists.txt "
        "(pass -DRMLUI_SOURCE_DIR=<path> or set the RMLUI_SOURCE_DIR environment variable; got '${RMLUI_SOURCE_DIR}')")
endif()
set(NOVA_E2E_DAS_BRIDGE_OBJ "" CACHE FILEPATH "Pre-compiled isolated dascript_reload.cpp object")
set(NOVA_E2E_DAS_FULL_LIB "" CACHE FILEPATH "Locked libnova_das_full.a")
set(NOVA_E2E_DAS_URIPARSER_LIB "" CACHE FILEPATH "Locked libnova_das_uriparser.a")

if(NOT EXISTS "${NOVA_E2E_DAS_BRIDGE_OBJ}")
    message(FATAL_ERROR "NOVA_E2E_DAS_BRIDGE_OBJ must exist: ${NOVA_E2E_DAS_BRIDGE_OBJ}")
endif()
if(NOT EXISTS "${NOVA_E2E_DAS_FULL_LIB}")
    message(FATAL_ERROR "NOVA_E2E_DAS_FULL_LIB must exist: ${NOVA_E2E_DAS_FULL_LIB}")
endif()
if(NOT EXISTS "${NOVA_E2E_DAS_URIPARSER_LIB}")
    message(FATAL_ERROR "NOVA_E2E_DAS_URIPARSER_LIB must exist: ${NOVA_E2E_DAS_URIPARSER_LIB}")
endif()

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection" reflection EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/localization" localization EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scripting/reload" script_reload EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" ui EXCLUDE_FROM_ALL)

# Isolated TU for Reflection (ClassDB/Variant) + ReloadSession + daScript factory.
# Never includes engine/scene or engine/ui headers (clean separation from scene EntityRef).
add_library(nova_e2e_script_host STATIC
    ${CMAKE_CURRENT_LIST_DIR}/e2e_script_host.cpp
)
target_include_directories(nova_e2e_script_host
    PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
    PRIVATE
        ${NOVA_REPO_ROOT}/engine/modules/dascript/reload
)
target_link_libraries(nova_e2e_script_host
    PUBLIC
        nova_foundation
    PRIVATE
        nova_script_reload
        nova_reflection
)
nova_apply_own_target_options(nova_e2e_script_host)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_e2e_script_host PRIVATE -ffp-contract=off)
endif()

# Main E2E runner TU: links UiSystem (RmlUi) + LocalizationServer + ScriptReflectHost.
add_executable(nova_e2e_script_ui
    ${CMAKE_CURRENT_LIST_DIR}/test_e2e_script_ui.cpp
)
target_include_directories(nova_e2e_script_ui PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(nova_e2e_script_ui PRIVATE
    nova_e2e_script_host
    nova_ui
    nova_localization
    nova_rhi
    nova_renderer_2d
    nova_script_reload
    nova_reflection
    nova_foundation
    "${NOVA_E2E_DAS_BRIDGE_OBJ}"
    "${NOVA_E2E_DAS_FULL_LIB}"
    "${NOVA_E2E_DAS_URIPARSER_LIB}"
)
nova_apply_own_target_options(nova_e2e_script_ui)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_e2e_script_ui PRIVATE -ffp-contract=off)
endif()

if(EMSCRIPTEN)
    target_link_options(nova_e2e_script_ui PRIVATE
        -O1
        -fwasm-exceptions
        -Wl,--gc-sections
        "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_e2e_script_ui.map"
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=67108864
        -sSTACK_SIZE=2097152
        --embed-file
        "${CMAKE_CURRENT_LIST_DIR}/scripts@scripts"
    )
    set_target_properties(nova_e2e_script_ui PROPERTIES SUFFIX ".js")
else()
    message(FATAL_ERROR "nova_e2e_script_ui requires Emscripten wasm32 (ADR-0021)")
endif()
