cmake_minimum_required(VERSION 3.22)

if(WIN32)
    set(CMAKE_OBJECT_PATH_MAX 220)
endif()

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    # Prevent CMake from probing Emscripten with standalone -Wl,--help.
    set(CMAKE_CXX_LINKER_DEPFILE_SUPPORTED FALSE)
    project(NovaRuntime2D LANGUAGES C CXX)
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(_nova_r2d_standalone ON)
    set(NOVA_STRICT_WARNINGS ON)
    foreach(component FOUNDATION CAMERA_2D INPUT RHI RENDER_CORE RENDERER_2D ASSET COOK_READER VFX UI KERNEL SCENE PLATFORM LOCALIZATION DIAGNOSTICS REFLECTION RELOAD)
        set(NOVA_BUILD_${component}_TESTS OFF)
    endforeach()

    set(_nova_r2d_saved_src "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_nova_r2d_saved_src}")
else()
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    set(_nova_r2d_standalone OFF)
endif()

option(NOVA_SHIPPING "Build Shipping profile (strips AI Probe and debug symbols)" OFF)
option(NOVA_RUNTIME_2D_ENABLE_UI "Enable real RmlUi 6.1 Chinese HUD inside nova_runtime_2d" ON)
option(NOVA_RUNTIME_2D_ENABLE_DASCRIPT "Build isolated private daScript 0.6.6 script bridge (nova_runtime_2d_script_das)" OFF)
option(NOVA_RUNTIME_2D_ENABLE_AI_PROBE "Inject C24-01 AI Probe development observation inside nova_runtime_2d (Dev only)" ON)
option(NOVA_BUILD_RUNTIME_2D_TESTS "Build engine/runtime_2d self-tests" ${_nova_r2d_standalone})
option(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE "Build Shipping profile isolation probe" OFF)
option(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY "Build hardware GPU verification driver (WebGL2 on Emscripten)" OFF)

if(NOVA_SHIPPING OR NOVA_DIAG_PROFILE_MODE STREQUAL "SHIPPING")
    set(NOVA_SHIPPING ON)
    set(NOVA_DIAG_PROFILE_MODE "SHIPPING")
    set(NOVA_RUNTIME_2D_ENABLE_AI_PROBE OFF)
endif()

# Suppress tests only for dependencies added in this directory. Cache entries
# also belong to the parent and its next configure pass (CMP0077).
set(NOVA_BUILD_COOK_READER_TESTS OFF)
set(NOVA_BUILD_AI_PROBE_TESTS OFF)
set(NOVA_BUILD_SCRIPT_CAPACITY_TESTS OFF)
set(NOVA_BUILD_EXTENSION_TESTS OFF)

# Ensure required engine targets exist (zero external sample or test coupling).
set(_nova_r2d_engine_subdirs
    "platform/core:nova_platform_core"
    "kernel:nova_kernel"
    "scene:nova_scene"
    "camera/2d:nova_camera_2d"
    "input:nova_input"
    "localization:nova_localization"
    "diagnostics:nova_diagnostics"
    "rendering/rhi:nova_rhi"
    "rendering/shader:nova_shader_runtime"
    "rendering/core:nova_render_core"
    "rendering/renderer_2d:nova_renderer_2d"
    "asset:nova_asset"
    "asset/cook:nova_cook_reader"
    "vfx:nova_vfx"
)
foreach(_entry ${_nova_r2d_engine_subdirs})
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _sub)
    list(GET _parts 1 _tgt)
    if(NOT TARGET ${_tgt})
        add_subdirectory("${NOVA_REPO_ROOT}/engine/${_sub}" "${CMAKE_CURRENT_BINARY_DIR}/engine/${_sub}" EXCLUDE_FROM_ALL)
    endif()
endforeach()

# Presentation common-subset targets use short binary subdirs (_p/<id>) so deep Windows
# staging build trees never exceed the 260-char MAX_PATH limit on cross-tree object paths.
set(_nova_r2d_presentation_subdirs
    "rendering/renderer_2d/geometry:nova_renderer_2d_geometry:g"
    "presentation/tween:nova_presentation_tween:tw"
    "runtime_2d/presentation/contract:nova_presentation_contract:c"
    "runtime_2d/presentation/time:nova_presentation_time:tm"
    "runtime_2d/presentation/quality:nova_presentation_quality:q"
    "runtime_2d/presentation/targets:nova_presentation_targets:tg"
    "runtime_2d/presentation/sprites:nova_presentation_sprites:sp"
)
foreach(_entry ${_nova_r2d_presentation_subdirs})
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _sub)
    list(GET _parts 1 _tgt)
    list(GET _parts 2 _short)
    if(NOT TARGET ${_tgt})
        add_subdirectory("${NOVA_REPO_ROOT}/engine/${_sub}" "${CMAKE_BINARY_DIR}/_p/${_short}" EXCLUDE_FROM_ALL)
    endif()
endforeach()

if(NOVA_RUNTIME_2D_ENABLE_AI_PROBE AND NOT NOVA_SHIPPING)
    foreach(_probe_entry "extension:nova_extension" "scripting:nova_scripting" "ai_probe:nova_ai_probe")
        string(REPLACE ":" ";" _parts "${_probe_entry}")
        list(GET _parts 0 _sub)
        list(GET _parts 1 _tgt)
        if(NOT TARGET ${_tgt})
            add_subdirectory("${NOVA_REPO_ROOT}/engine/${_sub}" "${CMAKE_CURRENT_BINARY_DIR}/engine/${_sub}" EXCLUDE_FROM_ALL)
        endif()
    endforeach()
endif()

if(NOVA_RUNTIME_2D_ENABLE_UI)
    if(NOT TARGET nova_ui)
        set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH "Path to locked RmlUi 6.1 checkout")
        if(NOT RMLUI_SOURCE_DIR AND EXISTS "C:/AA/.temp/NovaEngine/deps/rmlui-58c75153/CMakeLists.txt")
            set(RMLUI_SOURCE_DIR "C:/AA/.temp/NovaEngine/deps/rmlui-58c75153")
        endif()
        if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR "NOVA_RUNTIME_2D_ENABLE_UI=ON requires RMLUI_SOURCE_DIR (got '${RMLUI_SOURCE_DIR}')")
        endif()
        set(NOVA_BUILD_UI_TESTS OFF)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" "${CMAKE_CURRENT_BINARY_DIR}/engine/ui" EXCLUDE_FROM_ALL)
    endif()
    if(NOT TARGET nova_ui_presentation)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/bridges/ui_presentation" "${CMAKE_BINARY_DIR}/_p/uip" EXCLUDE_FROM_ALL)
    endif()
endif()

# Only tests own the bundled HUD. Runtime projects supply their own markup and style.
if(NOVA_BUILD_RUNTIME_2D_TESTS OR NOVA_BUILD_RUNTIME_2D_GPU_VERIFY)
    set(_nova_r2d_ui_inc "")
    foreach(_pair "default_hud.rml:defaultHudRmlBytes" "default_hud.rcss:defaultHudRcssBytes")
        string(REPLACE ":" ";" _parts "${_pair}")
        list(GET _parts 0 _fname)
        list(GET _parts 1 _sym)
        set(_path "${CMAKE_CURRENT_LIST_DIR}/ui/${_fname}")
        set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_path}")
        file(READ "${_path}" _hex HEX)
        string(REGEX REPLACE "(..)" "0x\\1," _hex "${_hex}")
        string(APPEND _nova_r2d_ui_inc "constexpr uint8_t ${_sym}[] = {${_hex}};\n")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/runtime2d_ui_assets.inc" CONTENT "${_nova_r2d_ui_inc}")
endif()

if(EMSCRIPTEN)
    set(_nova_r2d_shader_backend webgl2)
else()
    set(_nova_r2d_shader_backend vulkan)
endif()

# Core zero-STL, zero-examples 2D runtime static library (5 internal TUs per RFC-0012 WP-11 + P23 presentation assembly).
if(NOVA_ENABLE_SPINE)
    if(NOT TARGET nova_spine_gate)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/extension/spine" "${CMAKE_BINARY_DIR}/_p/spn" EXCLUDE_FROM_ALL)
    endif()
    if(NOT TARGET nova_spine_2d_bridge)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/bridges/spine_2d" "${CMAKE_BINARY_DIR}/_p/spn2" EXCLUDE_FROM_ALL)
    endif()
endif()

add_library(nova_runtime_2d STATIC
    "${CMAKE_CURRENT_LIST_DIR}/vfx_canvas_output.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/input_system_2d.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/png_decoder_2d.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/renderer_2d.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_app.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_app_sim.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_script_world.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_presentation_commands.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_ui_transaction.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_vfx_transaction.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_project_textures.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/presentation/property/live_properties.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_app_render.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_app_input.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/runtime_app_ui_assets.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/presentation/assembly/material_pipeline_registry.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/presentation/assembly/presentation_assembly.cpp"
)
if(NOVA_ENABLE_SPINE)
    target_sources(nova_runtime_2d PRIVATE "${CMAKE_CURRENT_LIST_DIR}/presentation/spine/runtime_spine.cpp")
    target_link_libraries(nova_runtime_2d PRIVATE nova_spine_2d_bridge)
endif()
target_include_directories(nova_runtime_2d
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}"
    PRIVATE
        "${CMAKE_CURRENT_BINARY_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/shaders/generated/${_nova_r2d_shader_backend}"
)
target_link_libraries(nova_runtime_2d
    PUBLIC
        nova_foundation
        nova_asset
        nova_rhi
        nova_renderer_2d
        nova_input
        nova_camera_2d
        nova_diagnostics
        nova_vfx
    PRIVATE
        nova_platform_core
        nova_kernel
        nova_scene
        nova_scene_extract_2d
        nova_localization
        nova_render_core
        nova_shader_runtime
        nova_cook_reader
        nova_presentation_contract
        nova_presentation_time
        nova_presentation_tween
        nova_presentation_quality
        nova_presentation_targets
        nova_renderer_2d_geometry
        nova_presentation_sprites
)
if(NOVA_RUNTIME_2D_ENABLE_UI)
    target_compile_definitions(nova_runtime_2d PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
    target_link_libraries(nova_runtime_2d PRIVATE nova_ui nova_ui_presentation)
else()
    target_compile_definitions(nova_runtime_2d PRIVATE NOVA_RUNTIME2D_HAS_UI=0)
endif()
if(NOVA_SHIPPING)
    target_compile_definitions(nova_runtime_2d PRIVATE NOVA_SHIPPING=1 NOVA_RUNTIME2D_HAS_AI_PROBE=0)
elseif(NOVA_RUNTIME_2D_ENABLE_AI_PROBE)
    target_compile_definitions(nova_runtime_2d PRIVATE NOVA_RUNTIME2D_HAS_AI_PROBE=1)
    target_link_libraries(nova_runtime_2d PRIVATE nova_ai_probe)
else()
    target_compile_definitions(nova_runtime_2d PRIVATE NOVA_RUNTIME2D_HAS_AI_PROBE=0)
endif()
nova_apply_own_target_options(nova_runtime_2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_runtime_2d PRIVATE -ffp-contract=off)
endif()

# CPU package and device-epoch tests consume an explicit external pair of files.
# Usage: <runner> target backend buildId pso_prewarm.json bundle.nvsh accept|reject
add_executable(nova_runtime_2d_shader_package_tests EXCLUDE_FROM_ALL
    "${CMAKE_CURRENT_LIST_DIR}/tests/test_native_shader_package.cpp"
)
target_link_libraries(nova_runtime_2d_shader_package_tests PRIVATE nova_runtime_2d)
nova_apply_own_target_options(nova_runtime_2d_shader_package_tests)
if(EMSCRIPTEN)
    set_target_properties(nova_runtime_2d_shader_package_tests PROPERTIES SUFFIX ".js")
    target_link_options(nova_runtime_2d_shader_package_tests PRIVATE
        -sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 -sEXIT_RUNTIME=1
    )
endif()

# Optional isolated private daScript 0.6.6 script bridge (ADR-0012 compliant).
if(NOVA_RUNTIME_2D_ENABLE_DASCRIPT)
    set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}" CACHE PATH "Path to locked daScript 0.6.6 checkout")
    if(NOT DASCRIPT_DIR AND EXISTS "C:/AA/.temp/NovaEngine/deps/dascript-886801f9/CMakeLists.txt")
        set(DASCRIPT_DIR "C:/AA/.temp/NovaEngine/deps/dascript-886801f9")
    endif()
    if(NOT DASCRIPT_DIR OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
        message(FATAL_ERROR "NOVA_RUNTIME_2D_ENABLE_DASCRIPT=ON requires DASCRIPT_DIR (got '${DASCRIPT_DIR}')")
    endif()

    set(NOVA_DAS_ARCHIVE_DIR "$ENV{NOVA_DAS_ARCHIVE_DIR}" CACHE PATH
        "Directory containing locked libnova_das_full.a and libnova_das_uriparser.a")
    if(NOT NOVA_DAS_ARCHIVE_DIR)
        if(EMSCRIPTEN)
            set(_nova_r2d_das_dir "C:/AA/.temp/NovaEngine/TASK-001-01/run-20261215/wasm")
            if(EXISTS "${_nova_r2d_das_dir}/libnova_das_full.a" AND EXISTS "${_nova_r2d_das_dir}/libnova_das_uriparser.a")
                set(NOVA_DAS_ARCHIVE_DIR "${_nova_r2d_das_dir}")
            endif()
        endif()
    endif()

    set(_nova_r2d_das_inc "${CMAKE_CURRENT_BINARY_DIR}/das_gen/include")
    file(MAKE_DIRECTORY "${_nova_r2d_das_inc}")
    set(_nova_r2d_builtin_h "${_nova_r2d_das_inc}/nova_embedded_builtin_das.h")
    if(NOT EXISTS "${_nova_r2d_builtin_h}")
        file(READ "${DASCRIPT_DIR}/daslib/builtin.das" _builtin_hex HEX)
        string(LENGTH "${_builtin_hex}" _builtin_hex_len)
        math(EXPR _builtin_byte_len "${_builtin_hex_len} / 2")
        string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _builtin_csv "${_builtin_hex}")
        file(WRITE "${_nova_r2d_builtin_h}"
            "#pragma once\n"
            "#include <stdint.h>\n"
            "static const unsigned char kNovaBuiltinDasBytes[] = {${_builtin_csv}0x00};\n"
            "static const uint32_t kNovaBuiltinDasLen = ${_builtin_byte_len}u;\n"
        )
    endif()

    if(NOVA_DAS_ARCHIVE_DIR)
        foreach(_lib nova_das_uriparser nova_das_full)
            set(_arc "${NOVA_DAS_ARCHIVE_DIR}/lib${_lib}.a")
            if(NOT EXISTS "${_arc}")
                message(FATAL_ERROR "Missing daScript archive: ${_arc}")
            endif()
            if(NOT TARGET nova_r2d_${_lib}_imp)
                add_library(nova_r2d_${_lib}_imp STATIC IMPORTED)
                set_target_properties(nova_r2d_${_lib}_imp PROPERTIES IMPORTED_LOCATION "${_arc}")
            endif()
        endforeach()
        set(_nova_r2d_das_libs
            $<LINK_ONLY:nova_r2d_nova_das_full_imp>
            $<LINK_ONLY:nova_r2d_nova_das_uriparser_imp>
        )
    else()
        if(NOT TARGET nova_das_full)
            add_subdirectory("${NOVA_REPO_ROOT}/probes/script" "${CMAKE_CURRENT_BINARY_DIR}/das_probe" EXCLUDE_FROM_ALL)
        endif()
        set(_nova_r2d_das_libs $<LINK_ONLY:nova_das_full> $<LINK_ONLY:nova_das_uriparser>)
    endif()

    add_library(nova_runtime_2d_script_das STATIC
        "${CMAKE_CURRENT_LIST_DIR}/script_bridge_das.cpp"
    )
    target_include_directories(nova_runtime_2d_script_das
        PUBLIC
            "${CMAKE_CURRENT_LIST_DIR}"
            "${NOVA_REPO_ROOT}/engine/input"
            "${NOVA_REPO_ROOT}/engine/camera/2d"
        PRIVATE
            "${_nova_r2d_das_inc}"
            "${DASCRIPT_DIR}/include"
    )
    target_link_libraries(nova_runtime_2d_script_das
        PUBLIC
            nova_foundation
            nova_rhi
        PRIVATE
            ${_nova_r2d_das_libs}
    )
    target_compile_features(nova_runtime_2d_script_das PUBLIC cxx_std_20)
    target_compile_options(nova_runtime_2d_script_das PRIVATE -Wall -Wextra -fexceptions -fno-rtti -Wno-unused-parameter)
    target_compile_definitions(nova_runtime_2d_script_das PRIVATE
        DAS_ENABLE_EXCEPTIONS=1
        DAS_ENABLE_SMART_PTR_TRACKING=0
        DAS_SMART_PTR_DEBUG=0
    )
    if(MINGW)
        # Imported .a files do not propagate the build interface from
        # probes/script/dascript_targets.cmake. Keep this private to the bridge.
        target_compile_definitions(nova_runtime_2d_script_das PRIVATE
            DAS_FUSION=2 DAS_NO_ASSERTIONS=1 DAS_ENABLE_DYN_INCLUDES=1
            SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P} DAS_INSTALL_BINDIR="." DAS_INSTALL_DATADIR="."
            _CRT_SECURE_NO_WARNINGS=1 _USE_MATH_DEFINES=1)
        target_compile_options(nova_runtime_2d_script_das PRIVATE
            -include "${NOVA_REPO_ROOT}/probes/script/mingw_aligned_alloc.hpp")
        if(NOVA_DAS_ARCHIVE_DIR)
            target_link_libraries(nova_runtime_2d_script_das PRIVATE dbghelp ws2_32 mswsock advapi32 rpcrt4)
        endif()
    else()
        target_compile_definitions(nova_runtime_2d_script_das PRIVATE DAS_FUSION=1)
    endif()
    if(EMSCRIPTEN)
        target_compile_definitions(nova_runtime_2d_script_das PRIVATE DAS_NO_ASSERT=1)
        target_compile_options(nova_runtime_2d_script_das PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)
        target_link_options(nova_runtime_2d_script_das INTERFACE -fwasm-exceptions -sINITIAL_MEMORY=33554432)
    endif()
    if(NOT NOVA_SHIPPING AND (EMSCRIPTEN OR NOT CMAKE_CROSSCOMPILING))
        # Explicit local build only. This executable never enters a game package.
        add_executable(nova_check_script EXCLUDE_FROM_ALL tools/check_script.cpp)
        target_link_libraries(nova_check_script PRIVATE nova_runtime_2d_script_das)
        nova_apply_own_target_options(nova_check_script)
        set_target_properties(nova_check_script PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        if(EMSCRIPTEN)
            target_link_options(nova_check_script PRIVATE -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152)
            set_target_properties(nova_check_script PROPERTIES SUFFIX ".js")
        endif()
    endif()
endif()

# Unit tests & public header purity probe (Emscripten wasm32 Node.js and Android NDK).
if(NOVA_BUILD_RUNTIME_2D_TESTS)
    add_executable(nova_runtime_2d_purity_probe
        "${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp"
    )
    target_link_libraries(nova_runtime_2d_purity_probe PRIVATE nova_runtime_2d)
    nova_apply_own_target_options(nova_runtime_2d_purity_probe)
    if(EMSCRIPTEN)
        target_link_options(nova_runtime_2d_purity_probe PRIVATE
            -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
        set_target_properties(nova_runtime_2d_purity_probe PROPERTIES SUFFIX ".js")
    endif()

    if(NOT TARGET nova_extension)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/extension" "${CMAKE_CURRENT_BINARY_DIR}/engine/extension" EXCLUDE_FROM_ALL)
    endif()

    add_executable(nova_runtime_2d_tests
        "${CMAKE_CURRENT_LIST_DIR}/tests/test_runtime_2d.cpp"
    )
    target_link_libraries(nova_runtime_2d_tests PRIVATE nova_runtime_2d nova_extension nova_shader_runtime nova_cook_reader)
    target_include_directories(nova_runtime_2d_tests PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    if(NOVA_RUNTIME_2D_ENABLE_DASCRIPT)
        target_compile_definitions(nova_runtime_2d_tests PRIVATE NOVA_RUNTIME2D_HAS_DASCRIPT=1)
        target_link_libraries(nova_runtime_2d_tests PRIVATE nova_runtime_2d_script_das)
    endif()
    if(NOVA_RUNTIME_2D_ENABLE_UI)
        target_compile_definitions(nova_runtime_2d_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
        target_link_libraries(nova_runtime_2d_tests PRIVATE nova_ui nova_localization)
    endif()
    if(NOVA_RUNTIME_2D_ENABLE_AI_PROBE AND NOT NOVA_SHIPPING)
        target_compile_definitions(nova_runtime_2d_tests PRIVATE NOVA_RUNTIME2D_HAS_AI_PROBE=1)
    endif()
    nova_apply_own_target_options(nova_runtime_2d_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_runtime_2d_tests PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_runtime_2d_tests PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    if(NOT MSVC)
        target_link_options(nova_runtime_2d_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_runtime_2d_tests.map")
    endif()
    function(nova_add_runtime_test target test_source)
        add_executable(${target} "${test_source}")
        target_link_libraries(${target} PRIVATE nova_runtime_2d ${ARGN})
        target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        nova_apply_own_target_options(${target})
        set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE -ffp-contract=off)
        endif()
        if(EMSCRIPTEN)
            target_link_options(${target} PRIVATE
                -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1
                -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152)
            set_target_properties(${target} PROPERTIES SUFFIX ".js")
        endif()
    endfunction()
    if(NOVA_RUNTIME_2D_ENABLE_UI AND NOT NOVA_SHIPPING)
        nova_add_runtime_test(nova_runtime_2d_input_transaction tests/test_input_transaction.cpp nova_ui nova_localization)
        nova_add_runtime_test(nova_runtime_presentation_world_tests tests/test_presentation_world.cpp nova_ui nova_localization)
        nova_add_runtime_test(nova_runtime_ui_components_tests tests/test_runtime_ui_components.cpp nova_ui nova_localization)
        target_compile_definitions(nova_runtime_2d_input_transaction PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
        target_compile_definitions(nova_runtime_ui_components_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
    endif()
    if(NOVA_RUNTIME_2D_ENABLE_AI_PROBE AND NOT NOVA_SHIPPING)
        nova_add_runtime_test(nova_frame_probe_tests "${NOVA_REPO_ROOT}/tests/diagnostics/test_frame_probe.cpp")
        nova_add_runtime_test(nova_runtime_telemetry_tests tests/test_runtime_telemetry.cpp nova_ai_probe)
        if(NOVA_RUNTIME_2D_ENABLE_UI)
            target_compile_definitions(nova_runtime_telemetry_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
            target_link_libraries(nova_runtime_telemetry_tests PRIVATE nova_ui nova_localization)
            if(NOT TARGET nova_reflection)
                set(NOVA_BUILD_REFLECTION_TESTS OFF)
                add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection"
                    "${CMAKE_CURRENT_BINARY_DIR}/engine/reflection" EXCLUDE_FROM_ALL)
            endif()
            nova_add_runtime_test(nova_wave_integration_tests tests/test_wave_integration.cpp
                nova_ai_probe nova_ui nova_localization nova_reflection nova_vfx_host_cook)
            target_compile_definitions(nova_wave_integration_tests PRIVATE
                NOVA_RUNTIME2D_HAS_UI=1 NOVA_RUNTIME2D_HAS_AI_PROBE=1)
        endif()
    endif()
    if(NOT NOVA_SHIPPING)
        nova_add_runtime_test(nova_runtime_gameplay_w10_tests tests/test_runtime_gameplay_w10.cpp)
        nova_add_runtime_test(nova_runtime_property_app_tests tests/test_presentation_properties.cpp)
        nova_add_runtime_test(nova_initial_project_texture_tests tests/test_initial_project_textures.cpp)
        nova_add_runtime_test(nova_material_transaction_tests tests/test_material_transaction.cpp)
        if(EMSCRIPTEN)
            # Optional real pso_prewarm.json + NVSH arguments, as in the shader package test.
            target_link_options(nova_material_transaction_tests PRIVATE -sNODERAWFS=1)
        endif()
        nova_add_runtime_test(nova_catalog_texture_transaction_tests tests/test_catalog_texture_transaction.cpp)
        nova_add_runtime_test(nova_offscreen_retire_tests "${NOVA_REPO_ROOT}/tests/renderer_transactions/test_offscreen_retire.cpp")
        if(NOVA_RUNTIME_2D_ENABLE_UI)
            target_link_libraries(nova_initial_project_texture_tests PRIVATE nova_ui nova_localization)
            target_compile_definitions(nova_initial_project_texture_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
        endif()
        option(NOVA_BUILD_LIVE_PROPERTY_D3D12 "Test script-driven sprite movement against D3D12 readback" OFF)
        if(NOVA_BUILD_LIVE_PROPERTY_D3D12)
            if(NOT TARGET nova_rhi_d3d12)
                add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12" d3d12)
            endif()
            set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/renderer_2d.cpp"
                APPEND PROPERTY COMPILE_DEFINITIONS NOVA_BACKEND_D3D12=1)
            nova_add_runtime_test(nova_vfx_texture_d3d12
                "${NOVA_REPO_ROOT}/tests/presentation/integration/test_vfx_texture_d3d12.cpp"
                nova_rhi_d3d12 user32)
            target_include_directories(nova_vfx_texture_d3d12 PRIVATE "${CMAKE_CURRENT_LIST_DIR}/tests")
            nova_add_runtime_test(nova_runtime_property_d3d12 tests/test_presentation_properties.cpp nova_rhi_d3d12 user32)
            target_sources(nova_runtime_property_d3d12 PRIVATE
                "${NOVA_REPO_ROOT}/tests/presentation/integration/property_d3d12_host.cpp")
            target_include_directories(nova_runtime_property_d3d12 PRIVATE
                "${NOVA_REPO_ROOT}/tests/presentation/integration")
            target_compile_definitions(nova_runtime_property_d3d12 PRIVATE NOVA_LIVE_PROPERTY_D3D12=1)
        endif()
    endif()
    nova_add_runtime_test(nova_live_property_tests tests/test_tween_property.cpp
        nova_scene nova_presentation_tween nova_presentation_sprites)
    nova_add_runtime_test(nova_material_override_tests tests/test_material_override.cpp
        nova_scene nova_presentation_tween nova_presentation_sprites)
    if(NOVA_ENABLE_SPINE)
        nova_add_runtime_test(nova_runtime_spine_tests
            "${NOVA_REPO_ROOT}/tests/presentation/integration/test_runtime_spine.cpp"
            nova_spine_2d_bridge nova_asset nova_scene)
        if(NOVA_RUNTIME_2D_ENABLE_UI)
            target_compile_definitions(nova_runtime_spine_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
            target_link_libraries(nova_runtime_spine_tests PRIVATE nova_ui_presentation nova_input)
            nova_add_runtime_test(nova_runtime_spine_app_tests
                "${NOVA_REPO_ROOT}/tests/presentation/integration/test_runtime_spine_app.cpp"
                nova_scene nova_asset nova_spine_2d_bridge)
        endif()
    elseif(NOVA_RUNTIME_2D_ENABLE_UI)
        nova_add_runtime_test(nova_runtime_spine_disabled_app_tests
            "${NOVA_REPO_ROOT}/tests/presentation/integration/test_runtime_spine_app.cpp"
            nova_scene nova_asset)
        target_include_directories(nova_runtime_spine_disabled_app_tests PRIVATE
            "${NOVA_REPO_ROOT}/engine/extension/spine")
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_runtime_2d_tests PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=2097152
        )
        set_target_properties(nova_runtime_2d_tests PROPERTIES SUFFIX ".js")

        # Keep the synthetic web-font event in an isolated Node process.
        if(NOVA_RUNTIME_2D_ENABLE_UI AND NOT NOVA_SHIPPING)
            add_executable(nova_runtime_2d_view_lifetime tests/test_external_view_lifetime.cpp)
            target_link_libraries(nova_runtime_2d_view_lifetime PRIVATE nova_runtime_2d nova_ui nova_localization)
            target_include_directories(nova_runtime_2d_view_lifetime PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
            target_compile_definitions(nova_runtime_2d_view_lifetime PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
            nova_apply_own_target_options(nova_runtime_2d_view_lifetime)
            target_compile_options(nova_runtime_2d_view_lifetime PRIVATE -ffp-contract=off)
            target_link_options(nova_runtime_2d_view_lifetime PRIVATE
                -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_runtime_2d_view_lifetime.map"
                -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1
                -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152)
            set_target_properties(nova_runtime_2d_view_lifetime PROPERTIES
                RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" SUFFIX ".js")
        endif()
    endif()
endif()

# C22-05 Shipping profile isolation probe (NOVA_SHIPPING=1 + NOVA_DIAG_SHIPPING=1; 0 AI Probe / DebugDraw / ScopedCpuZone).
if(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE)
    add_executable(nova_runtime_2d_shipping_probe
        "${CMAKE_CURRENT_LIST_DIR}/tests/shipping_probe.cpp"
    )
    target_link_libraries(nova_runtime_2d_shipping_probe PRIVATE nova_runtime_2d)
    if(NOVA_SHIPPING)
        target_compile_definitions(nova_runtime_2d_shipping_probe PRIVATE NOVA_SHIPPING=1)
    endif()
    if(NOVA_RUNTIME_2D_ENABLE_UI)
        target_compile_definitions(nova_runtime_2d_shipping_probe PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
    endif()
    nova_apply_own_target_options(nova_runtime_2d_shipping_probe)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_runtime_2d_shipping_probe PRIVATE -ffp-contract=off -ffunction-sections -fdata-sections)
    endif()
    set_target_properties(nova_runtime_2d_shipping_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    target_link_options(nova_runtime_2d_shipping_probe PRIVATE -O2 -Wl,--gc-sections
        "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_runtime_2d_shipping_probe.map")
    if(EMSCRIPTEN)
        target_link_options(nova_runtime_2d_shipping_probe PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=2097152
        )
        set_target_properties(nova_runtime_2d_shipping_probe PROPERTIES SUFFIX ".js")
    endif()
endif()

# Optional hardware GPU verification executable (WebGL2 on Emscripten; Win32 Vulkan retired per ADR-0021).
if(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY)
    if(EMSCRIPTEN)
        if(NOT TARGET nova_rhi_webgl2)
            add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2"
                             "${CMAKE_CURRENT_BINARY_DIR}/engine/rendering/rhi/backends/webgl2" EXCLUDE_FROM_ALL)
        endif()
        add_executable(nova_runtime_2d_webgl2_verify
            "${CMAKE_CURRENT_LIST_DIR}/tests/test_runtime_2d_webgl2.cpp"
        )
        target_link_libraries(nova_runtime_2d_webgl2_verify PRIVATE nova_runtime_2d nova_rhi_webgl2)
        target_include_directories(nova_runtime_2d_webgl2_verify PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
        if(NOVA_RUNTIME_2D_ENABLE_UI)
            target_compile_definitions(nova_runtime_2d_webgl2_verify PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
            target_link_libraries(nova_runtime_2d_webgl2_verify PRIVATE nova_ui nova_localization)
        endif()
        nova_apply_own_target_options(nova_runtime_2d_webgl2_verify)
        target_compile_options(nova_runtime_2d_webgl2_verify PRIVATE -ffp-contract=off)
        set_target_properties(nova_runtime_2d_webgl2_verify PROPERTIES
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
            SUFFIX ".js")
        target_link_options(nova_runtime_2d_webgl2_verify PRIVATE
            -O2 --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaRuntime2DWebGL2 -sINVOKE_RUN=0
            -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1
            "-sEXPORTED_FUNCTIONS=_malloc,_free,_nova_r2d_webgl2_run,_nova_r2d_webgl2_begin,_nova_r2d_webgl2_step,_nova_r2d_webgl2_finish"
            "-sEXPORTED_RUNTIME_METHODS=UTF8ToString"
            "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_runtime_2d_webgl2_verify.map")
    else()
        message(FATAL_ERROR "NOVA_BUILD_RUNTIME_2D_GPU_VERIFY requires Emscripten WebGL2 (Win32 Vulkan retired per ADR-0021)")
    endif()
endif()
