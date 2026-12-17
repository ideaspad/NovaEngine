cmake_minimum_required(VERSION 3.22)
project(NovaDaScriptAotEquivalence LANGUAGES C CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)

foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(lib platform/core kernel scene camera/2d rendering/rhi rendering/core rendering/renderer_2d)
    add_subdirectory("${NOVA_ROOT}/engine/${lib}" "engine/${lib}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "dascript_aot requires Emscripten wasm32 (WebGL2)")
endif()
set(NOVA_GPU_BACKEND webgl2)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi/backends/${NOVA_GPU_BACKEND}" "backend_${NOVA_GPU_BACKEND}" EXCLUDE_FROM_ALL)

if(NOT DEFINED DASCRIPT_DIR OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DDASCRIPT_DIR=/path/to/dascript-886801f9")
endif()
if(NOT DEFINED NOVA_STANDALONE_GEN_DIR OR NOT EXISTS "${NOVA_STANDALONE_GEN_DIR}/gameplay.das.cpp")
    message(FATAL_ERROR "Set -DNOVA_STANDALONE_GEN_DIR=/path/to/standalone_gen containing gameplay.das.cpp")
endif()
if(NOT DEFINED NOVA_ASSET_DIR OR NOT EXISTS "${NOVA_ASSET_DIR}/${NOVA_GPU_BACKEND}/aot_assets.hpp")
    message(FATAL_ERROR "Set -DNOVA_ASSET_DIR=/path/to/generated_assets")
endif()
if(NOT DEFINED NOVA_DAS_ARCHIVE_DIR OR NOT EXISTS "${NOVA_DAS_ARCHIVE_DIR}/libnova_das_full.a")
    message(FATAL_ERROR "Set -DNOVA_DAS_ARCHIVE_DIR=/path/to/verified_archives")
endif()

# Generate embedded daslib/builtin.das header out-of-source for the interpreter bridge.
set(NOVA_DAS_GEN_INC "${CMAKE_CURRENT_BINARY_DIR}/das_gen/include")
file(MAKE_DIRECTORY "${NOVA_DAS_GEN_INC}")
set(NOVA_EMBEDDED_BUILTIN_H "${NOVA_DAS_GEN_INC}/nova_embedded_builtin_das.h")
if(NOT EXISTS "${NOVA_EMBEDDED_BUILTIN_H}")
    file(READ "${DASCRIPT_DIR}/daslib/builtin.das" _builtin_hex HEX)
    string(LENGTH "${_builtin_hex}" _builtin_hex_len)
    math(EXPR _builtin_byte_len "${_builtin_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _builtin_csv "${_builtin_hex}")
    file(WRITE "${NOVA_EMBEDDED_BUILTIN_H}"
        "#pragma once\n"
        "#include <stdint.h>\n"
        "static const unsigned char kNovaBuiltinDasBytes[] = {${_builtin_csv}0x00};\n"
        "static const uint32_t kNovaBuiltinDasLen = ${_builtin_byte_len}u;\n"
    )
endif()

# Imported prebuilt locked daScript archives (verified by SHA-256 in verify.py).
add_library(nova_das_uriparser STATIC IMPORTED)
set_target_properties(nova_das_uriparser PROPERTIES IMPORTED_LOCATION "${NOVA_DAS_ARCHIVE_DIR}/libnova_das_uriparser.a")

add_library(nova_das_full STATIC IMPORTED)
set_target_properties(nova_das_full PROPERTIES IMPORTED_LOCATION "${NOVA_DAS_ARCHIVE_DIR}/libnova_das_full.a")

add_library(nova_das_nano STATIC IMPORTED)
set_target_properties(nova_das_nano PROPERTIES IMPORTED_LOCATION "${NOVA_DAS_ARCHIVE_DIR}/libnova_das_nano.a")

# Isolated private interpreter bridge (ONLY this TU sees full daScript headers & exceptions).
add_library(nova_aot_bridge_interp STATIC bridge_interp.cpp)
target_compile_features(nova_aot_bridge_interp PRIVATE cxx_std_20)
target_include_directories(nova_aot_bridge_interp PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_include_directories(nova_aot_bridge_interp SYSTEM PRIVATE
    "${DASCRIPT_DIR}/include"
    "${DASCRIPT_DIR}/3rdparty/fmt/include"
    "${NOVA_DAS_GEN_INC}"
)
target_compile_definitions(nova_aot_bridge_interp PRIVATE
    DAS_ENABLE_EXCEPTIONS=1
    DAS_NO_ASSERTIONS=1
    DAS_FUSION=2
    DAS_ENABLE_DYN_INCLUDES=1
    SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
    DAS_INSTALL_BINDIR="."
    DAS_INSTALL_DATADIR="."
)
target_compile_options(nova_aot_bridge_interp PRIVATE
    -O2 -Wall -Wextra -Werror -fno-rtti -fno-strict-aliasing -fwrapv
    -Wno-unused-parameter -Wno-missing-field-initializers
)
target_compile_definitions(nova_aot_bridge_interp PRIVATE _EMSCRIPTEN_VER=1)
target_compile_options(nova_aot_bridge_interp PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)

# Isolated private Standalone AOT + Nano bridge (ZERO compiler frontend, -fno-exceptions).
add_library(nova_aot_bridge_nano STATIC
    bridge_aot.cpp
    "${NOVA_STANDALONE_GEN_DIR}/gameplay.das.cpp"
)
target_compile_features(nova_aot_bridge_nano PRIVATE cxx_std_20)
target_include_directories(nova_aot_bridge_nano PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# nano/include MUST precede include/ so libDaScriptNano shadows das_config.h and simulate.h.
target_include_directories(nova_aot_bridge_nano SYSTEM BEFORE PRIVATE
    "${DASCRIPT_DIR}/nano/include"
    "${DASCRIPT_DIR}/include"
    "${NOVA_STANDALONE_GEN_DIR}"
)
target_compile_definitions(nova_aot_bridge_nano PRIVATE
    DAS_NO_ASSERTIONS=1
    SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
)
target_compile_options(nova_aot_bridge_nano PRIVATE
    -O2 -fno-exceptions -fno-rtti -fno-strict-aliasing -fwrapv
    -ffunction-sections -fdata-sections
    -Wno-unused-parameter -Wno-unused-variable -Wno-missing-field-initializers
)
set_source_files_properties("${NOVA_STANDALONE_GEN_DIR}/gameplay.das.cpp" PROPERTIES
    COMPILE_OPTIONS "-w"
)
target_compile_definitions(nova_aot_bridge_nano PRIVATE _EMSCRIPTEN_VER=1)
target_compile_options(nova_aot_bridge_nano PRIVATE -msimd128 -mnontrapping-fptoint)

# Shared zero-STL GPU runner object (compiled once with strict zero-STL, -fno-exceptions, -fno-rtti).
set(NOVA_MAIN_SRC "aot_${NOVA_GPU_BACKEND}_main.cpp")
add_library(nova_aot_runner_obj OBJECT "${NOVA_MAIN_SRC}")
target_include_directories(nova_aot_runner_obj PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${NOVA_ASSET_DIR}/${NOVA_GPU_BACKEND}"
    "${NOVA_ROOT}/engine/rendering/rhi/backends/${NOVA_GPU_BACKEND}"
)
target_link_libraries(nova_aot_runner_obj PRIVATE
    nova_renderer_2d
    nova_rhi_${NOVA_GPU_BACKEND}
)
nova_apply_own_target_options(nova_aot_runner_obj)
target_compile_options(nova_aot_runner_obj PRIVATE -ffp-contract=off)

set(TARGET_INTERP dascript_aot_gl_interp)
set(TARGET_AOT dascript_aot_gl_aot)

add_executable(${TARGET_INTERP} $<TARGET_OBJECTS:nova_aot_runner_obj>)
target_link_libraries(${TARGET_INTERP} PRIVATE
    nova_aot_bridge_interp
    nova_das_full
    nova_das_uriparser
    nova_renderer_2d
    nova_rhi_${NOVA_GPU_BACKEND}
)

add_executable(${TARGET_AOT} $<TARGET_OBJECTS:nova_aot_runner_obj>)
target_link_libraries(${TARGET_AOT} PRIVATE
    nova_aot_bridge_nano
    nova_das_nano
    nova_renderer_2d
    nova_rhi_${NOVA_GPU_BACKEND}
)

foreach(tgt ${TARGET_INTERP} ${TARGET_AOT})
    set_target_properties(${tgt} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
endforeach()

target_link_options(${TARGET_INTERP} PRIVATE
    -O1 -fwasm-exceptions -Wl,--gc-sections
    "-Wl,-Map=${CMAKE_BINARY_DIR}/${TARGET_INTERP}.map"
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaAotInterp -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_aot_gl_run,_aot_gl_frame_ptr,_aot_gl_frame_bytes
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2
    -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=2097152
    -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1
)
target_link_options(${TARGET_AOT} PRIVATE
    -O2 -Wl,--gc-sections
    "-Wl,-Map=${CMAKE_BINARY_DIR}/${TARGET_AOT}.map"
    --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaAotNano -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_aot_gl_run,_aot_gl_frame_ptr,_aot_gl_frame_bytes
    -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2
    -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152
    -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1
)
set_target_properties(${TARGET_INTERP} ${TARGET_AOT} PROPERTIES SUFFIX ".js")
