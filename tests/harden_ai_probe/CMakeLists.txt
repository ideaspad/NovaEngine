cmake_minimum_required(VERSION 3.22)
project(NovaHardenAiProbe LANGUAGES C CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_SANITIZER "" CACHE STRING "undefined, address, or empty")
if(NOVA_SANITIZER)
    if(NOT NOVA_SANITIZER MATCHES "^(undefined|address)$")
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
    add_compile_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    add_link_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    if(EMSCRIPTEN)
        add_compile_options(-Wno-limited-postlink-optimizations)
        add_link_options(-Wno-limited-postlink-optimizations)
    endif()
endif()

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_AI_PROBE_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${root}/engine/platform/core" platform EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/scene" scene EXCLUDE_FROM_ALL)
foreach(part camera/2d input extension scripting reflection diagnostics ai_probe)
    add_subdirectory("${root}/engine/${part}" "${part}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: NovaHardenAiProbe requires Emscripten wasm32")
endif()

add_executable(harden_ai_probe_runner test_harden_ai_probe.cpp)
target_link_libraries(harden_ai_probe_runner PRIVATE nova_ai_probe nova_diagnostics)

add_executable(harden_ai_probe_schema harden_schema.cpp)
target_link_libraries(harden_ai_probe_schema PRIVATE nova_reflection)

add_executable(harden_ai_probe_shipping shipping_probe.cpp)
target_include_directories(harden_ai_probe_shipping PRIVATE "${root}/engine/ai_probe")
target_compile_definitions(harden_ai_probe_shipping PRIVATE NOVA_SHIPPING=1)
target_link_libraries(harden_ai_probe_shipping PRIVATE nova_scripting)

foreach(target harden_ai_probe_runner harden_ai_probe_schema harden_ai_probe_shipping)
    nova_apply_own_target_options(${target})
    target_compile_options(${target} PRIVATE -ffp-contract=off)
    if(NOVA_SANITIZER)
        target_compile_options(${target} PRIVATE -O1)
        target_link_options(${target} PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    else()
        target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    endif()
    target_link_options(${target} PRIVATE
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sSTACK_SIZE=1048576
        -sALLOW_MEMORY_GROWTH=1
    )
    if(NOT NOVA_SANITIZER)
        target_link_options(${target} PRIVATE -sSTACK_OVERFLOW_CHECK=2)
    endif()
    set_target_properties(${target} PROPERTIES SUFFIX ".js")
endforeach()
