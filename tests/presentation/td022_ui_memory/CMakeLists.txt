cmake_minimum_required(VERSION 3.22)
project(NovaTd022UiMemory LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)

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

add_executable(nova_td022_ui_memory
    ${CMAKE_CURRENT_LIST_DIR}/test_td022_ui_memory.cpp
)
target_link_libraries(nova_td022_ui_memory PRIVATE nova_ui nova_renderer_2d nova_rhi nova_foundation)
nova_apply_own_target_options(nova_td022_ui_memory)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_td022_ui_memory PRIVATE -ffp-contract=off)
endif()
if(EMSCRIPTEN)
    target_link_options(nova_td022_ui_memory PRIVATE
        -O2
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=262144
        -sSTACK_OVERFLOW_CHECK=2
    )
    set_target_properties(nova_td022_ui_memory PROPERTIES SUFFIX ".js")
endif()
