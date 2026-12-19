if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT NOVA_TARGET STREQUAL "windows" OR NOT NOVA_BACKEND STREQUAL "D3D12")
    message(FATAL_ERROR "The Win32 shell requires windows/D3D12 and MSVC x64")
endif()
if(NOT TARGET nova_rhi_d3d12)
    message(FATAL_ERROR "The Win32 shell requires nova_rhi_d3d12")
endif()

add_library(nova_windows_dx12_shell STATIC windows_device.cpp)
target_link_libraries(nova_windows_dx12_shell PRIVATE nova_rhi_d3d12 nova_rhi user32)
target_include_directories(nova_windows_dx12_shell PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../engine/rendering/rhi/backends/d3d12")
nova_apply_own_target_options(nova_windows_dx12_shell)

if(TARGET nova_ui)
    target_sources(nova_windows_dx12_shell PRIVATE ../../engine/ui/win32_glyph.cpp)
    target_link_libraries(nova_windows_dx12_shell PRIVATE nova_ui dwrite)
    if(BUILD_TESTING AND NOT NOVA_SHIPPING)
        add_executable(nova_win32_glyph_tests tests/test_glyph.cpp)
        target_link_libraries(nova_win32_glyph_tests PRIVATE nova_windows_dx12_shell nova_ui)
        nova_apply_own_target_options(nova_win32_glyph_tests)
        add_test(NAME win32_glyph COMMAND nova_win32_glyph_tests)
    endif()
endif()

if(TARGET nova_runtime_2d AND TARGET nova_ui)
    target_sources(nova_windows_dx12_shell PRIVATE windows_host.cpp windows_manifest_wiring.cpp)
    target_link_libraries(nova_windows_dx12_shell PRIVATE nova_runtime_2d nova_input imm32)
endif()
if(TARGET nova_native_package)
    if(NOT TARGET nova_runtime_2d OR NOT TARGET nova_ui)
        message(FATAL_ERROR "Windows game packages require Runtime2D and the native UI bridge")
    endif()
    add_executable(nova_windows_dx12 WIN32 windows_main.cpp)
    target_link_libraries(nova_windows_dx12 PRIVATE nova_windows_dx12_shell nova_native_package nova_runtime_2d)
    target_compile_definitions(nova_windows_dx12 PRIVATE NOVA_NATIVE_PACKAGE=1)
    nova_apply_own_target_options(nova_windows_dx12)

    # Deliberately outside the game and its default build. Reuse the same static
    # content, Runtime2D and backend, compiling only the private host with tracing.
    add_executable(nova_windows_dx12_probe EXCLUDE_FROM_ALL tests/probe_main.cpp windows_host.cpp)
    target_compile_definitions(nova_windows_dx12_probe PRIVATE NOVA_WIN32_HOST_TRACE=1)
    target_link_libraries(nova_windows_dx12_probe PRIVATE nova_windows_dx12_shell nova_native_package
                          nova_runtime_2d nova_ui nova_input nova_rhi_d3d12 imm32)
    nova_apply_own_target_options(nova_windows_dx12_probe)
endif()
