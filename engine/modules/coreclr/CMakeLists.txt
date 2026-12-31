cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaCoreClr VERSION 1.0.0 LANGUAGES CXX)
include(CMakePackageConfigHelpers)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows" OR NOT MSVC OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64")
    message(FATAL_ERROR "NovaCoreClr requires Windows x64 MSVC")
endif()
foreach(header IN ITEMS hostfxr.h coreclr_delegates.h)
    if(NOT EXISTS "${HOSTFXR_INCLUDE}/${header}")
        message(FATAL_ERROR "Set HOSTFXR_INCLUDE to the native .NET host pack containing ${header}")
    endif()
endforeach()
find_package(NovaLanguage CONFIG REQUIRED)
# Remove CMake's default exception mode in this directory only. MSVC diagnoses
# /EHsc followed by /EHs-c- as two contradictory options even with /WX.
string(REGEX REPLACE "(^| )/EHsc( |$)" " " CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
get_target_property(language_archive Nova::Language IMPORTED_LOCATION_RELEASE)
file(SHA256 "${language_archive}" language_hash)
file(SHA256 "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/coreclr.hpp" header_hash)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${language_archive}" "${NovaLanguage_MANIFEST}" public/nova/coreclr.hpp)

add_library(nova_coreclr STATIC src/coreclr.cpp)
add_library(Nova::CoreClr ALIAS nova_coreclr)
set_target_properties(nova_coreclr PROPERTIES EXPORT_NAME CoreClr CXX_EXTENSIONS OFF
    DISABLE_PRECOMPILE_HEADERS ON UNITY_BUILD OFF)
target_compile_features(nova_coreclr PUBLIC cxx_std_20)
target_compile_options(nova_coreclr PRIVATE /W4 /WX /permissive- /GR- /EHs-c- /utf-8)
target_compile_definitions(nova_coreclr PRIVATE _HAS_EXCEPTIONS=0)
target_include_directories(nova_coreclr SYSTEM PRIVATE "${HOSTFXR_INCLUDE}")
target_sources(nova_coreclr PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/coreclr.hpp)
target_link_libraries(nova_coreclr PUBLIC Nova::Language)

set(package lib/cmake/NovaCoreClr)
configure_package_config_file(NovaCoreClrConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaCoreClrConfig.cmake"
    INSTALL_DESTINATION "${package}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaCoreClrConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY ExactVersion)
install(CODE [[
    if(NOT CMAKE_INSTALL_CONFIG_NAME STREQUAL "Release")
        message(FATAL_ERROR "Use the Release configuration matching the installed language package")
    endif()
    foreach(item IN ITEMS include/nova/coreclr.hpp lib/nova_coreclr.lib lib/cmake/NovaCoreClr)
        set(path "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/${item}")
        if(EXISTS "${path}" OR IS_SYMLINK "${path}")
            message(FATAL_ERROR "Use a fresh prefix instead of replacing ${path}")
        endif()
    endforeach()
]])
install(TARGETS nova_coreclr EXPORT NovaCoreClrTargets ARCHIVE DESTINATION lib FILE_SET HEADERS DESTINATION include)
install(EXPORT NovaCoreClrTargets NAMESPACE Nova:: DESTINATION "${package}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaCoreClrConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaCoreClrConfigVersion.cmake" DESTINATION "${package}")
install(CODE [[
    set(prefix "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
    file(SHA256 "${prefix}/lib/nova_coreclr.lib" digest)
    file(WRITE "${prefix}/lib/cmake/NovaCoreClr/archive.sha256" "${digest}")
]])
