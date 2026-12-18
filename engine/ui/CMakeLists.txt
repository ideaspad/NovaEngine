cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaUi LANGUAGES C CXX)
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
    set(NOVA_BUILD_UI_TESTS ON CACHE BOOL "Build standalone nova_ui_tests" FORCE)
else()
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
    option(NOVA_BUILD_UI_TESTS "Build standalone nova_ui_tests" ON)
endif()

set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}" CACHE PATH
    "Path to locked unpatched RmlUi 6.1 checkout (pass -DRMLUI_SOURCE_DIR=... or set RMLUI_SOURCE_DIR)")
if(NOT RMLUI_SOURCE_DIR AND NOT "$ENV{RMLUI_SOURCE_DIR}" STREQUAL "")
    set(RMLUI_SOURCE_DIR "$ENV{RMLUI_SOURCE_DIR}")
endif()
if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR
        "RMLUI_SOURCE_DIR must point to a valid locked RmlUi 6.1 checkout containing CMakeLists.txt "
        "(pass -DRMLUI_SOURCE_DIR=<path> or set the RMLUI_SOURCE_DIR environment variable; got '${RMLUI_SOURCE_DIR}')")
endif()

# Locked zero-patch RmlUi dependency pruning (ADR-0006, RML-01): zero FreeType, SVG, Lottie, or bundled containers.
# Never FORCE-overwrite BUILD_SHARED_LIBS in cache: only establish an OFF default when unset,
# and scope BUILD_SHARED_LIBS=OFF locally around RmlUi so parent/sibling targets are never poisoned.
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
if(NOT DEFINED BUILD_SHARED_LIBS)
    option(BUILD_SHARED_LIBS "Build shared libraries" OFF)
endif()
set(RMLUI_SAMPLES OFF CACHE BOOL "RmlUi samples (locked to OFF)")
set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "RmlUi precompiled headers (locked to OFF)")
set(RMLUI_CUSTOM_RTTI ON CACHE BOOL "RmlUi custom RTTI (locked to ON)")
set(RMLUI_THIRDPARTY_CONTAINERS OFF CACHE BOOL "RmlUi third-party containers (locked to OFF)")
set(RMLUI_FONT_ENGINE "none" CACHE STRING "RmlUi font engine (locked to none)")
set(RMLUI_SVG_PLUGIN OFF CACHE BOOL "RmlUi SVG plugin (locked to OFF)")
set(RMLUI_LOTTIE_PLUGIN OFF CACHE BOOL "RmlUi Lottie plugin (locked to OFF)")
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "RmlUi Lua bindings (locked to OFF)")
set(RMLUI_TRACY_PROFILING OFF CACHE BOOL "RmlUi Tracy profiling (locked to OFF)")

if(NOT TARGET rmlui_core)
    set(_nova_ui_had_build_shared_libs FALSE)
    if(DEFINED BUILD_SHARED_LIBS)
        set(_nova_ui_had_build_shared_libs TRUE)
        set(_nova_ui_prev_build_shared_libs "${BUILD_SHARED_LIBS}")
    endif()
    set(BUILD_SHARED_LIBS OFF)
    # Restore the vendor's normal unwind semantics only in its own directory.
    if(MSVC AND NOT CMAKE_CXX_FLAGS MATCHES "/EH")
        set(_nova_ui_saved_flags "${CMAKE_CXX_FLAGS}")
        string(APPEND CMAKE_CXX_FLAGS " /EHsc")
    endif()
    add_subdirectory("${RMLUI_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/rmlui" EXCLUDE_FROM_ALL)
    if(DEFINED _nova_ui_saved_flags)
        set(CMAKE_CXX_FLAGS "${_nova_ui_saved_flags}")
        unset(_nova_ui_saved_flags)
    endif()
    if(_nova_ui_had_build_shared_libs)
        set(BUILD_SHARED_LIBS "${_nova_ui_prev_build_shared_libs}")
    else()
        unset(BUILD_SHARED_LIBS)
    endif()
    unset(_nova_ui_had_build_shared_libs)
    unset(_nova_ui_prev_build_shared_libs)
endif()

# Nova UI module: public headers expose ZERO RmlUi/STL; rmlui_core stays strictly PRIVATE (ADR-0012).
add_library(nova_ui STATIC
    ${CMAKE_CURRENT_LIST_DIR}/glyph_atlas.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rmlui_bridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rmlui_data_model.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rmlui_font_bridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/rmlui_render_bridge.cpp
    ${CMAKE_CURRENT_LIST_DIR}/web_canvas_glyph.cpp
    ${CMAKE_CURRENT_LIST_DIR}/window_stack/ui_window_stack.cpp
)
target_include_directories(nova_ui
    PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/window_stack
    PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/internal
)
target_link_libraries(nova_ui
    PUBLIC
        nova_foundation
        nova_rhi
        nova_renderer_2d
    PRIVATE
        rmlui_core
)
nova_apply_own_target_options(nova_ui)
if(NOVA_SHIPPING)
    target_compile_definitions(nova_ui PUBLIC NOVA_SHIPPING=1 NOVA_UI_ENABLE_DESKTOP_RASTERIZER=0)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_ui PRIVATE -ffp-contract=off)
    if(CMAKE_CXX_FLAGS MATCHES "fsanitize=.*undefined")
        set_source_files_properties(
            ${CMAKE_CURRENT_LIST_DIR}/rmlui_bridge.cpp
            ${CMAKE_CURRENT_LIST_DIR}/rmlui_data_model.cpp
            PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment"
        )
    endif()
endif()

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/ui_links.txt"
    CONTENT "$<TARGET_PROPERTY:nova_ui,LINK_LIBRARIES>")

if(NOVA_BUILD_UI_TESTS)
    add_executable(nova_ui_tests
        ${NOVA_REPO_ROOT}/tests/ui/test_ui.cpp
    )
    target_link_libraries(nova_ui_tests PRIVATE nova_ui)
    nova_apply_own_target_options(nova_ui_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_ui_tests PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN OR MINGW)
        target_link_options(nova_ui_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_ui_tests.map")
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_ui_tests PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
            -sSTACK_OVERFLOW_CHECK=2
        )
        set_target_properties(nova_ui_tests PROPERTIES SUFFIX ".js")
    elseif(MSVC)
        target_link_options(nova_ui_tests PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/nova_ui_tests.map")
    elseif(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
        # Device executables require an external runner.
    else()
        message(FATAL_ERROR "Unsupported nova_ui_tests toolchain: ${CMAKE_SYSTEM_NAME}")
    endif()
endif()
