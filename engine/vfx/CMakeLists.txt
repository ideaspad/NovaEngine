cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaVfx LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    add_subdirectory(../platform/core platform EXCLUDE_FROM_ALL)
    add_subdirectory(../kernel kernel EXCLUDE_FROM_ALL)
    add_subdirectory(../scene scene EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/rhi rhi EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/core render_core EXCLUDE_FROM_ALL)
    add_subdirectory(../camera/2d camera2d EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/renderer_2d renderer2d EXCLUDE_FROM_ALL)

    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
    set(NOVA_BUILD_VFX_TESTS ON)
endif()

# ============================================================================
# P12.a Explicit Split Source Lists & Optional Subdir Hooks
# - nova_vfx_plan      : Runtime read-only NEF1 validator & reader (Foundation ONLY; zero JSON, zero RHI)
# - nova_vfx_cpu       : Runtime CPU reference sim, plan selection, extraction & recovery (zero host JSON!)
# - nova_vfx_host_cook : Host-only NEF1 JSON scanner, compiler & readback verifier (never linked into Player)
# - nova_vfx           : Compatibility aggregate target for existing consumers (links ONLY nova_foundation nova_rhi)
# - analytic/ & compute/: Optional build fragments owned by P17 & P19 (zero parent-file write contention)
# ============================================================================

set(NOVA_VFX_PLAN_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/data/nef1_reader.cpp"
)

set(NOVA_VFX_CPU_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/particle_buffer.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/emitter.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vfx_system.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vfx_plan.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/vfx_cpu_runtime.cpp"
)

set(NOVA_VFX_HOST_COOK_SOURCES
    "${CMAKE_CURRENT_LIST_DIR}/data/nef1_compiler.cpp"
)

# 1. Runtime read-only NEF1 structural & semantic validator / reader (Foundation ONLY).
add_library(nova_vfx_plan STATIC
    ${NOVA_VFX_PLAN_SOURCES}
)
target_include_directories(nova_vfx_plan PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/data")
target_link_libraries(nova_vfx_plan PUBLIC nova_foundation)
nova_apply_own_target_options(nova_vfx_plan)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx_plan PRIVATE -ffp-contract=off)
endif()

# 2. Pure runtime CPU VFX simulation & plan selection (strictly excludes host JSON parser/compiler!).
add_library(nova_vfx_cpu STATIC
    ${NOVA_VFX_CPU_SOURCES}
)
target_compile_definitions(nova_vfx_cpu PRIVATE NOVA_VFX_SEPARATE_DATA_LOADER_TU=1)
target_include_directories(nova_vfx_cpu PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/data")
target_link_libraries(nova_vfx_cpu PUBLIC nova_vfx_plan nova_foundation nova_rhi)
nova_apply_own_target_options(nova_vfx_cpu)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx_cpu PRIVATE -ffp-contract=off)
endif()

# 3. Host-only NEF1 source scanner, compiler & readback verifier (EXCLUDE_FROM_ALL; never linked into runtime).
add_library(nova_vfx_host_cook STATIC EXCLUDE_FROM_ALL
    ${NOVA_VFX_HOST_COOK_SOURCES}
)
target_include_directories(nova_vfx_host_cook PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/data")
target_link_libraries(nova_vfx_host_cook PUBLIC nova_vfx_plan nova_foundation)
nova_apply_own_target_options(nova_vfx_host_cook)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx_host_cook PRIVATE -ffp-contract=off)
endif()

# Optional host CLI tool for P09 Asset Baker (scan / compile / readback).
option(NOVA_BUILD_VFX_HOST_TOOLS "Build host-only nova_vfx_cook_cli tool" OFF)
if(NOVA_BUILD_VFX_HOST_TOOLS)
    add_executable(nova_vfx_cook_cli
        "${CMAKE_CURRENT_LIST_DIR}/data/nef1_cook_cli.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/emitter.cpp"
    )
    target_include_directories(nova_vfx_cook_cli PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../rendering/rhi")
    target_link_libraries(nova_vfx_cook_cli PRIVATE nova_vfx_host_cook)
    nova_apply_own_target_options(nova_vfx_cook_cli)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_cook_cli PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_vfx_cook_cli PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
            -sNODERAWFS=1
        )
        set_target_properties(nova_vfx_cook_cli PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_vfx_cook_cli PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endif()

# 4. Compatibility VFX Core static library: links ONLY nova_foundation and nova_rhi (zero Renderer2D dependency).
add_library(nova_vfx STATIC
    ${CMAKE_CURRENT_LIST_DIR}/particle_buffer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/emitter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vfx_system.cpp
    ${CMAKE_CURRENT_LIST_DIR}/data/nef1_reader.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vfx_plan.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vfx_cpu_runtime.cpp
)
target_include_directories(nova_vfx PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/data")
target_link_libraries(nova_vfx PUBLIC nova_foundation nova_rhi)
nova_apply_own_target_options(nova_vfx)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx PRIVATE -ffp-contract=off)
endif()

# 5. Optional extension build fragments owned independently by P17 (analytic) and P19 (compute).
# Standalone builds with extensions OFF never reference or require undelivered directories.
option(NOVA_VFX_ENABLE_ANALYTIC "Enable optional engine/vfx/analytic build fragment (P17)" OFF)
option(NOVA_VFX_ENABLE_COMPUTE "Enable optional engine/vfx/compute build fragment (P19)" OFF)

if(NOVA_VFX_ENABLE_ANALYTIC)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/analytic/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/analytic" "${CMAKE_CURRENT_BINARY_DIR}/analytic")
    else()
        message(FATAL_ERROR "NOVA_VFX_ENABLE_ANALYTIC=ON requires engine/vfx/analytic/CMakeLists.txt")
    endif()
endif()

if(NOVA_VFX_ENABLE_COMPUTE)
    if(EXISTS "${CMAKE_CURRENT_LIST_DIR}/compute/CMakeLists.txt")
        add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/compute" "${CMAKE_CURRENT_BINARY_DIR}/compute")
    else()
        message(FATAL_ERROR "NOVA_VFX_ENABLE_COMPUTE=ON requires engine/vfx/compute/CMakeLists.txt")
    endif()
endif()

# Export target link-graph verification files.
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links_plan.txt"
     CONTENT "$<TARGET_PROPERTY:nova_vfx_plan,LINK_LIBRARIES>")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links_cpu.txt"
     CONTENT "$<TARGET_PROPERTY:nova_vfx_cpu,LINK_LIBRARIES>")
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links_host_cook.txt"
     CONTENT "$<TARGET_PROPERTY:nova_vfx_host_cook,LINK_LIBRARIES>")

option(NOVA_BUILD_VFX_DATA_TESTS "Build standalone nova_vfx_data_tests" OFF)
if(NOVA_BUILD_VFX_DATA_TESTS)
    add_executable(nova_vfx_data_tests "${CMAKE_CURRENT_LIST_DIR}/tests/test_vfx_data_loader.cpp")
    target_link_libraries(nova_vfx_data_tests PRIVATE nova_vfx)
    nova_apply_own_target_options(nova_vfx_data_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_data_tests PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_vfx_data_tests PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(nova_vfx_data_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_vfx_data_tests PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endif()

option(NOVA_BUILD_VFX_TESTS "Build standalone nova_vfx2d_tests and nova_vfx_purity_probe" OFF)
if(NOVA_BUILD_VFX_TESTS)
    set(vfx_test_dir "${CMAKE_CURRENT_LIST_DIR}/../../tests/vfx2d")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
         CONTENT "$<TARGET_PROPERTY:nova_vfx,LINK_LIBRARIES>")

    # Explicit 2D canvas output adapter bridging nova_vfx -> nova_renderer_2d.
    add_library(nova_vfx_2d_adapter STATIC
        "${vfx_test_dir}/canvas_output_2d.cpp"
    )
    target_include_directories(nova_vfx_2d_adapter PUBLIC "${vfx_test_dir}")
    target_link_libraries(nova_vfx_2d_adapter PUBLIC nova_vfx nova_renderer_2d)
    nova_apply_own_target_options(nova_vfx_2d_adapter)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_2d_adapter PRIVATE -ffp-contract=off)
    endif()

    # Pure VFX Core probe linking ONLY nova_vfx (proves zero Renderer2D/Scene/OS/GPU link leakage).
    add_executable(nova_vfx_purity_probe
        "${vfx_test_dir}/purity_probe.cpp"
    )
    target_link_libraries(nova_vfx_purity_probe PRIVATE nova_vfx)

    # Full FX-01..05 acceptance test suite (VFX Core + 2D Canvas adapter + Runtime2D canvas output + Graphics2D + Batcher2D + NullDevice).
    add_executable(nova_vfx2d_tests
        "${vfx_test_dir}/test_vfx2d.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../runtime_2d/vfx_canvas_output.cpp"
    )
    target_include_directories(nova_vfx2d_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runtime_2d")
    target_link_libraries(nova_vfx2d_tests PRIVATE nova_vfx nova_vfx_2d_adapter nova_renderer_2d)
    if(EMSCRIPTEN)
        # The tier tests keep multiple emitter assets live while parsing JSON.
        target_link_options(nova_vfx2d_tests PRIVATE -sSTACK_SIZE=131072)
    endif()

    foreach(target nova_vfx2d_tests nova_vfx_purity_probe)
        nova_apply_own_target_options(${target})
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE -ffp-contract=off)
        endif()
        target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
        if(EMSCRIPTEN)
            target_link_options(${target} PRIVATE
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -sSTACK_OVERFLOW_CHECK=2
                -sALLOW_MEMORY_GROWTH=1
            )
            set_target_properties(${target} PROPERTIES SUFFIX ".js")
        elseif(MINGW)
            target_link_options(${target} PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
        endif()
    endforeach()
endif()
