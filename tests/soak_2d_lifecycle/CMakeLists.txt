cmake_minimum_required(VERSION 3.22)
project(NovaSoak2DLifecycle LANGUAGES CXX)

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
        )
        if(EMSCRIPTEN)
            target_compile_options(${target} PRIVATE -Wno-limited-postlink-optimizations)
        endif()
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
endfunction()

# Disable standalone subproject test targets while linking every real engine static library.
foreach(mod
    FOUNDATION PLATFORM KERNEL SCENE RHI CAMERA_2D INPUT ASSET
    VFX LOCALIZATION DIAGNOSTICS
)
    set(NOVA_BUILD_${mod}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()

add_library(nova_foundation STATIC "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

foreach(subdir
    platform/core
    kernel
    scene
    rendering/rhi
    camera/2d
    input
    asset
    vfx
    localization
    diagnostics
)
    add_subdirectory("${NOVA_ROOT}/engine/${subdir}" "${subdir}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0024: nova_soak_2d_lifecycle requires Emscripten wasm32")
endif()

add_executable(nova_soak_2d_lifecycle
    "${CMAKE_CURRENT_LIST_DIR}/soak_driver.cpp"
)
target_include_directories(nova_soak_2d_lifecycle PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_soak_2d_lifecycle PRIVATE
    nova_foundation
    nova_platform_core
    nova_jobs
    nova_kernel
    nova_scene
    nova_rhi
    nova_camera_2d
    nova_input
    nova_asset
    nova_vfx
    nova_localization
    nova_diagnostics
)
nova_apply_own_target_options(nova_soak_2d_lifecycle)

target_link_options(nova_soak_2d_lifecycle PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=134217728
    -sSTACK_SIZE=4194304
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_soak_2d_lifecycle.map"
)
if(NOVA_SANITIZER)
    target_link_options(nova_soak_2d_lifecycle PRIVATE
        -O1 -g
        "-fsanitize=${NOVA_SANITIZER}"
        -fno-sanitize-recover=all
        -Wno-limited-postlink-optimizations
    )
else()
    target_link_options(nova_soak_2d_lifecycle PRIVATE
        -O2
        -sSTACK_OVERFLOW_CHECK=2
    )
endif()
set_target_properties(nova_soak_2d_lifecycle PROPERTIES SUFFIX ".js")
