cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaBundleSwapTests LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_BUILD_RHI_TESTS OFF)
    set(NOVA_BUILD_CAMERA_2D_TESTS OFF)
    set(NOVA_BUILD_INPUT_TESTS OFF)
    set(NOVA_BUILD_ASSET_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    foreach(module platform/core kernel scene rendering/rhi rendering/rhi/backends/webgl2 camera/2d input asset)
        add_subdirectory("${root}/engine/${module}" "${module}" EXCLUDE_FROM_ALL)
    endforeach()
endif()

add_library(nova_bundle_test_core STATIC
    ${CMAKE_CURRENT_LIST_DIR}/bundle_package.cpp
    ${CMAKE_CURRENT_LIST_DIR}/game_sim.cpp
    ${CMAKE_CURRENT_LIST_DIR}/bundle_host.cpp
)
target_include_directories(nova_bundle_test_core PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_bundle_test_core PUBLIC
    nova_foundation
    nova_scene
    nova_input
    nova_asset
    nova_rhi
)
nova_apply_own_target_options(nova_bundle_test_core)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_bundle_test_core PRIVATE -ffp-contract=off)
endif()

if(EMSCRIPTEN)
    add_executable(nova_bundle_host_web ${CMAKE_CURRENT_LIST_DIR}/web_main.cpp)
    target_link_libraries(nova_bundle_host_web PRIVATE nova_bundle_test_core nova_rhi_webgl2)
    nova_apply_own_target_options(nova_bundle_host_web)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_bundle_host_web PRIVATE -ffp-contract=off)
    endif()
    target_link_options(nova_bundle_host_web PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaBundleHost
        -sINVOKE_RUN=0
        -sENVIRONMENT=web
        -sMIN_WEBGL_VERSION=2
        -sMAX_WEBGL_VERSION=2
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=16777216
        -sMAXIMUM_MEMORY=268435456
        -sSTACK_SIZE=131072
        -sABORTING_MALLOC=0
        -sEXIT_RUNTIME=0
        -sASSERTIONS=1
        -sFORCE_FILESYSTEM=0
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap
        "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_bundle_host_web.map"
    )
    set_target_properties(nova_bundle_host_web PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
else()
    message(FATAL_ERROR "tests/bundle requires Emscripten WASM (ADR-0021)")
endif()
