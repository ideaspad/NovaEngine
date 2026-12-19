cmake_minimum_required(VERSION 3.22)

if(WIN32)
    set(CMAKE_OBJECT_PATH_MAX 220)
endif()

project(NovaTd025HostWiringTests LANGUAGES C CXX)
get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
foreach(component FOUNDATION CAMERA_2D INPUT RHI RENDER_CORE RENDERER_2D ASSET COOK_READER VFX UI KERNEL SCENE PLATFORM LOCALIZATION DIAGNOSTICS REFLECTION RELOAD EXTENSION RUNTIME_2D)
    set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
endforeach()
set(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_VFX_HOST_TOOLS OFF CACHE BOOL "" FORCE)

set(_saved_src "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_src}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" "${CMAKE_BINARY_DIR}/_r2d" EXCLUDE_FROM_ALL)

option(NOVA_TD025_BUILD_DX12_SHELL "Also compile real shells/windows_dx12 static shell target" OFF)
if(NOVA_TD025_BUILD_DX12_SHELL AND WIN32 AND MSVC)
    set(NOVA_TARGET "windows" CACHE STRING "" FORCE)
    set(NOVA_BACKEND "D3D12" CACHE STRING "" FORCE)
    if(NOT TARGET nova_rhi_d3d12)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12" "${CMAKE_BINARY_DIR}/_d3d12" EXCLUDE_FROM_ALL)
    endif()
    add_subdirectory("${NOVA_REPO_ROOT}/shells/windows_dx12" "${CMAKE_BINARY_DIR}/_win_shell")
endif()

add_executable(nova_td025_windows_wiring_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_windows_manifest_wiring.cpp"
    "${NOVA_REPO_ROOT}/shells/windows_dx12/windows_manifest_wiring.cpp"
)
target_include_directories(nova_td025_windows_wiring_tests PRIVATE
    "${NOVA_REPO_ROOT}/shells/windows_dx12"
)
target_link_libraries(nova_td025_windows_wiring_tests PRIVATE
    nova_runtime_2d
)
nova_apply_own_target_options(nova_td025_windows_wiring_tests)
