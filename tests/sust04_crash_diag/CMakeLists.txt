cmake_minimum_required(VERSION 3.22)
project(NovaSust04CrashDiag LANGUAGES CXX)

set(NOVA_ROOT "" CACHE PATH "Path to GameEngine repository root")
set(NOVA_DIAG_PROFILE_MODE "DEVELOPMENT" CACHE STRING "Diagnostics build profile: DEVELOPMENT or SHIPPING")
set_property(CACHE NOVA_DIAG_PROFILE_MODE PROPERTY STRINGS DEVELOPMENT SHIPPING)
set(NOVA_SANITIZER "" CACHE STRING "Optional sanitizer: address or undefined")

if(NOT NOVA_ROOT)
    get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

if(NOVA_SANITIZER)
    if(NOT NOVA_SANITIZER MATCHES "^(address|undefined)$")
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
endif()

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOVA_SANITIZER)
        target_compile_options(${target} PRIVATE
            -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
            "-fsanitize=${NOVA_SANITIZER}" -fno-sanitize-recover=all
            -Wno-limited-postlink-optimizations
        )
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
endfunction()

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)

add_library(nova_foundation STATIC
    "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp"
)
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${NOVA_ROOT}/engine/diagnostics" diagnostics EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: Use emcmake with Emscripten wasm32")
endif()

add_executable(nova_sust04_session
    "${CMAKE_CURRENT_LIST_DIR}/sust04_session.cpp"
)
add_executable(nova_sust04_bench
    "${CMAKE_CURRENT_LIST_DIR}/sust04_bench.cpp"
)
add_executable(nova_sust04_crash_proc
    "${CMAKE_CURRENT_LIST_DIR}/sust04_crash_proc.cpp"
)

foreach(target nova_sust04_session nova_sust04_bench nova_sust04_crash_proc)
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
    target_link_libraries(${target} PRIVATE nova_diagnostics nova_foundation)
    nova_apply_own_target_options(${target})
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )

    target_link_options(${target} PRIVATE
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        "-Wl,-Map=${CMAKE_BINARY_DIR}/${target}.map"
    )
    if(target STREQUAL "nova_sust04_crash_proc")
        target_link_options(${target} PRIVATE -sNODERAWFS=1)
    endif()
    if(NOVA_SANITIZER)
        target_link_options(${target} PRIVATE
            -O1 -g
            "-fsanitize=${NOVA_SANITIZER}"
            -fno-sanitize-recover=all
            -Wno-limited-postlink-optimizations
            -sINITIAL_MEMORY=67108864
        )
    else()
        target_link_options(${target} PRIVATE
            -O2
            -sSTACK_OVERFLOW_CHECK=2
        )
    endif()
    set_target_properties(${target} PROPERTIES SUFFIX ".js")
endforeach()
