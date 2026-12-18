cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaAndroid LANGUAGES C CXX)
endif()
if(ANDROID AND DEFINED NOVA_BACKEND AND NOT NOVA_BACKEND STREQUAL "")
    add_subdirectory(game)
    return()
endif()
# The standalone development probe remains independent of game packages.
get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
if(NOT TARGET nova_foundation)
    set(NOVA_STRICT_WARNINGS ON)
    foreach(module FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D)
        set(NOVA_BUILD_${module}_TESTS OFF)
    endforeach()
    set(original_source "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${original_source}")
    foreach(module
        platform/core
        kernel
        scene
        camera/2d
        rendering/rhi
        platform/gles3
        rendering/core
        rendering/renderer_2d
    )
        add_subdirectory("${root}/engine/${module}" "${module}" EXCLUDE_FROM_ALL)
    endforeach()
    # This shell ticks on the Activity Looper. APK asset validation uses an independent
    # AssetManager reader and never accesses the World or the JobSystem.
    target_compile_definitions(nova_jobs PRIVATE NOVA_SINGLE_THREADED=1)
endif()
add_library(nova_android_core STATIC android_shell.cpp)
target_include_directories(nova_android_core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova_android_core PUBLIC
    nova_renderer_2d
    nova_rhi_gles3
    nova_platform_core
)
nova_apply_own_target_options(nova_android_core)
target_compile_options(nova_android_core PRIVATE -ffp-contract=off)
if(ANDROID)
    add_library(nova_android_shell SHARED android_jni.cpp android_gles3_surface.cpp)
    nova_apply_own_target_options(nova_android_shell)
    target_compile_options(nova_android_shell PRIVATE -fvisibility=hidden -ffp-contract=off)
    target_link_libraries(nova_android_shell PRIVATE nova_android_core android log EGL GLESv3)
    target_link_options(nova_android_shell PRIVATE -Wl,--no-undefined -Wl,--exclude-libs,ALL
        "-Wl,-Map,${CMAKE_BINARY_DIR}/shell.map")
endif()
