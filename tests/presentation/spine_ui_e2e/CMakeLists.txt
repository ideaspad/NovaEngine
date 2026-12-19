cmake_minimum_required(VERSION 3.22)

project(NovaSpineUiE2E LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

option(NOVA_ENABLE_SPINE "Enable official Esoteric spine-cpp 4.2 + RmlUi E2E suite" OFF)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" ui EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/bridges/ui_presentation" ui_presentation EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/extension/spine" ext_spine EXCLUDE_FROM_ALL)

if(NOVA_ENABLE_SPINE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/time" pres_time EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/bridges/spine_2d" spine_2d EXCLUDE_FROM_ALL)

    add_executable(nova_spine_ui_e2e_official
        ${CMAKE_CURRENT_SOURCE_DIR}/test_spine_ui_e2e.cpp
    )
    target_link_libraries(nova_spine_ui_e2e_official PRIVATE
        nova_ui_presentation
        nova_spine_2d_bridge
        nova_presentation_time
        nova_ui
        nova_renderer_2d
        nova_rhi
        nova_scene
        nova_foundation
    )
    nova_apply_own_target_options(nova_spine_ui_e2e_official)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_spine_ui_e2e_official PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_spine_ui_e2e_official PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    )
    if(MSVC)
        target_link_options(nova_spine_ui_e2e_official PRIVATE
            "/MAP:${CMAKE_CURRENT_BINARY_DIR}/nova_spine_ui_e2e_official.map")
    elseif(EMSCRIPTEN)
        target_link_options(nova_spine_ui_e2e_official PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
            -sSTACK_OVERFLOW_CHECK=2
            "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_spine_ui_e2e_official.map"
        )
        set_target_properties(nova_spine_ui_e2e_official PROPERTIES SUFFIX ".js")
    endif()
else()
    add_executable(nova_spine_ui_e2e_disabled
        ${CMAKE_CURRENT_SOURCE_DIR}/test_spine_ui_disabled.cpp
    )
    target_link_libraries(nova_spine_ui_e2e_disabled PRIVATE
        nova_ui_presentation
        nova_spine_gate
        nova_ui
        nova_renderer_2d
        nova_rhi
        nova_scene
        nova_foundation
    )
    nova_apply_own_target_options(nova_spine_ui_e2e_disabled)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_spine_ui_e2e_disabled PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_spine_ui_e2e_disabled PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/bin"
    )
    if(MSVC)
        target_link_options(nova_spine_ui_e2e_disabled PRIVATE
            "/MAP:${CMAKE_CURRENT_BINARY_DIR}/nova_spine_ui_e2e_disabled.map")
    elseif(EMSCRIPTEN)
        target_link_options(nova_spine_ui_e2e_disabled PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
            -sSTACK_OVERFLOW_CHECK=2
            "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_spine_ui_e2e_disabled.map"
        )
        set_target_properties(nova_spine_ui_e2e_disabled PROPERTIES SUFFIX ".js")
    endif()
endif()
