# Out-of-source CMake targets for TASK-001-08 (FR-001-08 / TEST-001-08, REST-01..03).
# Builds locked, unpatched upstream daScript (commit 886801f9d006a878deb83de86f73f02545459338)
# cleanly out-of-source for both MinGW GCC (Windows x64) and Emscripten (wasm32).
#
# Provides:
#   1. nova_das_full             : Full libDaScript (for writer & C30 full-library restore shell)
#   2. nova_das_isolated_reader  : Stripped reader library omitting parser/lexer/compiler frontend
#                                  and unused builtin modules (for C40 isolated reader shell)

if(NOT EMSCRIPTEN AND NOT MINGW)
    message(FATAL_ERROR "dascript_restore_targets.cmake requires Emscripten or MinGW toolchain")
endif()

get_filename_component(_nova_restore_src_real "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
get_filename_component(_nova_restore_bin_real "${CMAKE_CURRENT_BINARY_DIR}" REALPATH)
cmake_path(IS_PREFIX _nova_restore_src_real "${_nova_restore_bin_real}" NORMALIZE _nova_restore_in_source)
cmake_path(IS_PREFIX _nova_restore_bin_real "${_nova_restore_src_real}" NORMALIZE _nova_restore_is_ancestor)
if(_nova_restore_in_source OR _nova_restore_is_ancestor)
    message(FATAL_ERROR "Out-of-source build directory required; CMAKE_CURRENT_BINARY_DIR cannot be inside or an ancestor of ${CMAKE_CURRENT_SOURCE_DIR}")
endif()

if(NOT DEFINED DASCRIPT_DIR OR "${DASCRIPT_DIR}" STREQUAL "" OR NOT IS_DIRECTORY "${DASCRIPT_DIR}" OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Set -DDASCRIPT_DIR=/path/to/dascript-886801f9")
endif()
if(NOT EXISTS "${DASCRIPT_DIR}/include/daScript/daScript.h" OR NOT EXISTS "${DASCRIPT_DIR}/daslib/builtin.das")
    message(FATAL_ERROR "DASCRIPT_DIR is missing required upstream files (include/daScript/daScript.h or daslib/builtin.das): ${DASCRIPT_DIR}")
endif()

set(NOVA_DAS_GEN_INC "${CMAKE_CURRENT_BINARY_DIR}/das_gen/include")
file(MAKE_DIRECTORY "${NOVA_DAS_GEN_INC}/modules")
foreach(_inc external_resolve.inc external_need.inc external_declare.inc external_pull.inc)
    if(NOT EXISTS "${NOVA_DAS_GEN_INC}/modules/${_inc}")
        file(WRITE "${NOVA_DAS_GEN_INC}/modules/${_inc}" "")
    endif()
endforeach()

# Embed locked daslib/builtin.das ONLY for the offline serializer writer (restore_writer.cpp).
# Neither C30 nor C40 includes this header or embeds any .das source file.
set(NOVA_EMBEDDED_BUILTIN_H "${NOVA_DAS_GEN_INC}/nova_embedded_builtin_das.h")
if(NOT EXISTS "${NOVA_EMBEDDED_BUILTIN_H}")
    file(READ "${DASCRIPT_DIR}/daslib/builtin.das" _builtin_hex HEX)
    string(LENGTH "${_builtin_hex}" _builtin_hex_len)
    math(EXPR _builtin_hex_rem "${_builtin_hex_len} % 2")
    if(_builtin_hex_len EQUAL 0 OR NOT _builtin_hex_rem EQUAL 0)
        message(FATAL_ERROR "Invalid or empty daslib/builtin.das at ${DASCRIPT_DIR}/daslib/builtin.das")
    endif()
    math(EXPR _builtin_byte_len "${_builtin_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _builtin_csv "${_builtin_hex}")
    set(_builtin_tmp "${NOVA_EMBEDDED_BUILTIN_H}.tmp")
    file(WRITE "${_builtin_tmp}"
        "#pragma once\n"
        "#include <stdint.h>\n"
        "static const unsigned char kNovaBuiltinDasBytes[] = {${_builtin_csv}0x00};\n"
        "static const uint32_t kNovaBuiltinDasLen = ${_builtin_byte_len}u;\n"
    )
    file(RENAME "${_builtin_tmp}" "${NOVA_EMBEDDED_BUILTIN_H}")
endif()

set(NOVA_MINGW_COMPAT_H "${CMAKE_CURRENT_SOURCE_DIR}/../script/mingw_aligned_alloc.hpp")
if(MINGW AND NOT EXISTS "${NOVA_MINGW_COMPAT_H}")
    message(FATAL_ERROR "Missing required MinGW compatibility header: ${NOVA_MINGW_COMPAT_H}")
endif()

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
# 1. libUriParser (needed by full libDaScript)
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
target_compile_definitions(nova_das_uriparser PUBLIC URIPARSER_BUILD_CHAR URI_STATIC_BUILD)
target_include_directories(nova_das_uriparser PUBLIC "${DASCRIPT_DIR}/3rdparty/uriparser/include")
target_compile_options(nova_das_uriparser PRIVATE -O2 -w)

# ---------------------------------------------------------------------------
# Source Partitioning (mirrors upstream CMakeLists.txt verbatim)
# ---------------------------------------------------------------------------
set(NOVA_DAS_CORE_RUNTIME_SRCS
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
    ${DASCRIPT_DIR}/src/misc/env_cfg.cpp
    ${DASCRIPT_DIR}/src/misc/das_common.cpp
    ${DASCRIPT_DIR}/src/misc/gc_node.cpp
    ${DASCRIPT_DIR}/src/misc/globals.cpp
    ${DASCRIPT_DIR}/src/misc/hal.cpp
    ${DASCRIPT_DIR}/src/misc/sysos.cpp
    ${DASCRIPT_DIR}/src/misc/string_writer.cpp
    ${DASCRIPT_DIR}/src/misc/luau_float2string.cpp
    ${DASCRIPT_DIR}/src/misc/memory_model.cpp
    ${DASCRIPT_DIR}/src/misc/handle_registry.cpp
    ${DASCRIPT_DIR}/src/misc/free_list.cpp
    ${DASCRIPT_DIR}/src/misc/alloc_tracker.cpp
    ${DASCRIPT_DIR}/src/misc/alloc_tracker_fast_stack.cpp
    ${DASCRIPT_DIR}/src/misc/lexer_alloc_track.cpp
    ${DASCRIPT_DIR}/src/misc/format.cpp
    ${DASCRIPT_DIR}/src/misc/dep_recorder.cpp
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

set(NOVA_DAS_OPTIONAL_MODULES_SRCS
    ${DASCRIPT_DIR}/src/builtin/module_builtin_uriparser.cpp
    ${DASCRIPT_DIR}/src/builtin/module_jit.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_dasbind.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_jobque.cpp
    ${DASCRIPT_DIR}/src/misc/job_que.cpp
    ${DASCRIPT_DIR}/src/misc/jobserver.cpp
    ${DASCRIPT_DIR}/src/misc/uric.cpp
    ${DASCRIPT_DIR}/src/misc/network.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_network.cpp
)

set(NOVA_DAS_FUSION_SRCS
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
)

set(NOVA_DAS_RESTORE_SIM_SRCS
    ${DASCRIPT_DIR}/src/builtin/module_builtin_ast_serialize.cpp
    ${DASCRIPT_DIR}/src/builtin/ast_serialize_coder.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_fio.cpp
    ${DASCRIPT_DIR}/src/builtin/module_builtin_debugger.cpp
    ${DASCRIPT_DIR}/src/builtin/jit_runtime.cpp
    ${DASCRIPT_DIR}/src/ast/ast_simulate.cpp
    ${DASCRIPT_DIR}/src/ast/ast_link.cpp
    ${DASCRIPT_DIR}/src/ast/ast_match.cpp
    ${DASCRIPT_DIR}/src/ast/ast_const_folding.cpp
    ${DASCRIPT_DIR}/src/ast/ast_allocate_stack.cpp
    ${DASCRIPT_DIR}/src/ast/ast_export.cpp
    ${DASCRIPT_DIR}/src/ast/ast_visitor.cpp
    ${DASCRIPT_DIR}/src/ast/ast_same.cpp
    ${DASCRIPT_DIR}/src/ast/ast_file_access.cpp
    ${DASCRIPT_DIR}/src/ast/ast_logic_annotation.cpp
    ${DASCRIPT_DIR}/src/ast/dyn_modules.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_try_catch.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_visit.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_container_nodes.cpp
    ${DASCRIPT_DIR}/src/simulate/simulate_print.cpp
    ${DASCRIPT_DIR}/src/simulate/fs_file_info.cpp
)

# Stripped compiler frontend & parser/lexer/type-inference/optimizer/AST-reflection modules.
set(NOVA_DAS_FRONTEND_SRCS
    ${DASCRIPT_DIR}/src/parser/ds_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds_lexer.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_lexer.cpp
    ${DASCRIPT_DIR}/src/parser/parser_impl.cpp
    ${DASCRIPT_DIR}/src/ast/ast_parse.cpp
    ${DASCRIPT_DIR}/src/ast/ast_compile_modules.cpp
    ${DASCRIPT_DIR}/src/ast/ast_optimize.cpp
    ${DASCRIPT_DIR}/src/ast/ast_effects.cpp
    ${DASCRIPT_DIR}/src/ast/ast_block_folding.cpp
    ${DASCRIPT_DIR}/src/ast/ast_bound_check_elision.cpp
    ${DASCRIPT_DIR}/src/ast/ast_unused.cpp
    ${DASCRIPT_DIR}/src/ast/ast_lint.cpp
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
)

set_source_files_properties(
    ${DASCRIPT_DIR}/src/parser/ds_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds_lexer.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_parser.cpp
    ${DASCRIPT_DIR}/src/parser/ds2_lexer.cpp
    PROPERTIES COMPILE_OPTIONS "-w"
)

function(nova_configure_das_lib target_name fusion_level opt_flag)
    if(NOT fusion_level MATCHES "^[012]$")
        message(FATAL_ERROR "Invalid fusion_level '${fusion_level}' for target ${target_name}; expected 0, 1, or 2")
    endif()
    if(NOT opt_flag MATCHES "^-O[0123sz]$")
        message(FATAL_ERROR "Invalid opt_flag '${opt_flag}' for target ${target_name}")
    endif()
    target_compile_features(${target_name} PUBLIC cxx_std_17)
    target_include_directories(${target_name} PUBLIC
        "${DASCRIPT_DIR}/include"
        "${DASCRIPT_DIR}/3rdparty/fmt/include"
        "${NOVA_DAS_GEN_INC}"
    )
    target_include_directories(${target_name} PRIVATE
        "${DASCRIPT_DIR}/3rdparty/uriparser/include"
        "${DASCRIPT_DIR}/3rdparty/fast_float/include"
    )
    target_compile_definitions(${target_name} PUBLIC
        DAS_ENABLE_EXCEPTIONS=1
        DAS_NO_ASSERTIONS=1
        DAS_FUSION=${fusion_level}
        DAS_ENABLE_DYN_INCLUDES=1
        SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
        DAS_INSTALL_BINDIR="."
        DAS_INSTALL_DATADIR="."
    )
    if(EMSCRIPTEN)
        target_compile_definitions(${target_name} PUBLIC _EMSCRIPTEN_VER=1)
        target_compile_options(${target_name} PUBLIC -fwasm-exceptions)
    elseif(MINGW)
        target_compile_definitions(${target_name} PUBLIC _CRT_SECURE_NO_WARNINGS=1 _USE_MATH_DEFINES=1)
        target_compile_options(${target_name} PUBLIC -fexceptions -include "${NOVA_MINGW_COMPAT_H}")
    endif()
    target_compile_options(${target_name} PRIVATE
        ${opt_flag}
        -fno-rtti
        -ffunction-sections
        -fdata-sections
        ${NOVA_DAS_VENDOR_CXX_FLAGS}
    )
    if(MINGW)
        target_link_libraries(${target_name} PUBLIC dbghelp ws2_32 mswsock advapi32 rpcrt4)
    endif()
endfunction()

# ---------------------------------------------------------------------------
# 2. Full libDaScript (for writer & C30 full-library restore shell)
# ---------------------------------------------------------------------------
add_library(nova_das_full STATIC
    ${NOVA_DAS_CORE_RUNTIME_SRCS}
    ${NOVA_DAS_OPTIONAL_MODULES_SRCS}
    ${NOVA_DAS_FUSION_SRCS}
    ${NOVA_DAS_RESTORE_SIM_SRCS}
    ${NOVA_DAS_FRONTEND_SRCS}
)
nova_configure_das_lib(nova_das_full 2 -O2)
target_link_libraries(nova_das_full PUBLIC nova_das_uriparser)

# ---------------------------------------------------------------------------
# 3. Isolated reader libDaScript (C40: compiler frontend & optional modules stripped)
#    Note: On Emscripten (wasm-ld), --gc-sections eliminates unreachable ConstFolding
#    methods inside ast_const_folding.cpp.o (only spendFoldingLoopBudget is live).
#    MinGW GNU ld resolves dead-section relocations in ast_const_folding.cpp.obj
#    before --gc-sections, requiring the 4 non-parser AST helper TUs below at link
#    time (which --gc-sections subsequently discards from the final DLL).
# ---------------------------------------------------------------------------
set(NOVA_DAS_ISOLATED_EXTRA_SRCS "")
if(MINGW)
    set(NOVA_DAS_ISOLATED_EXTRA_SRCS
        ${DASCRIPT_DIR}/src/ast/ast_effects.cpp
        ${DASCRIPT_DIR}/src/ast/ast_derive_alias.cpp
        ${DASCRIPT_DIR}/src/ast/ast_generate_typed.cpp
        ${DASCRIPT_DIR}/src/ast/ast_generate.cpp
    )
endif()

add_library(nova_das_isolated_reader STATIC
    ${NOVA_DAS_CORE_RUNTIME_SRCS}
    ${NOVA_DAS_FUSION_SRCS}
    ${NOVA_DAS_RESTORE_SIM_SRCS}
    ${NOVA_DAS_ISOLATED_EXTRA_SRCS}
)
nova_configure_das_lib(nova_das_isolated_reader 2 -O2)

# ---------------------------------------------------------------------------
# 4. Single-factor sensitivity variants (WASM only):
#    - C40-NoFusion    : DAS_FUSION=0, -O2 (only factor changed vs C40: fusion disabled)
#    - C40-NoFusion-Oz : DAS_FUSION=0, -Oz (only factor changed vs C40-NoFusion: -Oz)
# ---------------------------------------------------------------------------
if(EMSCRIPTEN)
    add_library(nova_das_isolated_nofusion STATIC
        ${NOVA_DAS_CORE_RUNTIME_SRCS}
        ${NOVA_DAS_RESTORE_SIM_SRCS}
    )
    nova_configure_das_lib(nova_das_isolated_nofusion 0 -O2)

    add_library(nova_das_isolated_oz STATIC
        ${NOVA_DAS_CORE_RUNTIME_SRCS}
        ${NOVA_DAS_RESTORE_SIM_SRCS}
    )
    nova_configure_das_lib(nova_das_isolated_oz 0 -Oz)
endif()
