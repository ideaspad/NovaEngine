cmake_minimum_required(VERSION 3.22)
project(NovaStressMultiworld LANGUAGES CXX)

set(NOVA_ROOT "" CACHE PATH "Path to GameEngine repository root")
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

# Disable subproject standalone test targets while linking every real engine library.
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)

add_library(nova_foundation STATIC "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${NOVA_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx" vfx EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: Use emcmake with Emscripten wasm32")
endif()

add_executable(nova_stress_multiworld
    "${CMAKE_CURRENT_LIST_DIR}/test_stress_multiworld.cpp"
)
target_include_directories(nova_stress_multiworld PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_stress_multiworld PRIVATE
    nova_foundation
    nova_scene
    nova_rhi
    nova_vfx
)
nova_apply_own_target_options(nova_stress_multiworld)

target_link_options(nova_stress_multiworld PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=134217728
    -sSTACK_SIZE=2097152
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_stress_multiworld.map"
)
if(NOVA_SANITIZER)
    target_link_options(nova_stress_multiworld PRIVATE
        -O1 -g
        "-fsanitize=${NOVA_SANITIZER}"
        -fno-sanitize-recover=all
        -Wno-limited-postlink-optimizations
    )
else()
    target_link_options(nova_stress_multiworld PRIVATE
        -O2
        -sSTACK_OVERFLOW_CHECK=2
    )
endif()
set_target_properties(nova_stress_multiworld PROPERTIES SUFFIX ".js")
