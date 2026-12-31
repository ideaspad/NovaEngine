cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaMetadata VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(_headers "${CMAKE_CURRENT_LIST_DIR}/../public")
set(_tools "${CMAKE_INSTALL_DATADIR}/NovaMetadata")
set(_package "${CMAKE_INSTALL_LIBDIR}/cmake/NovaMetadata")

add_library(nova_metadata INTERFACE)
add_library(Nova::Metadata ALIAS nova_metadata)
set_target_properties(nova_metadata PROPERTIES EXPORT_NAME Metadata)
target_compile_features(nova_metadata INTERFACE cxx_std_20)
target_sources(nova_metadata INTERFACE FILE_SET HEADERS BASE_DIRS "${_headers}"
    FILES "${_headers}/nova/metadata.hpp")

install(TARGETS nova_metadata EXPORT NovaMetadataTargets
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaMetadataTargets NAMESPACE Nova:: DESTINATION "${_package}")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/../../../tools/binding_generator/library_metadata.py"
    DESTINATION "${_tools}")

configure_package_config_file(NovaMetadataConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/NovaMetadataConfig.cmake"
    INSTALL_DESTINATION "${_package}"
    PATH_VARS CMAKE_INSTALL_INCLUDEDIR _tools)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaMetadataConfigVersion.cmake"
    COMPATIBILITY ExactVersion ARCH_INDEPENDENT)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaMetadataConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaMetadataConfigVersion.cmake"
    DESTINATION "${_package}")
