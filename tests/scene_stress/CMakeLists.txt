cmake_minimum_required(VERSION 3.22)
project(NovaSceneStress LANGUAGES CXX)

set(NOVA_ROOT "" CACHE PATH "Path to GameEngine repository root")
set(NOVA_SANITIZER "" CACHE STRING "Optional sanitizer: address or undefined (Emscripten)")

if(NOT NOVA_ROOT)
    get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOVA_SANITIZER)
        target_compile_options(${target} PRIVATE -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti
            "-fsanitize=${NOVA_SANITIZER}" -fno-sanitize-recover=all -Wno-limited-postlink-optimizations)
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
endfunction()

add_library(nova_foundation STATIC "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${NOVA_ROOT}/engine/platform/core" platform_core)
add_subdirectory("${NOVA_ROOT}/engine/kernel" kernel)
add_subdirectory("${NOVA_ROOT}/engine/scene" scene)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: Use emcmake with Emscripten wasm32")
endif()

add_executable(nova_scene_stress
    "${CMAKE_CURRENT_LIST_DIR}/scene_stress.cpp"
)
target_include_directories(nova_scene_stress PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_scene_stress PRIVATE nova_scene)
nova_apply_own_target_options(nova_scene_stress)

target_link_options(nova_scene_stress PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=134217728
    -sSTACK_SIZE=2097152
    -sSTACK_OVERFLOW_CHECK=2
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_scene_stress.map"
)
if(NOVA_SANITIZER)
    target_link_options(nova_scene_stress PRIVATE
        -O1 -g
        "-fsanitize=${NOVA_SANITIZER}"
        -fno-sanitize-recover=all
        -Wno-limited-postlink-optimizations
    )
else()
    target_link_options(nova_scene_stress PRIVATE -O2)
endif()
set_target_properties(nova_scene_stress PROPERTIES SUFFIX ".js")
