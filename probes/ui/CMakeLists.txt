cmake_minimum_required(VERSION 3.22)
project(NovaM0UiProbe LANGUAGES C CXX)

set(RMLUI_SOURCE_DIR "" CACHE PATH "Path to locked upstream RmlUi checkout")
if(NOT RMLUI_SOURCE_DIR OR NOT EXISTS "${RMLUI_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "RMLUI_SOURCE_DIR must point to the locked RmlUi source directory")
endif()

# Enforce RML-01 locked dependency pruning unless explicitly overridden for negative audit tests.
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(RMLUI_CUSTOM_RTTI ON CACHE BOOL "" FORCE)
# GCC 15.1.0 no longer transitively includes <cstdint> for upstream robin_hood.h;
# disable RmlUi's bundled third-party containers via official CMake option (zero patches).
set(RMLUI_THIRDPARTY_CONTAINERS OFF CACHE BOOL "" FORCE)
set(RMLUI_FONT_ENGINE "none" CACHE STRING "RmlUi font engine (locked to none)")
set(RMLUI_SVG_PLUGIN OFF CACHE BOOL "RmlUi SVG plugin (locked to OFF)")
set(RMLUI_LOTTIE_PLUGIN OFF CACHE BOOL "RmlUi Lottie plugin (locked to OFF)")
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
set(RMLUI_TRACY_PROFILING OFF CACHE BOOL "" FORCE)

add_subdirectory("${RMLUI_SOURCE_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/rmlui" EXCLUDE_FROM_ALL)

set(NOVA_UI_SOURCES
    nova_ui_probe.cpp
    rml_font_bridge.cpp
    rml_render_bridge.cpp
)

if(EMSCRIPTEN)
    add_executable(nova_ui_probe ${NOVA_UI_SOURCES})
    set_target_properties(nova_ui_probe PROPERTIES SUFFIX ".js")
    set(NOVA_EXPORTED_FUNCTIONS
        "['_malloc','_free','_nova_reset','_nova_step','_nova_read','_nova_ui_init','_nova_ui_shutdown','_nova_ui_load_document','_nova_ui_measure_text','_nova_ui_set_glyph_blocked','_nova_ui_get_font_stats','_nova_ui_get_render_stats','_nova_ui_get_element_box','_nova_ui_test_stale_texture','_nova_ui_test_missing_glyph_recovery','_nova_ui_click','_nova_ui_read_state','_nova_ui_read_hud_text']"
    )
    target_link_options(nova_ui_probe PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaUiProbe
        -sENVIRONMENT=node,web
        -sALLOW_MEMORY_GROWTH=1
        -sFILESYSTEM=0
        -sASSERTIONS=0
        "-sEXPORTED_FUNCTIONS=${NOVA_EXPORTED_FUNCTIONS}"
        "-sEXPORTED_RUNTIME_METHODS=['UTF8ToString','stringToUTF8','lengthBytesUTF8','HEAP32','HEAPU32','HEAPU8']"
        -Wl,-Map,nova_ui_probe.map
    )
elseif(MINGW AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    add_library(nova_ui_probe SHARED ${NOVA_UI_SOURCES})
    set_target_properties(nova_ui_probe PROPERTIES PREFIX "")
    target_link_options(nova_ui_probe PRIVATE
        -O2
        -static-libgcc
        -static-libstdc++
        -Wl,--no-insert-timestamp
        -Wl,-Map,nova_ui_probe.map
    )
else()
    message(FATAL_ERROR "TASK-001-02 requires MinGW x64 or emcmake")
endif()

target_link_libraries(nova_ui_probe PRIVATE rmlui_core)
target_include_directories(nova_ui_probe PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_features(nova_ui_probe PRIVATE cxx_std_20)
set_target_properties(nova_ui_probe PROPERTIES CXX_EXTENSIONS OFF)
target_compile_options(nova_ui_probe PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
