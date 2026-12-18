cmake_minimum_required(VERSION 3.22)
set(CMAKE_CXX_LINKER_DEPFILE_SUPPORTED FALSE)
project(NovaWasmBudget2D LANGUAGES C CXX)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "tests/wasm_budget_2d must be configured with the Emscripten wasm32 toolchain")
endif()

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

foreach(component
    FOUNDATION CAMERA_2D INPUT RHI RENDER_CORE RENDERER_2D ASSET
    VFX UI KERNEL SCENE PLATFORM LOCALIZATION DIAGNOSTICS)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

if(NOT DEFINED RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DRMLUI_SOURCE_DIR=/path/to/rmlui-58c75153")
endif()
option(NOVA_BUDGET_USE_LTO "Also build the Emscripten sysroot and AOT bridge with LTO" OFF)

set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# Use the engine renderer, its shaders and its VFX extraction adapters directly.
# Measure the Shipping dependency graph. Runtime2D selects Shipping diagnostics
# and excludes the development-only AI Probe before creating its targets.
set(NOVA_SHIPPING ON CACHE BOOL "Build the release budget in Shipping mode" FORCE)
set(NOVA_DIAG_PROFILE_MODE "SHIPPING" CACHE STRING "Diagnostics build profile: DEBUG, DEVELOPMENT, or SHIPPING" FORCE)
set(NOVA_RUNTIME_2D_ENABLE_UI ON)
set(NOVA_RUNTIME_2D_ENABLE_DASCRIPT OFF)
add_subdirectory("${NOVA_ROOT}/engine/runtime_2d" runtime_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi/backends/webgl2" "rhi_webgl2" EXCLUDE_FROM_ALL)

# Apply release size optimization flags (-Oz, section GC, optional -flto) to all engine & RmlUi targets
# strictly within this isolated build tree without modifying engine/ or cmake/.
set(_nova_size_flags -Oz -ffunction-sections -fdata-sections)
if(NOVA_BUDGET_USE_LTO)
    list(APPEND _nova_size_flags -flto)
endif()

set(_nova_engine_targets
    nova_foundation
    nova_platform_core
    nova_kernel
    nova_jobs
    nova_scene
    nova_camera_2d
    nova_input
    nova_runtime_2d
    nova_localization
    nova_diagnostics
    nova_rhi
    nova_rhi_webgl2
    nova_shader_runtime
    nova_render_core
    nova_renderer_2d
    nova_asset
    nova_asset_hydration
    nova_cook_reader
    nova_scene_timeline
    nova_vfx
    nova_ui
    rmlui_core
)
foreach(_t ${_nova_engine_targets})
    if(TARGET ${_t})
        get_target_property(_t_type ${_t} TYPE)
        if(NOT _t_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${_t} PRIVATE ${_nova_size_flags})
        endif()
    endif()
endforeach()
if(TARGET rmlui_core)
    target_compile_options(rmlui_core PRIVATE -fno-exceptions -fno-rtti)
    include("${CMAKE_CURRENT_SOURCE_DIR}/HudFactory.cmake")
endif()

# Keep the licensed PNG fixed across both WASM budget profiles.
set(_star "${NOVA_ROOT}/tests/fixtures/pixijs/star.png")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_star}")
file(SHA256 "${_star}" _star_hash)
if(NOT _star_hash STREQUAL "7c13962cdc585e93c37a571c488e7ed8dd7e129a9d612427782166a4ebfba312")
    message(FATAL_ERROR "Unexpected star texture, check the fixture manifest")
endif()
file(READ "${_star}" _hex HEX)
string(REGEX REPLACE "(..)" "0x\\1," _hex "${_hex}")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/star.inc" CONTENT "${_hex}")

# Shared zero-STL application core & C-ABI exports (compiled once as OBJECT library).
add_library(nova_budget_core_obj OBJECT
    budget_app.cpp
    wasm_exports.cpp
)
target_include_directories(nova_budget_core_obj PRIVATE
    "${CMAKE_CURRENT_BINARY_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)
target_link_libraries(nova_budget_core_obj PRIVATE
    nova_foundation
    nova_scene
    nova_vfx
    nova_ui
    nova_rhi_webgl2
    nova_runtime_2d
)
nova_apply_own_target_options(nova_budget_core_obj)
target_compile_options(nova_budget_core_obj PRIVATE -ffp-contract=off ${_nova_size_flags})

# wasm-ld accepts bitcode alongside the locked daScript and system archives.
# Keep whole-program vtable analysis inside the closed engine + HUD graph,
# and propagate NOVA_SHIPPING=1 to every Nova target so Shipping trims fire
# consistently across RHI, WebGL2, RenderCore, Renderer2D, Asset, UI, and Runtime2D.
foreach(_t IN LISTS _nova_engine_targets ITEMS nova_budget_core_obj)
    if(TARGET ${_t})
        get_target_property(_t_type ${_t} TYPE)
        if(NOT _t_type STREQUAL "INTERFACE_LIBRARY")
            target_compile_options(${_t} PRIVATE -flto -fvisibility=hidden -fwhole-program-vtables -mbulk-memory -mnontrapping-fptoint -msign-ext)
            if(NOT _t STREQUAL "rmlui_core")
                target_compile_definitions(${_t} PRIVATE NOVA_SHIPPING=1)
            endif()
        endif()
    endif()
endforeach()

# Permit isolated compilation of the renderer integration without script archives.
# This mode does not produce either release tier or a budget result.
option(NOVA_BUDGET_CORE_ONLY "Compile only the shared budget core" OFF)
if(NOVA_BUDGET_CORE_ONLY)
    return()
endif()

if(NOT DEFINED DASCRIPT_DIR OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DDASCRIPT_DIR=/path/to/dascript-886801f9")
endif()
if(NOT DEFINED NOVA_AOT_GEN_DIR OR NOT EXISTS "${NOVA_AOT_GEN_DIR}/rules_a.das.cpp")
    message(FATAL_ERROR "Set -DNOVA_AOT_GEN_DIR=/path/to/aot_gen containing rules_a.das.cpp")
endif()
if(NOT DEFINED NOVA_DAS_NANO_ARCHIVE OR NOT EXISTS "${NOVA_DAS_NANO_ARCHIVE}")
    message(FATAL_ERROR "Set -DNOVA_DAS_NANO_ARCHIVE=/path/to/libnova_das_nano.a")
endif()
if(NOT DEFINED NOVA_DAS_ISOLATED_OZ_ARCHIVE OR NOT EXISTS "${NOVA_DAS_ISOLATED_OZ_ARCHIVE}")
    message(FATAL_ERROR "Set -DNOVA_DAS_ISOLATED_OZ_ARCHIVE=/path/to/libnova_das_isolated_oz.a")
endif()

# Imported locked prebuilt daScript archives (SHA-256 verified by verify.py).
add_library(nova_das_nano_imp STATIC IMPORTED)
set_target_properties(nova_das_nano_imp PROPERTIES IMPORTED_LOCATION "${NOVA_DAS_NANO_ARCHIVE}")

add_library(nova_das_isolated_oz_imp STATIC IMPORTED)
set_target_properties(nova_das_isolated_oz_imp PROPERTIES IMPORTED_LOCATION "${NOVA_DAS_ISOLATED_OZ_ARCHIVE}")

# ---- Tier A: Standalone Nano AOT bridge (ZERO compiler frontend, -fno-exceptions) ----
add_library(nova_budget_bridge_aot STATIC
    bridge_nano_aot.cpp
    "${NOVA_AOT_GEN_DIR}/rules_a.das.cpp"
)
target_compile_features(nova_budget_bridge_aot PRIVATE cxx_std_20)
target_include_directories(nova_budget_bridge_aot PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(nova_budget_bridge_aot SYSTEM BEFORE PRIVATE
    "${DASCRIPT_DIR}/nano/include"
    "${DASCRIPT_DIR}/include"
    "${NOVA_AOT_GEN_DIR}"
)
target_compile_definitions(nova_budget_bridge_aot PRIVATE
    DAS_NO_ASSERTIONS=1
    SIZE_OF_VOID_P=4
    _EMSCRIPTEN_VER=1
)
target_compile_options(nova_budget_bridge_aot PRIVATE
    ${_nova_size_flags}
    -flto -fvisibility=hidden -mbulk-memory
    -fno-exceptions -fno-rtti -fno-strict-aliasing -fwrapv
    -msimd128 -mnontrapping-fptoint
    -Wno-unused-parameter -Wno-unused-variable -Wno-missing-field-initializers
)
# Keep the generated source name in diagnostics without embedding the staging directory.
set_source_files_properties("${NOVA_AOT_GEN_DIR}/rules_a.das.cpp" PROPERTIES
    COMPILE_OPTIONS "-w;-ffile-prefix-map=${NOVA_AOT_GEN_DIR}=aot_gen")

# ---- Tier B: C40-NoFusion-Oz .nvprog dynamic restore bridge (ZERO compiler frontend) ----
add_library(nova_budget_bridge_nvprog STATIC
    bridge_nvprog_restore.cpp
)
target_compile_features(nova_budget_bridge_nvprog PRIVATE cxx_std_17)
target_include_directories(nova_budget_bridge_nvprog PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(nova_budget_bridge_nvprog SYSTEM PRIVATE
    "${DASCRIPT_DIR}/include"
    "${DASCRIPT_DIR}/3rdparty/fmt/include"
    "${DASCRIPT_DIR}/3rdparty/uriparser/include"
)
target_compile_definitions(nova_budget_bridge_nvprog PRIVATE
    DAS_ENABLE_EXCEPTIONS=1
    DAS_NO_ASSERTIONS=1
    DAS_FUSION=0
    DAS_ENABLE_DYN_INCLUDES=1
    SIZE_OF_VOID_P=4
    _EMSCRIPTEN_VER=1
)
target_compile_options(nova_budget_bridge_nvprog PRIVATE
    -Oz -ffunction-sections -fdata-sections
    -fno-rtti -fwasm-exceptions -msimd128 -mnontrapping-fptoint
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers
)

set(_nova_common_exports
    "_malloc,_free,_nova_b2d_init,_nova_b2d_shutdown,_nova_b2d_load_nvprog,_nova_b2d_step,_nova_b2d_click_button,_nova_b2d_restart,_nova_b2d_trigger_panic,_nova_b2d_render,_nova_b2d_readback_rgba,_nova_b2d_width,_nova_b2d_height,_nova_b2d_snapshot_json,_nova_b2d_last_error"
)

set(_nova_common_link_flags
    --no-entry
    -Oz
    -Wl,--gc-sections
    -Wl,--lto-O2
    -mbulk-memory
    -mnontrapping-fptoint
    -msign-ext
    -sMALLOC=emmalloc
    -sMODULARIZE=1
    -sINVOKE_RUN=0
    -sENVIRONMENT=web
    -sMIN_WEBGL_VERSION=2
    -sMAX_WEBGL_VERSION=2
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=33554432
    -sSTACK_SIZE=2097152
    -sEXIT_RUNTIME=0
    -sASSERTIONS=0
    -sFILESYSTEM=0
    -sEXPORTED_FUNCTIONS=${_nova_common_exports}
    -sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToUTF8,lengthBytesUTF8
)
if(NOVA_BUDGET_USE_LTO)
    list(APPEND _nova_common_link_flags -flto)
endif()

# ---- Tier A Executable: Standalone Nano AOT Release WASM ----
add_executable(nova_budget_2d_aot $<TARGET_OBJECTS:nova_budget_core_obj>)
target_link_libraries(nova_budget_2d_aot PRIVATE
    nova_budget_bridge_aot
    nova_das_nano_imp
    nova_foundation
    nova_scene
    nova_vfx
    nova_ui
    nova_rhi_webgl2
    nova_runtime_2d
)
target_link_options(nova_budget_2d_aot PRIVATE
    ${_nova_common_link_flags}
    # Nano AOT is size-optimized. Merge equivalent functions at LTO and
    # keep inline hints from expanding cold code. Always-inline still applies.
    -Wl,-mllvm,-enable-merge-functions
    -Wl,-mllvm,-enable-newgvn
    -Wl,-mllvm,-inline-threshold=0
    -Wl,-mllvm,-inlinehint-threshold=0
    -sBINARYEN_EXTRA_PASSES=--gufa,--low-memory-unused,-Oz
    -sEXPORT_NAME=createNovaBudget2DAot
    "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_budget_2d_aot.map"
)
set_target_properties(nova_budget_2d_aot PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    SUFFIX ".js"
)
get_filename_component(_nova_em_dir "${CMAKE_CXX_COMPILER}" DIRECTORY)
find_program(_nova_wasm_opt
    NAMES wasm-opt wasm-opt.exe
    HINTS
        "${_nova_em_dir}/../bin"
        "${_nova_em_dir}/../../bin"
        "$ENV{EMSDK}/upstream/bin"
    NO_CMAKE_FIND_ROOT_PATH
)
function(nova_budget_optimize_wasm target)
    if(NOT _nova_wasm_opt)
        return()
    endif()
    set(module "$<TARGET_FILE_DIR:${target}>/${target}.wasm")
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${_nova_wasm_opt}"
            --gufa-optimizing
            --low-memory-unused
            --zero-filled-memory
            -Oz
            --enable-bulk-memory
            --enable-simd
            --enable-nontrapping-float-to-int
            --enable-sign-ext
            --enable-mutable-globals
            ${ARGN}
            "${module}" -o "${module}"
        COMMENT "Running post-link wasm-opt -Oz cleanup pass on ${target}.wasm"
        VERBATIM
    )
endfunction()
nova_budget_optimize_wasm(nova_budget_2d_aot)

# ---- Tier B Executable: C40-NoFusion-Oz .nvprog Dynamic Restore Release WASM ----
add_executable(nova_budget_2d_nvprog $<TARGET_OBJECTS:nova_budget_core_obj>)
target_link_libraries(nova_budget_2d_nvprog PRIVATE
    nova_budget_bridge_nvprog
    nova_das_isolated_oz_imp
    nova_foundation
    nova_scene
    nova_vfx
    nova_ui
    nova_rhi_webgl2
    nova_runtime_2d
)
target_link_options(nova_budget_2d_nvprog PRIVATE
    ${_nova_common_link_flags}
    -fwasm-exceptions
    -sEXPORT_NAME=createNovaBudget2DNvprog
    "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_budget_2d_nvprog.map"
)
set_target_properties(nova_budget_2d_nvprog PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    SUFFIX ".js"
)
nova_budget_optimize_wasm(nova_budget_2d_nvprog --enable-exception-handling)
