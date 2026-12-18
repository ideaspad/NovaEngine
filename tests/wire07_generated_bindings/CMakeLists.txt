cmake_minimum_required(VERSION 3.22)
project(NovaWire07GeneratedBindings LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_REFLECTION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

option(NOVA_WIRE07_BUILD_FULL "Build full daScript + RmlUi WIRE-07 runtime test" OFF)
option(NOVA_WIRE07_BUILD_UI_SAN_PROBE "Build source-only RmlUi + generated table sanitizer probe" OFF)

set(NOVA_WIRE07_GENERATED_DIR "" CACHE PATH "Directory containing generated engine_c_api.h and das_bindings.hpp")
set(NOVA_WIRE07_DAS_BRIDGE_OBJ "" CACHE FILEPATH "Pre-compiled isolated dascript_reload.cpp object")
set(NOVA_WIRE07_DAS_FULL_LIB "" CACHE FILEPATH "Locked libnova_das_full.a")
set(NOVA_WIRE07_DAS_URIPARSER_LIB "" CACHE FILEPATH "Locked libnova_das_uriparser.a")
set(NOVA_WIRE07_SANITIZER "" CACHE STRING "Optional Emscripten sanitizer mode (address or undefined)")
if(NOVA_WIRE07_SANITIZER)
    if(NOT NOVA_WIRE07_SANITIZER MATCHES "^(address|undefined)$")
        message(FATAL_ERROR "Unexpected NOVA_WIRE07_SANITIZER value: ${NOVA_WIRE07_SANITIZER}")
    endif()
    if(NOVA_WIRE07_SANITIZER STREQUAL "undefined")
        # Own Nova targets compile with -fno-rtti (CPP_STYLE §5) while locked third-party
        # rmlui_core uses RTTI; UBSan vptr checks require RTTI on all polymorphic subclasses.
        add_compile_options(-fno-sanitize=vptr)
        add_link_options(-fno-sanitize=vptr)
    endif()
    if(EMSCRIPTEN)
        add_compile_options(-Wno-limited-postlink-optimizations)
        add_link_options(-Wno-limited-postlink-optimizations)
    endif()
endif()

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection" reflection EXCLUDE_FROM_ALL)

# Stage 1 target: single-source-of-truth schema emitter & ClassDB::CheckCompatibilityWith build gate.
add_executable(nova_wire07_schema_tool
    ${CMAKE_CURRENT_LIST_DIR}/wire07_schema_tool.cpp
)
target_include_directories(nova_wire07_schema_tool PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(nova_wire07_schema_tool PRIVATE
    nova_reflection
    nova_foundation
)
nova_apply_own_target_options(nova_wire07_schema_tool)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_wire07_schema_tool PRIVATE -ffp-contract=off)
endif()

if(EMSCRIPTEN)
    target_link_options(nova_wire07_schema_tool PRIVATE
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=33554432
        -sSTACK_SIZE=524288
    )
    set_target_properties(nova_wire07_schema_tool PROPERTIES SUFFIX ".js")
endif()

if(NOVA_WIRE07_BUILD_FULL OR NOVA_WIRE07_BUILD_UI_SAN_PROBE)
    if(NOT NOVA_WIRE07_GENERATED_DIR OR NOT EXISTS "${NOVA_WIRE07_GENERATED_DIR}/das_bindings.hpp")
        message(FATAL_ERROR "NOVA_WIRE07_GENERATED_DIR must contain generated das_bindings.hpp: '${NOVA_WIRE07_GENERATED_DIR}'")
    endif()

    set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH
        "Locked RmlUi 6.1 source directory (pass -DRMLUI_SOURCE_DIR=... or set RMLUI_SOURCE_DIR)")
    if(NOT RMLUI_SOURCE_DIR AND NOT "$ENV{RMLUI_SOURCE_DIR}" STREQUAL "")
        set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}")
    endif()
    if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "RMLUI_SOURCE_DIR must point to a valid locked RmlUi 6.1 checkout: '${RMLUI_SOURCE_DIR}'")
    endif()

    add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" ui EXCLUDE_FROM_ALL)

    if(NOVA_WIRE07_SANITIZER STREQUAL "undefined")
        # Locked unpatched RmlUi 6.1 (58c75153) Variant.inl:59 binds a 4-byte-aligned Variant::data
        # buffer to `const double&` on 32-bit wasm32. Keep FULL UBSan (including alignment) on
        # nova_reflection, nova_foundation, nova_wire07_schema_tool, and nova_wire07_ui_san_probe;
        # only disable alignment checks on locked third-party rmlui_core and its Variant instantiation site.
        if(TARGET rmlui_core)
            target_compile_options(rmlui_core PRIVATE -fno-sanitize=alignment)
        endif()
        set(_wire07_ui_ubsan_sources "${NOVA_REPO_ROOT}/engine/ui/rmlui_bridge.cpp")
        if(EXISTS "${NOVA_REPO_ROOT}/engine/ui/rmlui_data_model.cpp")
            list(APPEND _wire07_ui_ubsan_sources "${NOVA_REPO_ROOT}/engine/ui/rmlui_data_model.cpp")
        endif()
        set_source_files_properties(
            ${_wire07_ui_ubsan_sources}
            TARGET_DIRECTORY nova_ui
            PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment"
        )
    endif()
endif()

if(NOVA_WIRE07_BUILD_FULL)
    if(NOT EXISTS "${NOVA_WIRE07_GENERATED_DIR}/engine_c_api.h")
        message(FATAL_ERROR "Missing generated engine_c_api.h in '${NOVA_WIRE07_GENERATED_DIR}'")
    endif()
    if(NOT EXISTS "${NOVA_WIRE07_DAS_BRIDGE_OBJ}")
        message(FATAL_ERROR "NOVA_WIRE07_DAS_BRIDGE_OBJ must exist: '${NOVA_WIRE07_DAS_BRIDGE_OBJ}'")
    endif()
    if(NOT EXISTS "${NOVA_WIRE07_DAS_FULL_LIB}")
        message(FATAL_ERROR "NOVA_WIRE07_DAS_FULL_LIB must exist: '${NOVA_WIRE07_DAS_FULL_LIB}'")
    endif()
    if(NOT EXISTS "${NOVA_WIRE07_DAS_URIPARSER_LIB}")
        message(FATAL_ERROR "NOVA_WIRE07_DAS_URIPARSER_LIB must exist: '${NOVA_WIRE07_DAS_URIPARSER_LIB}'")
    endif()

    add_subdirectory("${NOVA_REPO_ROOT}/engine/scripting/reload" script_reload EXCLUDE_FROM_ALL)

    # Isolated TU owning ClassDB + ReloadSession + daScript + generated C API implementation.
    add_library(nova_wire07_binding_host STATIC
        ${CMAKE_CURRENT_LIST_DIR}/wire07_binding_host.cpp
    )
    target_include_directories(nova_wire07_binding_host
        PUBLIC
            ${CMAKE_CURRENT_LIST_DIR}
            ${NOVA_WIRE07_GENERATED_DIR}
        PRIVATE
            ${NOVA_REPO_ROOT}/engine/modules/dascript/reload
    )
    target_link_libraries(nova_wire07_binding_host
        PUBLIC
            nova_foundation
        PRIVATE
            nova_script_reload
            nova_reflection
    )
    nova_apply_own_target_options(nova_wire07_binding_host)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_wire07_binding_host PRIVATE -ffp-contract=off)
    endif()

    add_executable(nova_wire07_generated_bindings
        ${CMAKE_CURRENT_LIST_DIR}/test_wire07_generated_bindings.cpp
    )
    target_include_directories(nova_wire07_generated_bindings PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${NOVA_WIRE07_GENERATED_DIR}
    )
    target_link_libraries(nova_wire07_generated_bindings PRIVATE
        nova_wire07_binding_host
        nova_ui
        nova_rhi
        nova_renderer_2d
        nova_script_reload
        nova_reflection
        nova_foundation
        "${NOVA_WIRE07_DAS_BRIDGE_OBJ}"
        "${NOVA_WIRE07_DAS_FULL_LIB}"
        "${NOVA_WIRE07_DAS_URIPARSER_LIB}"
    )
    nova_apply_own_target_options(nova_wire07_generated_bindings)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_wire07_generated_bindings PRIVATE -ffp-contract=off)
    endif()

    if(EMSCRIPTEN)
        target_link_options(nova_wire07_generated_bindings PRIVATE
            -O1
            -fwasm-exceptions
            -Wl,--gc-sections
            "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_wire07_generated_bindings.map"
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=67108864
            -sSTACK_SIZE=2097152
            --embed-file
            "${CMAKE_CURRENT_LIST_DIR}/scripts@scripts"
        )
        set_target_properties(nova_wire07_generated_bindings PROPERTIES SUFFIX ".js")
    else()
        message(FATAL_ERROR "nova_wire07_generated_bindings requires Emscripten wasm32 (ADR-0024 WASM leg)")
    endif()
endif()

if(NOVA_WIRE07_BUILD_UI_SAN_PROBE)
    add_executable(nova_wire07_ui_san_probe
        ${CMAKE_CURRENT_LIST_DIR}/wire07_ui_san_probe.cpp
    )
    target_include_directories(nova_wire07_ui_san_probe PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${NOVA_WIRE07_GENERATED_DIR}
    )
    target_link_libraries(nova_wire07_ui_san_probe PRIVATE
        nova_ui
        nova_rhi
        nova_renderer_2d
        nova_foundation
    )
    nova_apply_own_target_options(nova_wire07_ui_san_probe)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_wire07_ui_san_probe PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_wire07_ui_san_probe PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=67108864
            -sSTACK_SIZE=1048576
        )
        set_target_properties(nova_wire07_ui_san_probe PROPERTIES SUFFIX ".js")
    endif()
endif()
