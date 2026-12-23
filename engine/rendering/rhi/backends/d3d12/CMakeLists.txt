if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "windows/D3D12 requires MSVC x64 and the Windows SDK")
endif()
add_library(nova_rhi_d3d12 STATIC d3d12_device.cpp)
target_include_directories(nova_rhi_d3d12 PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_rhi_d3d12 PUBLIC nova_rhi PRIVATE d3d12 dxgi user32)
nova_apply_own_target_options(nova_rhi_d3d12)
option(NOVA_BUILD_D3D12_TESTS "Build hardware-only D3D12 probes" OFF)
if(NOVA_BUILD_D3D12_TESTS)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../../../../tests/rhi_d3d12" rhi_d3d12_tests)
endif()

# Some localized MSVC /showIncludes prefixes are not decoded by Ninja. Track the
# backend's private translation-unit fragments explicitly in both build directories.
if(CMAKE_GENERATOR MATCHES "Ninja")
    set(_d3d12_targets nova_rhi_d3d12)
    if(TARGET nova_rhi_d3d12_recovery_tests)
        list(APPEND _d3d12_targets nova_rhi_d3d12_recovery_tests)
    endif()
    set_property(SOURCE "${CMAKE_CURRENT_LIST_DIR}/d3d12_device.cpp"
        TARGET_DIRECTORY ${_d3d12_targets} APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_device.hpp"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_commands.inc"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_compute.inc"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_core.inc"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_pipeline.inc"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_timestamps.inc"
        "${CMAKE_CURRENT_LIST_DIR}/d3d12_surface.inc")
endif()
