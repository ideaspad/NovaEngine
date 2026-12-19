cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP02 LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(_nova_p02_saved_src "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_nova_p02_saved_src}")

if(NOT TARGET nova_rhi)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" "${CMAKE_CURRENT_BINARY_DIR}/engine/rhi" EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nova_shader_runtime)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/shader" "${CMAKE_CURRENT_BINARY_DIR}/engine/shader" EXCLUDE_FROM_ALL)
endif()
target_compile_definitions(nova_shader_runtime PRIVATE NOVA_SHADER_ENABLE_COMPUTE_PARSER=1)
if(NOT TARGET nova_render_core)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" "${CMAKE_CURRENT_BINARY_DIR}/engine/render_core" EXCLUDE_FROM_ALL)
endif()

add_executable(nova_p02_shader_container_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_p02_shader_container.cpp
)
target_include_directories(nova_p02_shader_container_tests PRIVATE
    ${NOVA_REPO_ROOT}/engine/rendering
    ${NOVA_REPO_ROOT}/engine/rendering/rhi
)
target_link_libraries(nova_p02_shader_container_tests PRIVATE
    nova_shader_runtime
    nova_render_core
    nova_rhi
    nova_foundation
)
nova_apply_own_target_options(nova_p02_shader_container_tests)

if(EMSCRIPTEN)
    set_target_properties(nova_p02_shader_container_tests PROPERTIES SUFFIX ".js")
    target_link_options(nova_p02_shader_container_tests PRIVATE
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=1048576
        -sEXIT_RUNTIME=1
    )
endif()
