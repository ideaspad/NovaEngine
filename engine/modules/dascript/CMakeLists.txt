# Resolve locked daScript checkout via CMake cache or DASCRIPT_DIR environment variable.
set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}" CACHE PATH
    "Path to locked unpatched daScript 0.6.6 checkout (pass -DDASCRIPT_DIR=... or set DASCRIPT_DIR)")
if(NOT DASCRIPT_DIR AND NOT "$ENV{DASCRIPT_DIR}" STREQUAL "")
    set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}")
endif()
if(NOT DASCRIPT_DIR OR NOT EXISTS "${DASCRIPT_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "engine/modules/dascript requires DASCRIPT_DIR to point to a valid locked daScript checkout "
        "containing CMakeLists.txt (pass -DDASCRIPT_DIR=<path> or set the DASCRIPT_DIR environment variable; got '${DASCRIPT_DIR}')")
endif()

get_filename_component(_nova_das_repo_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(_nova_das_mingw_compat "${_nova_das_repo_root}/probes/script/mingw_aligned_alloc.hpp")
if(MINGW AND NOT EXISTS "${_nova_das_mingw_compat}")
    message(FATAL_ERROR "Missing MinGW daScript compat header: ${_nova_das_mingw_compat}")
endif()

# Embed locked daslib/builtin.das out-of-source so the bridge stays self-contained
# without pulling in probes/script when prebuilt archives are supplied.
set(_nova_das_gen_inc "${CMAKE_CURRENT_BINARY_DIR}/das_gen/include")
file(MAKE_DIRECTORY "${_nova_das_gen_inc}")
set(_nova_das_embedded_builtin_h "${_nova_das_gen_inc}/nova_embedded_builtin_das.h")
if(NOT EXISTS "${_nova_das_embedded_builtin_h}")
    file(READ "${DASCRIPT_DIR}/daslib/builtin.das" _builtin_hex HEX)
    string(LENGTH "${_builtin_hex}" _builtin_hex_len)
    math(EXPR _builtin_byte_len "${_builtin_hex_len} / 2")
    string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _builtin_csv "${_builtin_hex}")
    file(WRITE "${_nova_das_embedded_builtin_h}"
        "#pragma once\n"
        "#include <stdint.h>\n"
        "static const unsigned char kNovaBuiltinDasBytes[] = {${_builtin_csv}0x00};\n"
        "static const uint32_t kNovaBuiltinDasLen = ${_builtin_byte_len}u;\n"
    )
endif()

if(NOVA_DAS_ARCHIVE_DIR)
    # Verified M0 prebuilt archives: keep IMPORTED targets completely free of
    # INTERFACE compile options, includes, or definitions; attach all vendor
    # settings strictly PRIVATE inside nova_script_bridge().
    foreach(lib nova_das_uriparser nova_das_full)
        set(_nova_das_archive "${NOVA_DAS_ARCHIVE_DIR}/lib${lib}.a")
        if(NOT EXISTS "${_nova_das_archive}")
            message(FATAL_ERROR "Missing prebuilt daScript archive: ${_nova_das_archive}")
        endif()
        if(NOT TARGET ${lib}_cached)
            add_library(${lib}_cached STATIC IMPORTED)
            set_target_properties(${lib}_cached PROPERTIES IMPORTED_LOCATION "${_nova_das_archive}")
        endif()
    endforeach()
    set(nova_vendor_link_libs $<LINK_ONLY:nova_das_full_cached> $<LINK_ONLY:nova_das_uriparser_cached>)
else()
    # Fallback source build via the locked probe recipe. Link via $<LINK_ONLY:...>
    # so vendor PUBLIC/INTERFACE flags (-fexceptions, -include, fmt) never propagate.
    if(NOT TARGET nova_das_full)
        add_subdirectory("${_nova_das_repo_root}/probes/script" probe EXCLUDE_FROM_ALL)
    endif()
    set(nova_vendor_link_libs $<LINK_ONLY:nova_das_full> $<LINK_ONLY:nova_das_uriparser>)
endif()

function(nova_script_bridge target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_include_directories(${target} SYSTEM PRIVATE
        "${DASCRIPT_DIR}/include"
        "${DASCRIPT_DIR}/3rdparty/fmt/include"
        "${_nova_das_gen_inc}"
    )
    target_compile_definitions(${target} PRIVATE
        DAS_ENABLE_EXCEPTIONS=1
        DAS_NO_ASSERTIONS=1
        DAS_FUSION=2
        DAS_ENABLE_DYN_INCLUDES=1
        SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P}
        DAS_INSTALL_BINDIR="."
        DAS_INSTALL_DATADIR="."
    )
    target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -fno-rtti -fno-strict-aliasing -fwrapv)
    if(NOVA_STRICT_WARNINGS)
        target_compile_options(${target} PRIVATE -Werror)
    endif()
    if(EMSCRIPTEN)
        target_compile_definitions(${target} PRIVATE _EMSCRIPTEN_VER=1)
        target_compile_options(${target} PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)
    elseif(MINGW)
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS=1 _USE_MATH_DEFINES=1)
        target_compile_options(${target} PRIVATE -fexceptions -include "${_nova_das_mingw_compat}" -msse2 -Wa,-mbig-obj)
    endif()
    target_link_libraries(${target} PRIVATE ${nova_vendor_link_libs})
    if(MINGW)
        target_link_libraries(${target} PRIVATE dbghelp ws2_32 mswsock advapi32 rpcrt4)
    endif()
endfunction()
add_library(nova_dascript STATIC dascript_language.cpp)
target_include_directories(nova_dascript PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova_dascript PUBLIC nova_scripting)
nova_script_bridge(nova_dascript)

function(nova_script_test target)
    nova_apply_own_target_options(${target})
    target_link_options(${target} PRIVATE -O2 -Wl,--gc-sections "-Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE -fwasm-exceptions -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1 -sINITIAL_MEMORY=33554432 -sSTACK_SIZE=2097152)
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(${target} PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endfunction()

option(NOVA_BUILD_SCRIPT_TESTS "Build VM, DVM and E02 fixtures" ON)
if(NOVA_BUILD_SCRIPT_TESTS)
    add_executable(nova_script_tests tests/test_main.cpp ../../scripting/tests/test_vm.cpp)
    target_link_libraries(nova_script_tests PRIVATE nova_dascript)
    nova_script_test(nova_script_tests)
    # Scene and Reflection currently define distinct EntityRef types. Do not
    # place their inequivalent definitions in the same executable.
    add_library(nova_e02_bridge STATIC tests/e02_bridge.cpp)
    nova_script_bridge(nova_e02_bridge)
    add_executable(nova_e02_channels tests/e02_channels.cpp)
    target_link_libraries(nova_e02_channels PRIVATE nova_e02_bridge nova_reflection)
    nova_script_test(nova_e02_channels)
    add_executable(nova_e02_pool tests/e02_pool.cpp)
    target_link_libraries(nova_e02_pool PRIVATE nova_e02_bridge nova_scene)
    nova_script_test(nova_e02_pool)
endif()
