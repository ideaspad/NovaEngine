cmake_minimum_required(VERSION 3.22)
project(NovaEngine VERSION 0.1.0 LANGUAGES C CXX)

# BUILD-01 / ADR-0021: target inventory for NovaEngine.
# Engine builds are converged to Web (Emscripten wasm32) and Android Native
# (NDK). Native Windows / MinGW engine builds are retired under ADR-0021;
# anything else fails configuration instead of silently building a different
# dependency set.
if(EMSCRIPTEN)
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "NOVA wasm builds must target wasm32")
    endif()
    set(NOVA_TARGET_PLATFORM "wasm32-emscripten")
elseif(ANDROID)
    set(NOVA_TARGET_PLATFORM "android-${ANDROID_ABI}")
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_LOCALIZATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_SCRIPT_CAPACITY_TESTS OFF CACHE BOOL "" FORCE)
elseif(WIN32 OR MINGW)
    message(FATAL_ERROR
        "ADR-0021 retired Native Windows / MinGW engine builds (got ${CMAKE_SYSTEM_NAME}, pointer size ${CMAKE_SIZEOF_VOID_P}). "
        "Configure the root NovaEngine project with Emscripten wasm32 (emcmake) or Android NDK instead; "
        "host-side offline tools remain standalone under tools/.")
else()
    message(FATAL_ERROR
        "ADR-0021: NovaEngine engine builds require Emscripten wasm32 or Android NDK "
        "(got ${CMAKE_SYSTEM_NAME}, pointer size ${CMAKE_SIZEOF_VOID_P})")
endif()

option(NOVA_BUILD_FOUNDATION_TESTS "Build standalone nova_foundation_tests" ON)
option(NOVA_BUILD_HEADLESS "Build M1 PAL, JobSystem, Kernel, and Headless Shell" ON)
option(NOVA_BUILD_SCRIPT_CAPACITY_TESTS "Build script binding capacity regression" ON)
option(NOVA_BUILD_DASCRIPT "Build M1 daScript VM module (requires DASCRIPT_DIR)" OFF)
option(NOVA_BUILD_RENDERING "Build M2 RHI core and RenderCore" ON)
option(NOVA_BUILD_RHI_BACKENDS "Build optional RHI hardware backends (webgl2 on Emscripten, vulkan on Android)" OFF)
option(NOVA_BUILD_UI "Build optional M3 RmlUi integration (requires RMLUI_SOURCE_DIR)" OFF)
option(NOVA_BUILD_SHELLS "Build optional platform shells (web, android)" OFF)
option(NOVA_STRICT_WARNINGS "Use -Werror on Nova own targets" ON)

if(NOVA_BUILD_RHI_BACKENDS AND NOT NOVA_BUILD_RENDERING)
    message(FATAL_ERROR "NOVA_BUILD_RHI_BACKENDS=ON requires NOVA_BUILD_RENDERING=ON")
endif()
if(NOVA_BUILD_UI AND NOT NOVA_BUILD_RENDERING)
    message(FATAL_ERROR "NOVA_BUILD_UI=ON requires NOVA_BUILD_RENDERING=ON")
endif()
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/NovaFoundation.cmake)

# Scene and script consumers also exist without the headless executable.
if(NOVA_BUILD_HEADLESS OR NOVA_BUILD_RENDERING)
    add_subdirectory(engine/platform/core)
    add_subdirectory(engine/kernel)
    add_subdirectory(engine/scene)
    add_subdirectory(engine/reflection)
    add_subdirectory(engine/extension)
    add_subdirectory(engine/scripting)
    add_subdirectory(engine/scripting/reload)
    if(NOVA_BUILD_DASCRIPT)
        add_subdirectory(engine/modules/dascript)
    endif()
    if(NOVA_BUILD_HEADLESS)
        add_subdirectory(shells/headless)
    endif()
    add_subdirectory(engine/camera/2d)
    add_subdirectory(engine/asset/cook)
    add_subdirectory(engine/input)
    add_subdirectory(engine/localization)
    add_subdirectory(engine/diagnostics)
    add_subdirectory(engine/packaging)
    add_subdirectory(engine/ai_probe)
endif()

if(NOVA_BUILD_RENDERING)
    add_subdirectory(engine/rendering/rhi)
    if(ANDROID)
        add_subdirectory(engine/platform/gles3)
        add_subdirectory(engine/platform/vulkan_android)
    endif()
    if(NOVA_BUILD_RHI_BACKENDS)
        if(ANDROID)
            find_package(Vulkan 1.3 QUIET)
            if(NOT Vulkan_FOUND)
                message(FATAL_ERROR
                    "NOVA_BUILD_RHI_BACKENDS=ON on Android requires Vulkan 1.3+ headers/library "
                    "(pass -DVulkan_INCLUDE_DIR=... -DVulkan_LIBRARY=... or use Android NDK Vulkan support)")
            endif()
            find_path(NOVA_VMA_INCLUDE vk_mem_alloc.h
                HINTS
                    "$ENV{NOVA_VMA_INCLUDE}"
                    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vma/include"
                    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/vma"
            )
            if(NOT NOVA_VMA_INCLUDE OR NOT EXISTS "${NOVA_VMA_INCLUDE}/vk_mem_alloc.h")
                message(FATAL_ERROR
                    "NOVA_BUILD_RHI_BACKENDS=ON on Android requires vk_mem_alloc.h "
                    "(pass -DNOVA_VMA_INCLUDE=<dir containing vk_mem_alloc.h> or set the NOVA_VMA_INCLUDE environment variable)")
            endif()
            add_subdirectory(engine/rendering/rhi/backends/vulkan)
        else()
            message(STATUS "Skipping engine/rendering/rhi/backends/vulkan: requires Android NDK target (got ${NOVA_TARGET_PLATFORM})")
        endif()
        if(EMSCRIPTEN)
            add_subdirectory(engine/rendering/rhi/backends/webgl2)
        else()
            message(STATUS "Skipping engine/rendering/rhi/backends/webgl2: requires Emscripten wasm32 target (got ${NOVA_TARGET_PLATFORM})")
        endif()
    endif()
    add_subdirectory(engine/rendering/core)
    add_subdirectory(engine/rendering/renderer_2d)
    if(NOVA_BUILD_UI)
        set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH
            "Path to locked unpatched RmlUi 6.1 checkout (pass -DRMLUI_SOURCE_DIR=... or set RMLUI_SOURCE_DIR)")
        if(NOT RMLUI_SOURCE_DIR AND NOT "$ENV{RMLUI_SOURCE_DIR}" STREQUAL "")
            set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}")
        endif()
        if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "NOVA_BUILD_UI=ON requires RMLUI_SOURCE_DIR to point to a valid RmlUi checkout "
                "containing CMakeLists.txt (pass -DRMLUI_SOURCE_DIR=<path> or set the RMLUI_SOURCE_DIR environment variable; got '${RMLUI_SOURCE_DIR}')")
        endif()
        if(ANDROID)
            set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
        endif()
        add_subdirectory(engine/ui)
    endif()
    add_subdirectory(engine/asset)
    add_subdirectory(engine/vfx)
elseif(NOVA_BUILD_HEADLESS)
    # The visual Bundle/Hydration facade needs RHI. A headless client can still
    # use cooked bytes and the asset registry through asset_manager.hpp.
    add_library(nova_asset_registry STATIC engine/asset/asset_manager.cpp)
    target_include_directories(nova_asset_registry PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/engine/asset")
    target_link_libraries(nova_asset_registry PUBLIC nova_foundation)
    nova_apply_own_target_options(nova_asset_registry)
endif()

if(NOVA_BUILD_SHELLS)
    if(EMSCRIPTEN)
        if(NOVA_BUILD_HEADLESS AND NOVA_BUILD_RENDERING AND TARGET nova_rhi_webgl2)
            add_subdirectory(shells/web)
        else()
            message(STATUS "Skipping shells/web: requires NOVA_BUILD_HEADLESS=ON, NOVA_BUILD_RENDERING=ON, and NOVA_BUILD_RHI_BACKENDS=ON (nova_rhi_webgl2)")
        endif()
    else()
        message(STATUS "Skipping shells/web: requires Emscripten wasm32 target (got ${NOVA_TARGET_PLATFORM})")
    endif()

    if(ANDROID)
        if(NOVA_BUILD_HEADLESS AND NOVA_BUILD_RENDERING)
            add_subdirectory(shells/android)
        else()
            message(STATUS "Skipping shells/android: requires NOVA_BUILD_HEADLESS=ON and NOVA_BUILD_RENDERING=ON")
        endif()
    else()
        message(STATUS "Skipping shells/android: requires Android NDK target (got ${NOVA_TARGET_PLATFORM})")
    endif()
endif()

# Register the executables that actually exist in this configuration.
if(PROJECT_IS_TOP_LEVEL)
    option(BUILD_TESTING "Register runnable NovaEngine tests with CTest" ON)
    if(BUILD_TESTING)
        enable_testing()
        include(cmake/NovaTests.cmake)
    endif()
endif()
