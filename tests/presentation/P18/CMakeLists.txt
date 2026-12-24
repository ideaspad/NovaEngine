cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP18Tests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

set(_saved_source_dir "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_source_dir}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/rhi_build")
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/compute" "${CMAKE_BINARY_DIR}/rhi_compute_build")

add_library(nova_p18_render_compute STATIC
    "${NOVA_REPO_ROOT}/engine/rendering/core/compute_dispatch.cpp"
)
target_include_directories(nova_p18_render_compute PUBLIC
    "${NOVA_REPO_ROOT}/engine/rendering"
    "${NOVA_REPO_ROOT}/engine/rendering/rhi"
)
target_link_libraries(nova_p18_render_compute PUBLIC nova_rhi_compute nova_rhi nova_foundation)
nova_apply_own_target_options(nova_p18_render_compute)

add_executable(nova_p18_compute_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p18_compute.cpp"
)
target_include_directories(nova_p18_compute_tests PRIVATE
    "${NOVA_REPO_ROOT}/engine/rendering"
    "${NOVA_REPO_ROOT}/engine/rendering/rhi"
    "${NOVA_REPO_ROOT}/engine/rendering/rhi/tests"
)
target_link_libraries(nova_p18_compute_tests PRIVATE nova_p18_render_compute nova_rhi_compute nova_rhi nova_foundation)
nova_apply_own_target_options(nova_p18_compute_tests)
set_target_properties(nova_p18_compute_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(nova_p18_purity_probe
    "${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp"
)
target_include_directories(nova_p18_purity_probe PRIVATE
    "${NOVA_REPO_ROOT}/engine/rendering"
    "${NOVA_REPO_ROOT}/engine/rendering/rhi"
)
target_link_libraries(nova_p18_purity_probe PRIVATE nova_p18_render_compute nova_rhi_compute nova_rhi nova_foundation)
nova_apply_own_target_options(nova_p18_purity_probe)
set_target_properties(nova_p18_purity_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(EMSCRIPTEN)
    foreach(t nova_p18_compute_tests nova_p18_purity_probe)
        target_link_options(${t} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
        )
        set_target_properties(${t} PROPERTIES SUFFIX ".js")
    endforeach()
endif()

option(NOVA_BUILD_P18_D3D12_HW "Build live Windows D3D12 hardware compute & shell smoke tests" OFF)
option(NOVA_P18_USE_AGILITY_SDK "Export Agility SDK 1.614.1 symbols when D3D12Core.dll is staged beside binary" OFF)
if(NOVA_BUILD_P18_D3D12_HW)
    set(NOVA_TARGET "windows" CACHE STRING "" FORCE)
    set(NOVA_BACKEND "D3D12" CACHE STRING "" FORCE)
    if(NOT TARGET nova_platform_core)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" "${CMAKE_BINARY_DIR}/platform_core_build")
    endif()
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12" "${CMAKE_BINARY_DIR}/d3d12_build")
    add_subdirectory("${NOVA_REPO_ROOT}/shells/windows_dx12" "${CMAKE_BINARY_DIR}/win_dx12_shell_build")

    add_executable(nova_p18_d3d12_hw_tests
        "${CMAKE_CURRENT_LIST_DIR}/test_p18_d3d12_hw.cpp"
    )
    target_compile_definitions(nova_p18_d3d12_hw_tests PRIVATE
        NOVA_P18_USE_AGILITY_SDK=$<BOOL:${NOVA_P18_USE_AGILITY_SDK}>
    )
    target_include_directories(nova_p18_d3d12_hw_tests PRIVATE
        "${NOVA_REPO_ROOT}/engine/rendering"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12"
        "${NOVA_REPO_ROOT}/engine/rendering/rhi/tests"
        "${NOVA_REPO_ROOT}/shells/windows_dx12"
    )
    target_link_libraries(nova_p18_d3d12_hw_tests PRIVATE
        nova_windows_dx12_shell
        nova_rhi_d3d12
        nova_rhi_compute
        nova_rhi
        nova_foundation
        d3d12
        dxgi
        user32
    )
    nova_apply_own_target_options(nova_p18_d3d12_hw_tests)
    set_target_properties(nova_p18_d3d12_hw_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
