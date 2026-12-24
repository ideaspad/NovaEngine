cmake_minimum_required(VERSION 3.22)
project(NovaAuthoringQA LANGUAGES C CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_INPUT_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_EXTENSION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_REFLECTION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCRIPTING_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_AI_PROBE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_LOCALIZATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

# Headless Nova libraries only (ZERO graphics backends, renderer_2d, render_core, UI or window targets).
add_subdirectory("${NOVA_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform_core" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/kernel" "${CMAKE_BINARY_DIR}/kernel" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scene" "${CMAKE_BINARY_DIR}/scene" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/camera_2d" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/input" "${CMAKE_BINARY_DIR}/input" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/extension" "${CMAKE_BINARY_DIR}/extension" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/reflection" "${CMAKE_BINARY_DIR}/reflection" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scripting" "${CMAKE_BINARY_DIR}/scripting" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scripting/reload" "${CMAKE_BINARY_DIR}/script_reload" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/ai_probe" "${CMAKE_BINARY_DIR}/ai_probe" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/localization" "${CMAKE_BINARY_DIR}/localization" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi_types" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx" "${CMAKE_BINARY_DIR}/vfx" EXCLUDE_FROM_ALL)

add_library(nova_qa_reload_bridge STATIC "${CMAKE_CURRENT_LIST_DIR}/qa_reload_bridge.cpp")
target_include_directories(nova_qa_reload_bridge PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_qa_reload_bridge PUBLIC nova_foundation PRIVATE nova_script_reload nova_reflection)
nova_apply_own_target_options(nova_qa_reload_bridge)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_qa_reload_bridge PRIVATE -ffp-contract=off)
endif()

add_executable(nova_qa_runner "${CMAKE_CURRENT_LIST_DIR}/qa_runner.cpp")
target_link_libraries(nova_qa_runner PRIVATE
    nova_ai_probe
    nova_qa_reload_bridge
    nova_localization
    nova_vfx
)

add_executable(nova_qa_purity_probe "${CMAKE_CURRENT_LIST_DIR}/qa_purity_probe.cpp")
target_link_libraries(nova_qa_purity_probe PRIVATE
    nova_ai_probe
    nova_qa_reload_bridge
    nova_localization
    nova_vfx
)

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/qa_runner_links.txt"
     CONTENT "$<TARGET_PROPERTY:nova_qa_runner,LINK_LIBRARIES>")

foreach(target nova_qa_runner nova_qa_purity_probe)
    nova_apply_own_target_options(${target})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    if(NOT MSVC)
        target_link_options(${target} PRIVATE
            -O2
            "-Wl,-Map=${CMAKE_BINARY_DIR}/${target}.map"
        )
    else()
        target_link_options(${target} PRIVATE
            "/MAP:${CMAKE_BINARY_DIR}/${target}.map"
        )
    endif()
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sSTACK_SIZE=2097152
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    endif()
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endforeach()
