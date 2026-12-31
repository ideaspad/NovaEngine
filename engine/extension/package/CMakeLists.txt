cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaModules VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

option(NOVA_BUILD_SERVICES "Build the optional Runtime service library" ON)
set(_config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaModules")
set(_tool_dir "${CMAKE_INSTALL_DATADIR}/NovaModules")
set(_public "${CMAKE_CURRENT_LIST_DIR}/../public")

# Registration is also used by tooling with no Runtime or application.
add_library(nova_modules INTERFACE)
add_library(Nova::Modules ALIAS nova_modules)
set_target_properties(nova_modules PROPERTIES EXPORT_NAME Modules)
target_compile_features(nova_modules INTERFACE cxx_std_20)
target_sources(nova_modules INTERFACE FILE_SET HEADERS BASE_DIRS "${_public}"
    FILES "${_public}/nova/modules.hpp")
install(TARGETS nova_modules EXPORT NovaModulesTargets
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaModulesTargets NAMESPACE Nova:: DESTINATION "${_config_dir}")
install(FILES "${CMAKE_CURRENT_LIST_DIR}/../../bridges/registration/generate.py"
    DESTINATION "${_tool_dir}")

if(NOVA_BUILD_SERVICES)
    set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
    set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
    find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)
    add_library(nova_services STATIC ../services.cpp)
    add_library(Nova::Services ALIAS nova_services)
    set_target_properties(nova_services PROPERTIES EXPORT_NAME Services
        CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON
        POSITION_INDEPENDENT_CODE ON)
    target_link_libraries(nova_services PUBLIC Nova::Modules Nova::Runtime)
    target_sources(nova_services PUBLIC FILE_SET HEADERS BASE_DIRS "${_public}"
        FILES "${_public}/nova/services.hpp")
    if(MSVC)
        # Remove CMake's default in this directory before disabling exceptions.
        string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
        target_compile_options(nova_services PRIVATE /W4 /permissive- /GR- /EHs-c- /utf-8)
        target_compile_definitions(nova_services PRIVATE _HAS_EXCEPTIONS=0)
    else()
        target_compile_options(nova_services PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti)
    endif()
    install(TARGETS nova_services EXPORT NovaServicesTargets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT NovaServicesTargets NAMESPACE Nova:: DESTINATION "${_config_dir}")
endif()

configure_package_config_file(NovaModulesConfig.cmake.in
    "${CMAKE_CURRENT_BINARY_DIR}/NovaModulesConfig.cmake"
    INSTALL_DESTINATION "${_config_dir}"
    PATH_VARS CMAKE_INSTALL_INCLUDEDIR _tool_dir)
set(_nova_version_options)
if(NOT NOVA_BUILD_SERVICES)
    # A host can generate registrations for wasm32 from the same headers and
    # Python tool. A package containing a native archive still checks its ABI.
    list(APPEND _nova_version_options ARCH_INDEPENDENT)
endif()
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaModulesConfigVersion.cmake"
    COMPATIBILITY ExactVersion ${_nova_version_options})
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaModulesConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaModulesConfigVersion.cmake"
    DESTINATION "${_config_dir}")
