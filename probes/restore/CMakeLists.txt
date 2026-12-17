cmake_minimum_required(VERSION 3.24)
project(NovaRestoreProbe LANGUAGES C CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 1. Public header standalone check: ZERO daScript include paths, ZERO exceptions/RTTI.
add_library(nova_restore_public_check OBJECT public_header_check.cpp)
target_compile_features(nova_restore_public_check PRIVATE cxx_std_20)
target_compile_options(nova_restore_public_check PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)

# 2. Locked upstream daScript targets (out-of-source, unpatched).
include(${CMAKE_CURRENT_SOURCE_DIR}/dascript_restore_targets.cmake)

set(NOVA_RESTORE_WASM_EXPORTS
    "['_nova_alloc','_nova_free','_nova_restore_load','_nova_reset','_nova_step','_nova_read','_nova_layout_info','_nova_serializer_version','_nova_binding_digest_lo','_nova_binding_digest_hi','_nova_compiler_entry_count','_nova_source_read_count','_nova_restore_timing_us','_nova_event_count','_nova_last_event_tick','_nova_last_event_score','_nova_last_event_x','_nova_last_event_world_lo','_nova_last_event_world_hi','_nova_last_event_entity_lo','_nova_last_event_entity_hi','_nova_inject_panic','_nova_test_missing_binding','_nova_shutdown']"
)

# 3. REST-01 Serializer writer (builds both Native x64 CLI and Emscripten wasm32 Node module).
if(EMSCRIPTEN)
    add_executable(nova_restore_writer restore_writer.cpp)
    target_link_options(nova_restore_writer PRIVATE
        -O2
        -fwasm-exceptions
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaRestoreWriter
        -sENVIRONMENT=node
        -sINVOKE_RUN=0
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=33554432
        -sSTACK_SIZE=2097152
        -sEXPORTED_FUNCTIONS=['_nova_writer_serialize_host_a','_nova_writer_get_ptr','_nova_writer_get_len','_nova_writer_get_payload_len','_nova_writer_get_serializer_version','_nova_writer_release']
        -Wl,--gc-sections
    )
elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_executable(nova_restore_writer restore_writer.cpp)
    target_link_options(nova_restore_writer PRIVATE
        -static-libgcc
        -static-libstdc++
        -Wl,--stack,8388608
        -Wl,--gc-sections
    )
else()
    message(FATAL_ERROR "Unsupported toolchain: require MinGW x64 or Emscripten")
endif()
target_compile_features(nova_restore_writer PRIVATE cxx_std_17)
target_compile_options(nova_restore_writer PRIVATE -O2 -Wall -Wextra -fno-rtti)
if(EMSCRIPTEN)
    target_compile_options(nova_restore_writer PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)
elseif(MINGW)
    target_compile_options(nova_restore_writer PRIVATE -fexceptions -msse2)
endif()
target_link_libraries(nova_restore_writer PRIVATE nova_das_full)

# Helper for reader shell targets (C30 full-library & C40 isolated reader).
function(nova_add_restore_reader target_name export_name das_lib opt_flag)
    if(EMSCRIPTEN)
        add_executable(${target_name} restore_reader.cpp)
        target_link_options(${target_name} PRIVATE
            ${opt_flag}
            -fwasm-exceptions
            -sMODULARIZE=1
            -sEXPORT_NAME=${export_name}
            -sENVIRONMENT=node
            -sINVOKE_RUN=0
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=33554432
            -sSTACK_SIZE=2097152
            -sEXPORTED_FUNCTIONS=${NOVA_RESTORE_WASM_EXPORTS}
            -Wl,--gc-sections
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map
        )
    elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        add_library(${target_name} SHARED restore_reader.cpp)
        set_target_properties(${target_name} PROPERTIES PREFIX "")
        target_link_options(${target_name} PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,--gc-sections
            -Wl,--no-insert-timestamp
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${target_name}.map
        )
    endif()
    target_compile_features(${target_name} PRIVATE cxx_std_17)
    target_compile_options(${target_name} PRIVATE ${opt_flag} -Wall -Wextra -fno-rtti)
    if(EMSCRIPTEN)
        target_compile_options(${target_name} PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)
    elseif(MINGW)
        target_compile_options(${target_name} PRIVATE -fexceptions -msse2)
    endif()
    target_link_libraries(${target_name} PRIVATE ${das_lib})
endfunction()

# 4. C30 Full-library restore shell (links full nova_das_full, no .das source files).
nova_add_restore_reader(nova_restore_full createNovaRestoreFull nova_das_full -O2)
target_compile_definitions(nova_restore_full PRIVATE NOVA_RESTORE_FULL_SHELL=1)

# 5. C40 Isolated reader shell (compiler frontend & unused modules stripped, DAS_FUSION=2, -O2).
nova_add_restore_reader(nova_restore_isolated createNovaRestoreIsolated nova_das_isolated_reader -O2)

# 6. C40 single-factor sensitivity shells (WASM only):
#    - nova_restore_isolated_nofusion : DAS_FUSION=0, -O2
#    - nova_restore_isolated_oz       : DAS_FUSION=0, -Oz
if(EMSCRIPTEN)
    nova_add_restore_reader(nova_restore_isolated_nofusion createNovaRestoreIsolatedNoFusion nova_das_isolated_nofusion -O2)
    nova_add_restore_reader(nova_restore_isolated_oz createNovaRestoreIsolatedOz nova_das_isolated_oz -Oz)
endif()
