# Builds locked, unpatched upstream daScript (commit 886801f9d006a878deb83de86f73f02545459338)
# cleanly out-of-source for both MinGW GCC (Windows x64) and Emscripten (wasm32),
# without modifying or writing any build artifacts into DASCRIPT_DIR.
#
# Rationale: upstream CMakeCommon.txt's WIN32 branch assumes MSVC whenever the compiler
# is not Clang, passing /MP /W4 /arch:AVX2 /Z7 -bigobj to MinGW g++ 15.1.0.
# All source lists below mirror upstream CMakeLists.txt and nano/sources.cmake verbatim.

include_guard(GLOBAL)

if(NOT DEFINED DASCRIPT_DIR OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DDASCRIPT_DIR=/path/to/dascript-886801f9")
endif()
if(NOT EXISTS "${DASCRIPT_DIR}/daslib/builtin.das")
    message(FATAL_ERROR "Missing locked daScript builtin script: ${DASCRIPT_DIR}/daslib/builtin.das")
endif()
if(NOT EXISTS "${DASCRIPT_DIR}/nano/sources.cmake")
    message(FATAL_ERROR "Missing locked daScript nano sources list: ${DASCRIPT_DIR}/nano/sources.cmake")
endif()
if(NOT EMSCRIPTEN AND NOT (MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8))
    message(FATAL_ERROR "dascript_targets.cmake requires Emscripten (wasm32) or MinGW x64")
endif()

# Generate empty external module hooks in our out-of-source build directory.
set(NOVA_DAS_GEN_INC "${CMAKE_CURRENT_BINARY_DIR}/das_gen/include")
file(MAKE_DIRECTORY "${NOVA_DAS_GEN_INC}/modules")
foreach(_inc external_resolve.inc external_need.inc external_declare.inc external_pull.inc)
    if(NOT EXISTS "${NOVA_DAS_GEN_INC}/modules/${_inc}")
        file(WRITE "${NOVA_DAS_GEN_INC}/modules/${_inc}" "")
    endif()
endforeach()
unset(_inc)

# Embed locked daslib/builtin.das (required at runtime by interpreter in commit 886801f9)
# into a C byte array in our out-of-source build dir, so both Native and WASM interpreter
# shells are self-contained and account for builtin.das honestly in binary size.
set(NOVA_EMBEDDED_BUILTIN_H "${NOVA_DAS_GEN_INC}/nova_embedded_builtin_das.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${DASCRIPT_DIR}/daslib/builtin.das")
if(NOT EXISTS "${NOVA_EMBEDDED_BUILTIN_H}" OR "${DASCRIPT_DIR}/daslib/builtin.das" IS_NEWER_THAN "${NOVA_EMBEDDED_BUILTIN_H}")
    file(READ "${DASCRIPT_DIR}/daslib/builtin.das" _builtin_hex HEX)
    string(LENGTH "${_builtin_hex}" _builtin_hex_len)
    math(EXPR _builtin_byte_len "${_builtin_hex_len} / 2")
    if(_builtin_byte_len EQUAL 0)
        message(FATAL_ERROR "Empty builtin.das at ${DASCRIPT_DIR}/daslib/builtin.das")
    endif()
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _builtin_csv "${_builtin_hex}")
    file(WRITE "${NOVA_EMBEDDED_BUILTIN_H}"
        "#pragma once\n"
        "#include <stdint.h>\n"
        "static const unsigned char kNovaBuiltinDasBytes[] = {${_builtin_csv}0x00};\n"
        "static const uint32_t kNovaBuiltinDasLen = ${_builtin_byte_len}u;\n"
    )
    unset(_builtin_hex)
    unset(_builtin_hex_len)
    unset(_builtin_byte_len)
    unset(_builtin_csv)
endif()

# Common vendor compiler flags (upstream C++ code only; never applied to Nova own headers).
set(NOVA_DAS_VENDOR_CXX_FLAGS
    -fno-strict-aliasing
    -fwrapv
    -Wno-invalid-offsetof
    -Wno-ignored-attributes
    -Wno-deprecated-declarations
    -Wno-unused-parameter
    -Wno-unused-variable
    -Wno-missing-field-initializers
    -Wno-builtin-macro-redefined
    -D__DATE__="redacted"
    -D__TIME__="redacted"
    -D__TIMESTAMP__="redacted"
)

if(EMSCRIPTEN)
    list(APPEND NOVA_DAS_VENDOR_CXX_FLAGS
        -msimd128
        -mnontrapping-fptoint
        -Wno-unused-command-line-argument
        -Wno-ignored-pragmas
    )
elseif(MINGW)
    list(APPEND NOVA_DAS_VENDOR_CXX_FLAGS
        -msse2
        -Wa,-mbig-obj
        -Wno-class-memaccess
        -Wno-unused-but-set-variable
        -Wno-sign-compare
        -Wno-switch
        -Wno-type-limits
        -Wno-stringop-overflow
        -Wno-format-truncation
        -Wno-array-bounds
        -Wno-restrict
    )
endif()

# ---------------------------------------------------------------------------
# 1. libUriParser (needed by libDaScript_runtime)
# ---------------------------------------------------------------------------
set(NOVA_URIPARSER_SRCS
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriCommon.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriCompare.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriEscape.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriFile.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriIp4.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriIp4Base.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriNormalize.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriNormalizeBase.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriParse.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriParseBase.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriQuery.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriRecompose.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriResolve.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriShorten.c
    ${DASCRIPT_DIR}/3rdparty/uriparser/src/UriMemory.c
)
add_library(nova_das_uriparser STATIC ${NOVA_URIPARSER_SRCS})
set_target_properties(nova_das_uriparser PROPERTIES C_EXTENSIONS OFF)
target_compile_definitions(nova_das_uriparser PUBLIC URIPARSER_BUILD_CHAR URI_STATIC_BUILD)
target_include_directories(nova_das_uriparser PUBLIC "${DASCRIPT_DIR}/3rdparty/uriparser/include")
target_compile_options(nova_das_uriparser PRIVATE -O2 -w -ffunction-sections -fdata-sections)

# ---------------------------------------------------------------------------
# 2. Full libDaScript (runtime + compiler/interpreter)
# ---------------------------------------------------------------------------
set(NOVA_DAS_RUNTIME_SRCS
    ${DASCRIPT_DIR}/src/ast/ast.cpp
    ${DASCRIPT_DIR}/src/ast/ast_dispatch.cpp
    ${DASCRIPT_DIR}/src/ast/ast_const_visitor.cpp
    ${DASCRIPT_DIR}/src/ast/ast_interop.cpp
    ${DASCRIPT_DIR}/src/ast/ast_tls.cpp
    ${DASCRIPT_DIR}/src/ast/ast_typedecl.cpp
    ${DASCRIPT_DIR}/src/ast/ast_module.cpp
    ${DASCRIPT_DIR}/src/ast/ast_hot_reload.cpp
    ${DASCRIPT_DIR}/src/ast/ast_print.cpp
    ${DASCRIPT_DIR}/src/ast/ast_program.cpp
    ${DASCRIPT_DIR}/src/ast/ast_gc_collect.cpp
    ${DASCRIPT_DIR}/src/ast/ast_annotations.cpp
    ${DASCRIPT_DIR}/src/ast/ast_debug_info_helper.cpp
    ${DASCRIPT_DIR}/src/ast/ast_handle.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_misc_types.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_runtime.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_runtime_sort.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_runtime_lockcheck.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_vector.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_vector_ctor.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_array.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_math.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_string.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_rtti.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_uriparser.cpp
    ${DASCRIPT_DIR}/src/builtin/jit_runtime.cpp
    ${DASCRIPT_DIR}/src/builtin/module_jit.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_fio.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_dasbind.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_debugger.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_jobque.cpp
    ${DASCRIPT_DIR}/src/misc/env_cfg.cpp
    ${DASCRIPT_DIR}/src/misc/das_common.cpp
    ${DASCRIPT_DIR}/src/misc/gc_node.cpp
    ${DASCRIPT_DIR}/src/misc/globals.cpp
    ${DASCRIPT_DIR}/src/misc/hal.cpp
    ${DASCRIPT_DIR}/src/misc/sysos.cpp
    ${DASCRIPT_DIR}/src/misc/string_writer.cpp
    ${DASCRIPT_DIR}/src/misc/luau_float2string.cpp
    ${DASCRIPT_DIR}/src/misc/memory_model.cpp
    ${DASCRIPT_DIR}/src/misc/job_que.cpp
    ${DASCRIPT_DIR}/src/misc/jobserver.cpp
    ${DASCRIPT_DIR}/src/misc/handle_registry.cpp
    ${DASCRIPT_DIR}/src/misc/free_list.cpp
    ${DASCRIPT_DIR}/src/misc/alloc_tracker.cpp
    ${DASCRIPT_DIR}/src/misc/alloc_tracker_fast_stack.cpp
    ${DASCRIPT_DIR}/src/misc/lexer_alloc_track.cpp
    ${DASCRIPT_DIR}/src/misc/uric.cpp
    ${DASCRIPT_DIR}/src/misc/format.cpp
    ${DASCRIPT_DIR}/src/hal/performance_time.cpp
    ${DASCRIPT_DIR}/src/hal/debug_break.cpp
    ${DASCRIPT_DIR}/src/hal/crash_handler.cpp
    ${DASCRIPT_DIR}/src/hal/project_specific.cpp
    ${DASCRIPT_DIR}/src/hal/project_specific_file_info.cpp
    ${DASCRIPT_DIR}/src/hal/project_specific_crash_handler.cpp
    ${DASCRIPT_DIR}/src/hal/wasm_thread_malloc.cpp
    ${DASCRIPT_DIR}/src/simulate/hash.cpp
    ${DASCRIPT_DIR}/src/simulate/debug_info.cpp
    ${DASCRIPT_DIR}/src/simulate/debug_info_fs.cpp
    ${DASCRIPT_DIR}/src/simulate/runtime_string.cpp
    ${DASCRIPT_DIR}/src/simulate/escape_string.cpp
    ${DASCRIPT_DIR}/src/simulate/runtime_iterator.cpp
    ${DASCRIPT_DIR}/src/simulate/runtime_array.cpp
    ${DASCRIPT_DIR}/src/simulate/runtime_table.cpp
    ${DASCRIPT_DIR}/src/simulate/runtime_profile.cpp
    ${DASCRIPT_DIR}/src/simulate/standalone_ctx_utils.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_exceptions.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_gc.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_gc_pod.cpp
    ${DASCRIPT_DIR}/src/simulate/builtin_array_ops.cpp
    ${DASCRIPT_DIR}/src/simulate/builtin_runtime_ops.cpp
    ${DASCRIPT_DIR}/src/simulate/aot_library.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_tracking.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_node_base.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fn_hash.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_instrument.cpp
    ${DASCRIPT_DIR}/src/simulate/annotation_arguments.cpp
    ${DASCRIPT_DIR}/src/simulate/heap.cpp
    ${DASCRIPT_DIR}/src/simulate/name_lookup.cpp
    ${DASCRIPT_DIR}/src/simulate/data_walker.cpp
    ${DASCRIPT_DIR}/src/simulate/debug_print.cpp
    ${DASCRIPT_DIR}/src/simulate/json_print.cpp
    ${DASCRIPT_DIR}/src/runtime/context.cpp
    ${DASCRIPT_DIR}/src/simulate/json_scan.cpp
    ${DASCRIPT_DIR}/src/simulate/bin_serializer.cpp
)

set(NOVA_DAS_COMPILER_SRCS
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op1.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op1_return.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_ptrfdr.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_set.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_bool.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_bin.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_vec.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_set_vec.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_bool_vec.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_bin_vec.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_op2_scalar_vec.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_at.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_at_array.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_ptr_at.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_widen.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_tableindex.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_tablewithhash.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_misc_copy.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_call1.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_call2.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_fusion_if.cpp
    ${DASCRIPT_DIR}/src/parser/ds_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds_lexer.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_lexer.cpp
    ${DASCRIPT_DIR}/src/parser/parser_impl.cpp
    ${DASCRIPT_DIR}/src/ast/ast_parse.cpp
    ${DASCRIPT_DIR}/src/ast/ast_simulate.cpp
    ${DASCRIPT_DIR}/src/ast/ast_link.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_try_catch.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_visit.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_container_nodes.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_print.cpp
    ${DASCRIPT_DIR}/src/ast/ast_compile_modules.cpp
    ${DASCRIPT_DIR}/src/ast/ast_optimize.cpp
    ${DASCRIPT_DIR}/src/ast/ast_const_folding.cpp
    ${DASCRIPT_DIR}/src/ast/ast_effects.cpp
    ${DASCRIPT_DIR}/src/ast/ast_block_folding.cpp
    ${DASCRIPT_DIR}/src/ast/ast_bound_check_elision.cpp
    ${DASCRIPT_DIR}/src/ast/ast_unused.cpp
    ${DASCRIPT_DIR}/src/ast/ast_lint.cpp
    ${DASCRIPT_DIR}/src/ast/dyn_modules.cpp
    ${DASCRIPT_DIR}/src/misc/daScriptC.cpp
    ${DASCRIPT_DIR}/src/misc/daslang_driver.cpp
    ${DASCRIPT_DIR}/src/builtin/modules.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type_report.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type_function.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type_helper.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type_op.cpp
    ${DASCRIPT_DIR}/src/ast/ast_infer_type_make.cpp
    ${DASCRIPT_DIR}/src/ast/ast_derive_alias.cpp
    ${DASCRIPT_DIR}/src/ast/ast_gc_report.cpp
    ${DASCRIPT_DIR}/src/ast/ast_generate.cpp
    ${DASCRIPT_DIR}/src/ast/ast_inscope_pod.cpp
    ${DASCRIPT_DIR}/src/ast/ast_escape_analysis.cpp
    ${DASCRIPT_DIR}/src/ast/ast_cfg.cpp
    ${DASCRIPT_DIR}/src/ast/ast_dse.cpp
    ${DASCRIPT_DIR}/src/ast/ast_sink.cpp
    ${DASCRIPT_DIR}/src/ast/ast_cse.cpp
    ${DASCRIPT_DIR}/src/ast/ast_devirtualize.cpp
    ${DASCRIPT_DIR}/src/ast/ast_inline.cpp
    ${DASCRIPT_DIR}/src/ast/ast_generate_typed.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_flags.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_annotations.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_annotations_1.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_annotations_2.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_annotations_3.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_adapters.cpp
    ${DASCRIPT_DIR}/src/simulate/fs_file_info.cpp
    ${DASCRIPT_DIR}/src/ast/ast_visitor.cpp
    ${DASCRIPT_DIR}/src/ast/ast_match.cpp
    ${DASCRIPT_DIR}/src/ast/ast_same.cpp
    ${DASCRIPT_DIR}/src/ast/ast_file_access.cpp
    ${DASCRIPT_DIR}/src/ast/ast_logic_annotation.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_serialize.cpp
    ${DASCRIPT_DIR}/src/builtin/ast_serialize_coder.cpp
    ${DASCRIPT_DIR}/src/ast/ast_allocate_stack.cpp
    ${DASCRIPT_DIR}/src/ast/ast_export.cpp
    ${DASCRIPT_DIR}/src/misc/dep_recorder.cpp
    ${DASCRIPT_DIR}/src/misc/network.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_network.cpp
)

set_source_files_properties(
    "${DASCRIPT_DIR}/src/parser/ds_parser.cpp"
    "${DASCRIPT_DIR}/src/parser/ds_lexer.cpp"
    "${DASCRIPT_DIR}/src/parser/ds2_parser.cpp"
    "${DASCRIPT_DIR}/src/parser/ds2_lexer.cpp"
    PROPERTIES COMPILE_OPTIONS "-w"
)

add_library(nova_das_full STATIC ${NOVA_DAS_RUNTIME_SRCS} ${NOVA_DAS_COMPILER_SRCS})
set_target_properties(nova_das_full PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(nova_das_full PUBLIC cxx_std_17)
target_include_directories(nova_das_full PUBLIC
    "${DASCRIPT_DIR}/include"
    "${DASCRIPT_DIR}/3rdparty/fmt/include"
    "${NOVA_DAS_GEN_INC}"
)
target_include_directories(nova_das_full PRIVATE
    "${DASCRIPT_DIR}/3rdparty/uriparser/include"
    "${DASCRIPT_DIR}/3rdparty/fast_float/include"
)
target_compile_definitions(nova_das_full PUBLIC
    DAS_ENABLE_EXCEPTIONS=1
    DAS_NO_ASSERTIONS=1
    DAS_FUSION=2
    DAS_ENABLE_DYN_INCLUDES=1
    SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
    DAS_INSTALL_BINDIR="."
    DAS_INSTALL_DATADIR="."
)
if(EMSCRIPTEN)
    target_compile_definitions(nova_das_full PUBLIC _EMSCRIPTEN_VER=1)
    # Use native Wasm EH (-fwasm-exceptions): Emscripten JS -fexceptions invoke_* trampolines
    # cannot pass v128 (vec4f from -msimd128) across the Wasm<->JS boundary.
    target_compile_options(nova_das_full PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-fwasm-exceptions>)
elseif(MINGW)
    target_compile_definitions(nova_das_full PUBLIC _CRT_SECURE_NO_WARNINGS=1 _USE_MATH_DEFINES=1)
    target_compile_options(nova_das_full PUBLIC
        $<$<COMPILE_LANGUAGE:CXX>:-fexceptions>
        "SHELL:-include \"${CMAKE_CURRENT_LIST_DIR}/mingw_aligned_alloc.hpp\""
    )
endif()
target_compile_options(nova_das_full PRIVATE
    -O2
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    -ffunction-sections
    -fdata-sections
    $<$<COMPILE_LANGUAGE:CXX>:${NOVA_DAS_VENDOR_CXX_FLAGS}>
)
target_link_libraries(nova_das_full PRIVATE nova_das_uriparser)
if(MINGW)
    target_link_libraries(nova_das_full PRIVATE dbghelp ws2_32 mswsock advapi32 rpcrt4)
endif()

# ---------------------------------------------------------------------------
# 3. Host daslang CLI (MinGW x64 only, used to run utils/aot/main.das -- -ctx)
# ---------------------------------------------------------------------------
if(NOT EMSCRIPTEN)
    add_executable(nova_daslang_host "${DASCRIPT_DIR}/utils/daslang/main.cpp")
    set_target_properties(nova_daslang_host PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_features(nova_daslang_host PRIVATE cxx_std_17)
    target_include_directories(nova_daslang_host PRIVATE
        "${DASCRIPT_DIR}/utils/daslang"
        "${NOVA_DAS_GEN_INC}"
    )
    target_link_libraries(nova_daslang_host PRIVATE nova_das_full)
    target_compile_options(nova_daslang_host PRIVATE
        -O2
        -fno-rtti
        -ffunction-sections
        -fdata-sections
        ${NOVA_DAS_VENDOR_CXX_FLAGS}
    )
    target_link_options(nova_daslang_host PRIVATE
        -Wl,--stack,8388608
        -Wl,--gc-sections
        -Wl,--no-insert-timestamp
        -static-libgcc
        -static-libstdc++
    )
endif()

# ---------------------------------------------------------------------------
# 4. libDaScriptNano (minimal runtime; nano/include MUST precede include/)
# ---------------------------------------------------------------------------
set(DASLANG_NANO_ROOT "${DASCRIPT_DIR}")
set(NANO_SOURCES_DIR "${DASCRIPT_DIR}/nano")
include("${DASCRIPT_DIR}/nano/sources.cmake")
if(NOT NANO_OWN_SRC OR NOT NANO_SHARED_SRC)
    message(FATAL_ERROR "daScript nano/sources.cmake did not populate NANO_OWN_SRC and NANO_SHARED_SRC")
endif()

add_library(nova_das_nano STATIC ${NANO_OWN_SRC} ${NANO_SHARED_SRC})
set_target_properties(nova_das_nano PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(nova_das_nano PUBLIC cxx_std_17)
target_include_directories(nova_das_nano BEFORE PUBLIC
    "${DASCRIPT_DIR}/nano/include"
    "${DASCRIPT_DIR}/include"
)
target_compile_definitions(nova_das_nano PUBLIC
    DAS_NO_ASSERTIONS=1
    SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
)
if(EMSCRIPTEN)
    target_compile_definitions(nova_das_nano PUBLIC _EMSCRIPTEN_VER=1)
elseif(MINGW)
    target_compile_options(nova_das_nano PUBLIC
        "SHELL:-include \"${CMAKE_CURRENT_LIST_DIR}/mingw_aligned_alloc.hpp\""
    )
endif()
target_compile_options(nova_das_nano PRIVATE
    -O2
    $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    -ffunction-sections
    -fdata-sections
    $<$<COMPILE_LANGUAGE:CXX>:${NOVA_DAS_VENDOR_CXX_FLAGS}>
)
