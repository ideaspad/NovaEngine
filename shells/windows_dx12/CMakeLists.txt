if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR
   NOT NOVA_TARGET STREQUAL "windows" OR NOT NOVA_BACKEND STREQUAL "D3D12")
    message(FATAL_ERROR "The Win32 shell requires windows/D3D12 and MSVC x64")
endif()
if(NOT TARGET nova_rhi_d3d12)
    message(FATAL_ERROR "The Win32 shell requires nova_rhi_d3d12")
endif()

add_library(nova_windows_dx12_shell STATIC windows_device.cpp windows_display_haptics.cpp windows_display_haptics.hpp)
target_link_libraries(nova_windows_dx12_shell PUBLIC nova_platform_core)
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
        add_executable(nova_win32_ime_tests tests/test_windows_ime.cpp)
        target_link_libraries(nova_win32_ime_tests PRIVATE nova_foundation imm32 user32)
        nova_apply_own_target_options(nova_win32_ime_tests)
        add_test(NAME win32_ime COMMAND nova_win32_ime_tests)
    endif()
endif()

if(TARGET nova_runtime_2d AND TARGET nova_ui)
    if(NOT TARGET nova_extension)
        add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../engine/extension"
            "${CMAKE_CURRENT_BINARY_DIR}/_ext" EXCLUDE_FROM_ALL)
    endif()
    include("${CMAKE_CURRENT_LIST_DIR}/vfx/live_shaders.cmake")
    target_sources(nova_windows_dx12_shell PRIVATE windows_host.cpp windows_manifest_wiring.cpp windows_vfx.cpp
        windows_frame_timing.hpp windows_plugin_wiring.hpp)
    nova_add_live_vfx_shaders(nova_windows_dx12_shell)
    target_link_libraries(nova_windows_dx12_shell PRIVATE nova_runtime_2d nova_input nova_extension imm32)
    if(BUILD_TESTING AND NOT NOVA_SHIPPING)
        add_executable(nova_win32_startup_tests tests/test_windows_startup.cpp)
        target_link_libraries(nova_win32_startup_tests PRIVATE nova_windows_dx12_shell nova_runtime_2d nova_rhi nova_extension)
        nova_apply_own_target_options(nova_win32_startup_tests)
        add_test(NAME win32_startup COMMAND nova_win32_startup_tests)
        set_tests_properties(win32_startup PROPERTIES ENVIRONMENT "NOVA_WINDOWS_PACKAGE_DIR=")

        add_library(nova_win32_test_plugin SHARED tests/test_win32_plugin.c)
        target_include_directories(nova_win32_test_plugin PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../../engine/extension")
        set_target_properties(nova_win32_test_plugin PROPERTIES
            C_STANDARD 99
            C_STANDARD_REQUIRED ON
            C_EXTENSIONS OFF
            RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
            LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        )
        target_compile_options(nova_win32_test_plugin PRIVATE /O2 /W4 /WX /utf-8)

        add_executable(nova_win32_manifest_wiring_tests tests/test_windows_manifest_wiring_wave4.cpp)
        target_link_libraries(nova_win32_manifest_wiring_tests PRIVATE
            nova_windows_dx12_shell nova_runtime_2d nova_ui nova_rhi nova_extension)
        target_compile_definitions(nova_win32_manifest_wiring_tests PRIVATE
            NOVA_WIN32_TEST_PLUGIN_PATH="$<TARGET_FILE:nova_win32_test_plugin>")
        add_dependencies(nova_win32_manifest_wiring_tests nova_win32_test_plugin)
        nova_apply_own_target_options(nova_win32_manifest_wiring_tests)
        add_test(NAME win32_manifest_wiring_wave4 COMMAND nova_win32_manifest_wiring_tests)
        set_tests_properties(win32_manifest_wiring_wave4 PROPERTIES ENVIRONMENT "NOVA_WINDOWS_PACKAGE_DIR=")

        add_executable(nova_win32_display_haptics_tests tests/test_windows_display_haptics.cpp)
        target_link_libraries(nova_win32_display_haptics_tests PRIVATE
            nova_windows_dx12_shell nova_platform_core nova_runtime_2d nova_rhi nova_extension)
        nova_apply_own_target_options(nova_win32_display_haptics_tests)
        add_test(NAME win32_display_haptics COMMAND nova_win32_display_haptics_tests)
        set_tests_properties(win32_display_haptics PROPERTIES ENVIRONMENT "NOVA_WINDOWS_PACKAGE_DIR=")
    endif()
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

# An independent development build consumes the generated package through the
# normal metadata/hash checks. Never mix shipping RHI objects and debug types.
set(NOVA_WINDOWS_VALIDATION_PACKAGE_DIR "" CACHE PATH "Generated package input for the isolated D3D12 validation host")
if(NOVA_WINDOWS_VALIDATION_PACKAGE_DIR)
    if(NOVA_SHIPPING OR NOVA_NATIVE_PACKAGE_DIR OR NOT TARGET nova_ui OR NOT TARGET nova_runtime_2d
       OR NOT NOVA_RUNTIME_2D_ENABLE_UI OR NOT TARGET nova_das_nano)
        message(FATAL_ERROR "Windows validation requires a separate development build with Runtime2D, UI and Nano")
    endif()
    set(NOVA_NATIVE_PACKAGE_DIR "${NOVA_WINDOWS_VALIDATION_PACKAGE_DIR}")
    add_subdirectory(../../templates/native validation_package EXCLUDE_FROM_ALL)
    set(_backend "${CMAKE_CURRENT_LIST_DIR}/../../engine/rendering/rhi/backends/d3d12")
    add_executable(nova_windows_dx12_validation EXCLUDE_FROM_ALL
        tests/probe_main.cpp windows_host.cpp windows_device.cpp windows_display_haptics.cpp
        windows_manifest_wiring.cpp windows_vfx.cpp
        windows_frame_timing.hpp
        ../../engine/ui/win32_glyph.cpp "${_backend}/d3d12_device.cpp")
    target_compile_definitions(nova_windows_dx12_validation PRIVATE
        NOVA_WIN32_HOST_TRACE=1 NOVA_D3D12_LOCAL_RECOVERY_TEST=1)
    target_include_directories(nova_windows_dx12_validation PRIVATE "${_backend}")
    nova_add_live_vfx_shaders(nova_windows_dx12_validation)
    target_link_libraries(nova_windows_dx12_validation PRIVATE nova_native_package nova_platform_core nova_runtime_2d
        nova_ui nova_input nova_rhi nova_extension d3d12 dxgi user32 imm32 dwrite)
    if(CMAKE_GENERATOR MATCHES "Ninja")
        foreach(part IN ITEMS commands compute core pipeline surface timestamps)
            set_property(SOURCE "${_backend}/d3d12_device.cpp" APPEND PROPERTY OBJECT_DEPENDS
                "${_backend}/d3d12_${part}.inc")
        endforeach()
    endif()
    nova_apply_own_target_options(nova_windows_dx12_validation)
endif()
