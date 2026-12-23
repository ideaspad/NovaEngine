# Standalone CMake fragment for P19/C18 Stateful GPU Compute Particles (engine/vfx/compute).
# Can be included via add_subdirectory() by engine/vfx/CMakeLists.txt or built standalone.

cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaVfxCompute LANGUAGES CXX)
    get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
    include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    add_subdirectory("${NOVA_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform" EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi" EXCLUDE_FROM_ALL)

    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
    set(NOVA_BUILD_VFX_COMPUTE_TESTS ON CACHE BOOL "" FORCE)
endif()

if(NOT TARGET nova_vfx_compute)
    add_library(nova_vfx_compute STATIC
        "${CMAKE_CURRENT_LIST_DIR}/compute_state_layout.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_plan.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_backend_matrix.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_drain.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_trail.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_kernels.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_runtime.cpp"
    )
    target_include_directories(nova_vfx_compute PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/.."
    )
    target_link_libraries(nova_vfx_compute PUBLIC nova_foundation nova_rhi)
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_vfx_compute)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_compute PRIVATE -ffp-contract=off)
    endif()
endif()

option(NOVA_BUILD_VFX_COMPUTE_TESTS "Build standalone C18 nova_vfx_compute_plan_tests" OFF)
if(NOVA_BUILD_VFX_COMPUTE_TESTS AND NOT TARGET nova_vfx_compute_plan_tests)
    add_executable(nova_vfx_compute_plan_tests
        "${CMAKE_CURRENT_LIST_DIR}/../tests/test_vfx_compute_plan.cpp"
    )
    target_link_libraries(nova_vfx_compute_plan_tests PRIVATE nova_vfx_compute)
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_vfx_compute_plan_tests)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_compute_plan_tests PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_vfx_compute_plan_tests PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(nova_vfx_compute_plan_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_vfx_compute_plan_tests PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endif()
