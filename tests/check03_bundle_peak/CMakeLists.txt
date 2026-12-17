cmake_minimum_required(VERSION 3.22)
project(NovaCheck03BundlePeak LANGUAGES CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_SANITIZER "" CACHE STRING "address, undefined, or empty")
if(NOVA_SANITIZER)
    if(NOT NOVA_SANITIZER MATCHES "^(address|undefined)$")
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
    add_compile_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g -fno-omit-frame-pointer)
    add_link_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    if(EMSCRIPTEN)
        add_compile_options(-Wno-limited-postlink-optimizations)
        add_link_options(-Wno-limited-postlink-optimizations)
    endif()
endif()

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

function(nova_apply_own_target_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOVA_SANITIZER)
        target_compile_options(${target_name} PRIVATE -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions)
    else()
        target_compile_options(${target_name} PRIVATE -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions)
    endif()
endfunction()

add_library(nova_foundation STATIC "${root}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${root}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${root}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/platform/core" platform EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/asset" asset EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: check03_bundle_peak requires Emscripten wasm32")
endif()

add_executable(check03_bundle_peak test_check03_bundle_peak.cpp)
target_link_libraries(check03_bundle_peak PRIVATE nova_asset nova_foundation nova_scene)
nova_apply_own_target_options(check03_bundle_peak)

if(NOVA_SANITIZER)
    target_link_options(check03_bundle_peak PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/check03_bundle_peak.map")
else()
    target_link_options(check03_bundle_peak PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/check03_bundle_peak.map")
endif()

target_link_options(check03_bundle_peak PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=67108864
    -sMAXIMUM_MEMORY=268435456
    -sABORTING_MALLOC=0
)
if(NOT NOVA_SANITIZER)
    target_link_options(check03_bundle_peak PRIVATE -sSTACK_OVERFLOW_CHECK=2)
endif()
set_target_properties(check03_bundle_peak PROPERTIES SUFFIX ".js")
