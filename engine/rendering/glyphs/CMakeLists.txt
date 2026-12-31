cmake_minimum_required(VERSION 3.23)
project(NovaGlyphs VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "NovaGlyphs requires 64-bit Windows with MSVC and DirectWrite")
endif()

# A separate DLL keeps DirectWrite and Win32 types off the public interface.
add_library(nova_glyphs SHARED src/win32.cpp)
add_library(Nova::Glyphs ALIAS nova_glyphs)
set_target_properties(nova_glyphs PROPERTIES
    EXPORT_NAME Glyphs OUTPUT_NAME NovaGlyphs
    CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_sources(nova_glyphs PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/glyphs.h)
target_compile_features(nova_glyphs PRIVATE cxx_std_20)
target_compile_definitions(nova_glyphs PRIVATE NOVA_GLYPHS_BUILD=1 _HAS_EXCEPTIONS=0)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")
target_compile_options(nova_glyphs PRIVATE /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /Zc:__cplusplus /fp:precise)
target_link_libraries(nova_glyphs PRIVATE dwrite)

set(_config "${CMAKE_INSTALL_LIBDIR}/cmake/NovaGlyphs")
configure_package_config_file(NovaGlyphsConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaGlyphsConfig.cmake"
    INSTALL_DESTINATION "${_config}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaGlyphsConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(TARGETS nova_glyphs EXPORT NovaGlyphsTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaGlyphsTargets NAMESPACE Nova:: DESTINATION "${_config}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaGlyphsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaGlyphsConfigVersion.cmake" DESTINATION "${_config}")
