cmake_minimum_required(VERSION 3.22)

project(NovaTd030OffscreenBlurTests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)

if(WIN32)
    set(CMAKE_OBJECT_PATH_MAX 220)
endif()

set(_saved_src "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_src}")

if(NOT TARGET nova_runtime_2d)
    set(NOVA_RUNTIME_2D_ENABLE_UI ON CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_VFX_HOST_TOOLS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" "${CMAKE_BINARY_DIR}/_r2d" EXCLUDE_FROM_ALL)
endif()

add_executable(nova_td030_offscreen_blur_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_td030_offscreen_blur.cpp"
)
target_link_libraries(nova_td030_offscreen_blur_tests PRIVATE nova_runtime_2d)
target_compile_definitions(nova_td030_offscreen_blur_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
nova_apply_own_target_options(nova_td030_offscreen_blur_tests)
if(EMSCRIPTEN)
    set_target_properties(nova_td030_offscreen_blur_tests PROPERTIES SUFFIX ".js")
    target_link_options(nova_td030_offscreen_blur_tests PRIVATE
        -sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=2097152 -sEXIT_RUNTIME=1
    )
endif()

option(NOVA_BUILD_TD030_D3D12 "Build the TD-030 hardware rollback and retry probe" OFF)
if(NOVA_BUILD_TD030_D3D12)
    if(NOT TARGET nova_rhi_d3d12)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12"
                         "${CMAKE_BINARY_DIR}/_rhi_d3d12" EXCLUDE_FROM_ALL)
    endif()
    set_property(SOURCE "${NOVA_REPO_ROOT}/engine/runtime_2d/renderer_2d.cpp"
                 TARGET_DIRECTORY nova_runtime_2d APPEND PROPERTY COMPILE_DEFINITIONS NOVA_BACKEND_D3D12=1)
    add_executable(nova_td030_d3d12_tests "${CMAKE_CURRENT_LIST_DIR}/test_td030_d3d12.cpp")
    target_link_libraries(nova_td030_d3d12_tests PRIVATE nova_runtime_2d nova_rhi_d3d12)
    target_compile_definitions(nova_td030_d3d12_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
    nova_apply_own_target_options(nova_td030_d3d12_tests)
endif()

option(NOVA_BUILD_TD030_WEBGL2 "Build WebGL2 real-GPU pixel test for TD-030 & TD-020" OFF)
if(NOVA_BUILD_TD030_WEBGL2)
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "NOVA_BUILD_TD030_WEBGL2 requires Emscripten")
    endif()
    if(NOT TARGET nova_rhi_webgl2)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/webgl2"
                         "${CMAKE_BINARY_DIR}/_rhi_webgl2" EXCLUDE_FROM_ALL)
    endif()
    add_executable(nova_td030_webgl2_tests
        "${CMAKE_CURRENT_LIST_DIR}/test_td030_webgl2.cpp"
    )
    target_link_libraries(nova_td030_webgl2_tests PRIVATE nova_runtime_2d nova_rhi_webgl2)
    target_compile_definitions(nova_td030_webgl2_tests PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
    nova_apply_own_target_options(nova_td030_webgl2_tests)
    target_compile_options(nova_td030_webgl2_tests PRIVATE -ffp-contract=off)
    set_target_properties(nova_td030_webgl2_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
    target_link_options(nova_td030_webgl2_tests PRIVATE
        -O2 --no-entry -sMODULARIZE=1 -sEXPORT_NAME=createNovaTd030WebGL2 -sINVOKE_RUN=0
        -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2 -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=2097152 -sENVIRONMENT=web -sEXIT_RUNTIME=0 -sASSERTIONS=1
        "-sEXPORTED_FUNCTIONS=_malloc,_free,_nova_td030_webgl2_run"
        "-sEXPORTED_RUNTIME_METHODS=UTF8ToString"
    )
endif()
