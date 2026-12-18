cmake_minimum_required(VERSION 3.22)
project(NovaVfxStress LANGUAGES CXX)

get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${root}")
include("${root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(module platform/core kernel scene rendering/rhi vfx)
    add_subdirectory("${root}/engine/${module}" "${module}" EXCLUDE_FROM_ALL)
endforeach()

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0024: Use emcmake with Emscripten wasm32")
endif()

add_executable(nova_vfx_stress
    "${CMAKE_CURRENT_SOURCE_DIR}/test_vfx_stress.cpp"
)
target_include_directories(nova_vfx_stress PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova_vfx_stress PRIVATE nova_vfx nova_rhi nova_foundation)
nova_apply_own_target_options(nova_vfx_stress)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx_stress PRIVATE -ffp-contract=off)
endif()
target_link_options(nova_vfx_stress PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_vfx_stress.map")

set_target_properties(nova_vfx_stress PROPERTIES SUFFIX ".js" RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
target_link_options(nova_vfx_stress PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sSTACK_OVERFLOW_CHECK=2
    -sEXIT_RUNTIME=1
    -sSTACK_SIZE=1048576
    -sINITIAL_MEMORY=33554432
    -sALLOW_MEMORY_GROWTH=1
    -sABORTING_MALLOC=0
    --profiling-funcs
)

file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/links.txt"
    CONTENT "$<TARGET_PROPERTY:nova_vfx,LINK_LIBRARIES>\n$<TARGET_PROPERTY:nova_vfx_stress,LINK_LIBRARIES>\n")
