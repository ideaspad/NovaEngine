include_guard(GLOBAL)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

set(_nova_library "${CMAKE_CURRENT_LIST_DIR}/../../engine/library")
add_library(nova_runtime STATIC "${_nova_library}/src/runtime.cpp")
add_library(Nova::Runtime ALIAS nova_runtime)
set_target_properties(nova_runtime PROPERTIES EXPORT_NAME Runtime CXX_EXTENSIONS OFF
    DISABLE_PRECOMPILE_HEADERS ON UNITY_BUILD OFF POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_runtime PUBLIC cxx_std_20)
target_sources(nova_runtime PUBLIC FILE_SET HEADERS BASE_DIRS "${_nova_library}/public"
    FILES "${_nova_library}/public/nova/runtime.hpp" "${_nova_library}/public/nova/frame.hpp")
if(MSVC)
    target_compile_options(nova_runtime PRIVATE /W4 /permissive- /GR- /EHs-c- /utf-8)
    target_compile_definitions(nova_runtime PRIVATE _HAS_EXCEPTIONS=0)
else()
    target_compile_options(nova_runtime PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
endif()

set(_nova_package "${CMAKE_INSTALL_LIBDIR}/cmake/NovaRuntime")
install(TARGETS nova_runtime EXPORT NovaRuntimeTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaRuntimeTargets NAMESPACE Nova:: DESTINATION "${_nova_package}")
configure_package_config_file("${CMAKE_CURRENT_LIST_DIR}/NovaRuntimeConfig.cmake.in"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaRuntimeConfig.cmake" INSTALL_DESTINATION "${_nova_package}"
    PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaRuntimeConfigVersion.cmake"
    VERSION 1.0.0 COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaRuntimeConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaRuntimeConfigVersion.cmake" DESTINATION "${_nova_package}")
