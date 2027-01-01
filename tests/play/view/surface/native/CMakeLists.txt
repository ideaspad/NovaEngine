cmake_minimum_required(VERSION 3.23)
project(ViewSurface LANGUAGES CXX)

# Reuse S2's pinned installation checks, target, and compiler flags. Its
# relative live_direct.cpp is this consumer's translation unit.
include("${CMAKE_CURRENT_LIST_DIR}/../../../edit/desktop/native/CMakeLists.txt")
target_link_libraries(LiveDirect PRIVATE gdi32)

# Keep the included implementation tracked even with localized MSVC output.
set(sharedSource "${CMAKE_CURRENT_LIST_DIR}/../../../edit/desktop/native/live_direct.cpp")
set_property(SOURCE live_direct.cpp APPEND PROPERTY OBJECT_DEPENDS "${sharedSource}")

option(NOVA_VIEW_CPU_CHECKS "Build tests without creating a window or GPU device" OFF)
if(NOVA_VIEW_CPU_CHECKS)
    enable_testing()
    add_executable(CheckRows check_rows.cpp)
    set_property(SOURCE check_rows.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/live_direct.cpp" "${sharedSource}")
    target_link_libraries(CheckRows PRIVATE Nova::Direct Nova::Resources Nova::Runtime user32 gdi32)
    target_compile_features(CheckRows PRIVATE cxx_std_20)
    set_target_properties(CheckRows PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_definitions(CheckRows PRIVATE _HAS_EXCEPTIONS=0)
    target_compile_options(CheckRows PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus)
    add_test(NAME view_rows COMMAND CheckRows)
endif()
