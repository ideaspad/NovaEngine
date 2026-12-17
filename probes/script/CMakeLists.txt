cmake_minimum_required(VERSION 3.24)
project(NovaScriptProbe LANGUAGES C CXX)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# 1. Public header standalone check: ZERO daScript include paths, ZERO exceptions/RTTI.
add_library(nova_script_public_check OBJECT public_header_check.cpp)
target_compile_features(nova_script_public_check PRIVATE cxx_std_20)
target_compile_options(nova_script_public_check PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)

# 2. Locked upstream daScript targets (out-of-source, unpatched).
include(${CMAKE_CURRENT_SOURCE_DIR}/dascript_targets.cmake)

# 3. Interpreter probe target (DAS-01 + DAS-02).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/interp_bridge.cpp")
    if(EMSCRIPTEN)
        add_executable(nova_script_interp interp_bridge.cpp)
        target_link_options(nova_script_interp PRIVATE
            -O2
            -fwasm-exceptions
            -sMODULARIZE=1
            -sEXPORT_NAME=createNovaScriptInterp
            -sENVIRONMENT=node
            -sINVOKE_RUN=0
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=33554432
            -sSTACK_SIZE=2097152
            -sEXPORTED_FUNCTIONS=['_nova_reset','_nova_step','_nova_read','_nova_layout_info','_nova_check_layout_case','_nova_select_program','_nova_inject_panic','_nova_test_missing_binding','_nova_test_policy','_nova_event_count','_nova_last_event_score','_nova_shutdown']
            -Wl,--gc-sections
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/nova_script_interp.map
        )
    elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        add_library(nova_script_interp SHARED interp_bridge.cpp)
        set_target_properties(nova_script_interp PROPERTIES PREFIX "")
        target_link_options(nova_script_interp PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,--gc-sections
            -Wl,--no-insert-timestamp
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/nova_script_interp.map
        )
    else()
        message(FATAL_ERROR "Unsupported toolchain: require MinGW x64 or Emscripten")
    endif()
    target_compile_features(nova_script_interp PRIVATE cxx_std_17)
    target_compile_options(nova_script_interp PRIVATE -O2 -Wall -Wextra -fno-rtti)
    if(EMSCRIPTEN)
        target_compile_options(nova_script_interp PRIVATE -fwasm-exceptions -msimd128 -mnontrapping-fptoint)
    elseif(MINGW)
        target_compile_options(nova_script_interp PRIVATE -fexceptions -msse2)
    endif()
    target_link_libraries(nova_script_interp PRIVATE nova_das_full)
endif()

# 4. Standalone AOT + Nano probe target (DAS-03 + DAS-04).
# Requires NOVA_STANDALONE_GEN_DIR pointing to generated host_a_nano.das.cpp / .h.
if(DEFINED NOVA_STANDALONE_GEN_DIR AND EXISTS "${NOVA_STANDALONE_GEN_DIR}/host_a_nano.das.cpp" AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/standalone_bridge.cpp")
    # Ensure directory-level INCLUDE_DIRECTORIES is empty so nano/include strictly precedes include/.
    set_property(DIRECTORY PROPERTY INCLUDE_DIRECTORIES "")

    set(NOVA_STANDALONE_SRCS
        standalone_bridge.cpp
        ${NOVA_STANDALONE_GEN_DIR}/host_a_nano.das.cpp
    )
    set_source_files_properties(${NOVA_STANDALONE_GEN_DIR}/host_a_nano.das.cpp PROPERTIES
        COMPILE_OPTIONS "-w;-fno-strict-aliasing;-fwrapv"
    )

    if(EMSCRIPTEN)
        add_executable(nova_script_nano ${NOVA_STANDALONE_SRCS})
        target_link_options(nova_script_nano PRIVATE
            -O2
            -sMODULARIZE=1
            -sEXPORT_NAME=createNovaScriptNano
            -sENVIRONMENT=node
            -sINVOKE_RUN=0
            -sALLOW_MEMORY_GROWTH=1
            -sINITIAL_MEMORY=16777216
            -sSTACK_SIZE=262144
            -sEXPORTED_FUNCTIONS=['_nova_reset','_nova_step','_nova_read','_nova_layout_info','_nova_check_layout_case','_nova_select_program','_nova_inject_panic','_nova_test_missing_binding','_nova_test_policy','_nova_event_count','_nova_last_event_score','_nova_shutdown']
            -Wl,--gc-sections
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/nova_script_nano.map
        )
    elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
        add_library(nova_script_nano SHARED ${NOVA_STANDALONE_SRCS})
        set_target_properties(nova_script_nano PROPERTIES PREFIX "")
        target_link_options(nova_script_nano PRIVATE
            -static-libgcc
            -static-libstdc++
            -Wl,--gc-sections
            -Wl,--no-insert-timestamp
            -Wl,-Map,${CMAKE_CURRENT_BINARY_DIR}/nova_script_nano.map
        )
    endif()
    target_compile_features(nova_script_nano PRIVATE cxx_std_17)
    target_include_directories(nova_script_nano PRIVATE
        ${NOVA_STANDALONE_GEN_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_options(nova_script_nano PRIVATE -O2 -fno-exceptions -fno-rtti)
    if(EMSCRIPTEN)
        target_compile_options(nova_script_nano PRIVATE -msimd128 -mnontrapping-fptoint)
    elseif(MINGW)
        target_compile_options(nova_script_nano PRIVATE -msse2)
    endif()
    target_link_libraries(nova_script_nano PRIVATE nova_das_nano)
endif()
