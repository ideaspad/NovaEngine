cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaShellWeb LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_BUILD_RHI_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    add_subdirectory("${root}/engine/rendering/rhi" rhi)
    add_subdirectory("${root}/engine/rendering/rhi/backends/webgl2" webgl2)
    add_subdirectory("${root}/engine/camera/2d" camera2d)
    add_subdirectory("${root}/engine/input" input)
    add_subdirectory("${root}/engine/platform/core" platform)
    add_subdirectory("${root}/engine/scene" scene)
    set(NOVA_WEB_STANDALONE ON)
endif()

if(EMSCRIPTEN)
    add_executable(nova_web_shell ${CMAKE_CURRENT_SOURCE_DIR}/web_shell.cpp)
    target_include_directories(nova_web_shell PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(nova_web_shell PRIVATE
        nova_rhi_webgl2
        nova_camera_2d
        nova_input
        nova_platform_core
        nova_scene
        nova_foundation
    )
    nova_apply_own_target_options(nova_web_shell)
    target_link_options(nova_web_shell PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaWebShell
        -sINVOKE_RUN=0
        -sENVIRONMENT=web
        -sMIN_WEBGL_VERSION=2
        -sMAX_WEBGL_VERSION=2
        -sALLOW_MEMORY_GROWTH=1
        -sINITIAL_MEMORY=16777216
        -sMAXIMUM_MEMORY=268435456
        -sABORTING_MALLOC=0
        -sEXIT_RUNTIME=0
        -sASSERTIONS=1
        -sSTACK_OVERFLOW_CHECK=2
        -sFORCE_FILESYSTEM=0
        -sEXPORTED_RUNTIME_METHODS=ccall,cwrap
        -Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_web_shell.map
    )
    set_target_properties(nova_web_shell PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
elseif(NOVA_WEB_STANDALONE)
    # Native standalone configure performs header/purity checks only.
    add_library(nova_web_shell_header_probe STATIC ${CMAKE_CURRENT_SOURCE_DIR}/web_shell.cpp)
    target_include_directories(nova_web_shell_header_probe PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_libraries(nova_web_shell_header_probe PRIVATE nova_foundation)
    nova_apply_own_target_options(nova_web_shell_header_probe)
endif()
