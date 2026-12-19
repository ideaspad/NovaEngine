cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP12 LANGUAGES CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_DATA_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_VFX_ENABLE_ANALYTIC OFF CACHE BOOL "" FORCE)
set(NOVA_VFX_ENABLE_COMPUTE OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_HOST_TOOLS ON CACHE BOOL "" FORCE)

set(_saved_src "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_src}")

add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" "${CMAKE_CURRENT_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx" "${CMAKE_CURRENT_BINARY_DIR}/vfx")

# 1. Pure runtime purity probe: links ONLY nova_vfx_cpu (proves ZERO host JSON parser/compiler symbols!)
add_executable(nova_p12_runtime_purity_probe
    "${CMAKE_CURRENT_SOURCE_DIR}/runtime_purity_probe.cpp"
)
target_link_libraries(nova_p12_runtime_purity_probe PRIVATE nova_vfx_cpu)
nova_apply_own_target_options(nova_p12_runtime_purity_probe)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p12_runtime_purity_probe PRIVATE -ffp-contract=off)
endif()

# 2. Full P12.a-d test suite: exercises NEF1 host compiler, runtime reader, CPU reference sim, plan selection,
#    extraction views, drain latch, and continuous device-lost recovery.
add_executable(nova_p12_vfx_tests
    "${CMAKE_CURRENT_SOURCE_DIR}/test_p12_vfx.cpp"
)
target_link_libraries(nova_p12_vfx_tests PRIVATE nova_vfx_host_cook nova_vfx_cpu)
nova_apply_own_target_options(nova_p12_vfx_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p12_vfx_tests PRIVATE -ffp-contract=off)
endif()

foreach(tgt nova_p12_runtime_purity_probe nova_p12_vfx_tests)
    if(EMSCRIPTEN)
        target_link_options(${tgt} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
        )
        set_target_properties(${tgt} PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(${tgt} PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endforeach()
