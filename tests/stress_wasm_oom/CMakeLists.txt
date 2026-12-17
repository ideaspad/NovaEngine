cmake_minimum_required(VERSION 3.22)
project(NovaStressWasmOom LANGUAGES CXX)

get_filename_component(root "../.." ABSOLUTE)

set(NOVA_SANITIZER "" CACHE STRING "asan_ubsan, address, undefined, or empty")
set(NOVA_WASM_MEMORY_CAP_BYTES "0" CACHE STRING "Fixed non-growing WASM INITIAL_MEMORY in bytes (0 = default)")
set(NOVA_WASM_STACK_BYTES "2097152" CACHE STRING "Fixed WASM stack size in bytes")

if(NOVA_SANITIZER)
    if(NOVA_SANITIZER STREQUAL "asan_ubsan")
        set(san_arg "address,undefined")
    elseif(NOVA_SANITIZER MATCHES "^(address|undefined)$")
        set(san_arg "${NOVA_SANITIZER}")
    else()
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
    add_compile_options(-fsanitize=${san_arg} -fno-sanitize-recover=all -g -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${san_arg} -fno-sanitize-recover=all -g)
    add_compile_options(-Wno-limited-postlink-optimizations)
    add_link_options(-Wno-limited-postlink-optimizations)
endif()

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOVA_SANITIZER)
        target_compile_options(${target} PRIVATE -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off)
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off)
    endif()
endfunction()

# Disable standalone test targets inside engine subdirectories.
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)

add_library(nova_foundation STATIC "${root}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${root}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${root}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/asset" asset EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/vfx" vfx EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: Use emcmake with Emscripten wasm32")
endif()

if(NOVA_WASM_MEMORY_CAP_BYTES STREQUAL "0")
    if(NOVA_SANITIZER)
        set(effective_cap "134217728")
    else()
        set(effective_cap "33554432")
    endif()
else()
    set(effective_cap "${NOVA_WASM_MEMORY_CAP_BYTES}")
endif()
add_link_options(
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=0
    -sABORTING_MALLOC=0
    -sINITIAL_MEMORY=${effective_cap}
    -sSTACK_SIZE=${NOVA_WASM_STACK_BYTES}
    -sSTACK_OVERFLOW_CHECK=2
)

add_executable(nova_stress_wasm_oom
    main.cpp
    scenarios_subsystems.cpp
    scenario_endurance.cpp
)
nova_apply_own_target_options(nova_stress_wasm_oom)
target_include_directories(nova_stress_wasm_oom PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova_stress_wasm_oom PRIVATE
    nova_foundation
    nova_scene
    nova_rhi
    nova_asset
    nova_vfx
)

if(NOVA_SANITIZER)
    target_link_options(nova_stress_wasm_oom PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_stress_wasm_oom.map")
else()
    target_link_options(nova_stress_wasm_oom PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_stress_wasm_oom.map")
endif()

set_target_properties(nova_stress_wasm_oom PROPERTIES SUFFIX ".js")

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
     CONTENT "$<TARGET_PROPERTY:nova_stress_wasm_oom,LINK_LIBRARIES>")
