cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake)
project(NovaDirectPreview VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
option(NOVA_SHIPPING "Use the stripped Direct backend inside the development DLL" ON)
option(NOVA_DIRECT_PREVIEW_APPLICATION "Allow fixed integer clients in the Windows application SDK" OFF)
if(NOT (WIN32 AND CMAKE_SYSTEM_NAME STREQUAL "Windows" AND MSVC AND
        MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64" AND NOVA_SHIPPING))
    message(FATAL_ERROR "NovaDirectPreview requires the Windows x64 MSVC stripped Direct backend")
endif()

# Direct's internal Display layout and implementation must come from this same
# build. Its own installation and export set stay outside this opt-in package.
add_subdirectory(../direct direct EXCLUDE_FROM_ALL)
target_compile_definitions(nova_direct PRIVATE NOVA_DIRECT_PREVIEW_OCCLUSION=1)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_library(nova_direct_preview SHARED preview.cpp preview_internal.hpp)
add_library(Nova::DirectPreview ALIAS nova_direct_preview)
set_target_properties(nova_direct_preview PROPERTIES EXPORT_NAME DirectPreview OUTPUT_NAME NovaDirectPreview
    CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_compile_features(nova_direct_preview PUBLIC cxx_std_20)
target_sources(nova_direct_preview PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/direct_preview.hpp)
target_link_libraries(nova_direct_preview PRIVATE nova_direct user32)
target_compile_definitions(nova_direct_preview PRIVATE NOVA_DIRECT_PREVIEW_BUILD=1
    "$<$<BOOL:${NOVA_DIRECT_PREVIEW_APPLICATION}>:NOVA_DIRECT_PREVIEW_APPLICATION=1>"
    "$<TARGET_PROPERTY:nova_direct,COMPILE_DEFINITIONS>")
target_compile_options(nova_direct_preview PRIVATE "$<TARGET_PROPERTY:nova_direct,COMPILE_OPTIONS>" /WX)
target_include_directories(nova_direct_preview PRIVATE "$<TARGET_PROPERTY:nova_direct,INCLUDE_DIRECTORIES>")
if(CMAKE_GENERATOR MATCHES "Ninja")
    # Keep MSVC's localized include scanning from hiding a private layout change.
    file(GLOB_RECURSE _layout CONFIGURE_DEPENDS
        "../../rendering/library/*.hpp" "../../asset/library/src/*.hpp"
        "../../rendering/rhi/*.hpp" "../../foundation/*.hpp" "../../scene/library/public/*.hpp")
    set_property(SOURCE preview.cpp APPEND PROPERTY OBJECT_DEPENDS
        "${_layout}" "${CMAKE_CURRENT_SOURCE_DIR}/preview_internal.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/direct_preview.hpp")
endif()

set(_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaDirectPreview")
string(CONFIGURE [=[
foreach(_item IN ITEMS "@_dir@" "@CMAKE_INSTALL_LIBDIR@/NovaDirectPreview.lib"
        "@CMAKE_INSTALL_BINDIR@/NovaDirectPreview.dll" "@CMAKE_INSTALL_INCLUDEDIR@/nova/direct_preview.hpp")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaDirectPreview installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_direct_preview EXPORT NovaDirectPreviewTargets
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaDirectPreviewTargets NAMESPACE Nova:: DESTINATION "${_dir}")
configure_package_config_file(NovaDirectPreviewConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectPreviewConfig.cmake" INSTALL_DESTINATION "${_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaDirectPreviewConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectPreviewConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectPreviewConfigVersion.cmake" DESTINATION "${_dir}")
