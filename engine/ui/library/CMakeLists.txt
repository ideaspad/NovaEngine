cmake_minimum_required(VERSION 3.23)
project(NovaUiLayout VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
option(NOVA_UI_BINDING "Build the C layout interface in a separate shared library" OFF)
option(NOVA_UI_TEXT_WIN32 "Build the DirectWrite text measurement provider" OFF)
option(NOVA_UI_CONTROLS "Build control state on top of the layout service" OFF)
option(NOVA_UI_IME_WIN32 "Build the Win32 input method adapter" OFF)
if(NOVA_UI_TEXT_WIN32 AND NOT WIN32)
    message(FATAL_ERROR "NOVA_UI_TEXT_WIN32 requires Windows")
endif()
if(NOVA_UI_IME_WIN32 AND (NOT WIN32 OR NOT NOVA_UI_CONTROLS))
    message(FATAL_ERROR "NOVA_UI_IME_WIN32 requires Windows and NOVA_UI_CONTROLS")
endif()

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
function(nova_ui_target target name header)
    add_library(Nova::${name} ALIAS ${target})
    set_target_properties(${target} PROPERTIES EXPORT_NAME ${name}
        CXX_EXTENSIONS OFF POSITION_INDEPENDENT_CODE ON CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
        UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
    target_sources(${target} PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/${header})
    if(name STREQUAL "UiBinding")
        target_compile_features(${target} PRIVATE cxx_std_20)
    else()
        target_compile_features(${target} PUBLIC cxx_std_20)
    endif()
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /permissive- /GR- /EHs-c- /fp:precise)
        target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
    endif()
endfunction()

add_library(nova_ui_layout STATIC src/layout.cpp src/session.cpp)
nova_ui_target(nova_ui_layout UiLayout ui_layout.hpp)
if(NOVA_UI_CONTROLS)
    add_library(nova_ui_controls STATIC src/controls.cpp)
    nova_ui_target(nova_ui_controls UiControls ui_controls.hpp)
    target_link_libraries(nova_ui_controls PUBLIC Nova::UiLayout)
endif()
if(NOVA_UI_IME_WIN32)
    add_library(nova_ui_ime_win32 STATIC src/win32_ime.cpp)
    nova_ui_target(nova_ui_ime_win32 UiImeWin32 ui_win32_ime.hpp)
    target_link_libraries(nova_ui_ime_win32 PUBLIC Nova::UiControls PRIVATE imm32 user32)
endif()
if(NOVA_UI_TEXT_WIN32)
    add_library(nova_ui_text_win32 STATIC src/win32_text.cpp)
    nova_ui_target(nova_ui_text_win32 UiTextWin32 ui_win32_text.hpp)
    target_link_libraries(nova_ui_text_win32 PRIVATE dwrite)
endif()
if(NOVA_UI_BINDING)
    add_library(NovaUiBinding SHARED src/binding.cpp)
    nova_ui_target(NovaUiBinding UiBinding ui_layout.h)
    target_compile_definitions(NovaUiBinding PRIVATE NOVA_UI_BINDING_EXPORTS)
    target_link_libraries(NovaUiBinding PRIVATE Nova::UiLayout)
    if(NOVA_UI_CONTROLS)
        target_compile_definitions(NovaUiBinding PRIVATE NOVA_UI_BINDING_CONTROLS)
        target_sources(NovaUiBinding PUBLIC FILE_SET HEADERS FILES public/nova/ui_controls.h)
        target_link_libraries(NovaUiBinding PRIVATE Nova::UiControls)
    endif()
    if(NOVA_UI_TEXT_WIN32)
        target_compile_definitions(NovaUiBinding PRIVATE NOVA_UI_BINDING_TEXT)
        target_link_libraries(NovaUiBinding PRIVATE Nova::UiTextWin32)
    endif()
endif()

set(_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaUiLayout")
configure_package_config_file(NovaUiLayoutConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaUiLayoutConfig.cmake"
    INSTALL_DESTINATION "${_dir}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaUiLayoutConfigVersion.cmake"
    COMPATIBILITY ExactVersion)

# A partial overwrite can leave a bridge paired with the wrong layout headers.
# Only guard this package's paths. Other SDKs may share the installation prefix.
string(CONFIGURE [=[
foreach(_item IN ITEMS "@_dir@"
        "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_layout.hpp" "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_layout.h"
        "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_win32_text.hpp"
        "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_controls.hpp" "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_controls.h"
        "@CMAKE_INSTALL_INCLUDEDIR@/nova/ui_win32_ime.hpp"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_STATIC_LIBRARY_PREFIX@nova_ui_controls@CMAKE_STATIC_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_STATIC_LIBRARY_PREFIX@nova_ui_ime_win32@CMAKE_STATIC_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_STATIC_LIBRARY_PREFIX@nova_ui_layout@CMAKE_STATIC_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_STATIC_LIBRARY_PREFIX@nova_ui_text_win32@CMAKE_STATIC_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_SHARED_LIBRARY_PREFIX@NovaUiBinding@CMAKE_SHARED_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_LIBDIR@/@CMAKE_IMPORT_LIBRARY_PREFIX@NovaUiBinding@CMAKE_IMPORT_LIBRARY_SUFFIX@"
        "@CMAKE_INSTALL_BINDIR@/NovaUiBinding@CMAKE_SHARED_LIBRARY_SUFFIX@")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaUiLayout installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_ui_layout EXPORT NovaUiLayoutTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
if(NOVA_UI_CONTROLS)
    install(TARGETS nova_ui_controls EXPORT NovaUiLayoutTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
endif()
if(NOVA_UI_IME_WIN32)
    install(TARGETS nova_ui_ime_win32 EXPORT NovaUiLayoutTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
endif()
if(NOVA_UI_TEXT_WIN32)
    install(TARGETS nova_ui_text_win32 EXPORT NovaUiLayoutTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
endif()
if(NOVA_UI_BINDING)
    install(TARGETS NovaUiBinding EXPORT NovaUiLayoutTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}" LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}" FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
endif()
install(EXPORT NovaUiLayoutTargets NAMESPACE Nova:: DESTINATION "${_dir}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaUiLayoutConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaUiLayoutConfigVersion.cmake" DESTINATION "${_dir}")
