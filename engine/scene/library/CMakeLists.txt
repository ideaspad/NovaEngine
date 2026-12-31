cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaWorld VERSION 2.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
option(NOVA_WORLD_UPDATES "Build development-only World field exchange" OFF)
option(NOVA_SHIPPING "Build the shipping profile" ON)
if(NOVA_WORLD_UPDATES AND NOT NOVA_SHIPPING STREQUAL "OFF")
    message(FATAL_ERROR "NOVA_WORLD_UPDATES requires NOVA_SHIPPING=OFF")
endif()
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)

set(_sources
    src/world.cpp src/world_commit.cpp src/world_prefab.cpp
    ../../bridges/scene/world_service.cpp ../../bridges/scene/world_draw.cpp)
set(_headers public/nova/world.hpp public/nova/world_resources.hpp
    public/nova/world_prefab.hpp public/nova/world_draw.hpp)
if(NOVA_WORLD_UPDATES)
    list(APPEND _sources src/world_update.cpp)
    list(APPEND _headers public/nova/world_update.hpp)
endif()
add_library(nova_world STATIC ${_sources})
add_library(Nova::World ALIAS nova_world)
set_target_properties(nova_world PROPERTIES EXPORT_NAME World CXX_EXTENSIONS OFF
    NOVA_WORLD_UPDATES "${NOVA_WORLD_UPDATES}" EXPORT_PROPERTIES NOVA_WORLD_UPDATES
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_world PUBLIC cxx_std_20)
target_link_libraries(nova_world PUBLIC Nova::Runtime)
target_sources(nova_world PUBLIC FILE_SET HEADERS BASE_DIRS public FILES ${_headers})
if(NOVA_WORLD_UPDATES)
    target_compile_definitions(nova_world PUBLIC NOVA_WORLD_UPDATES=1)
endif()
target_include_directories(nova_world PRIVATE src ../../foundation)
if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    # Localized /showIncludes can leave Ninja without any header dependencies.
    # Rebuild every reader of the private Store layout together.
    set(_layout src/world_internal.hpp ${_headers}
        ../../foundation/hash/flat_hash_map.hpp ../../foundation/hash/hash.hpp
        ../../foundation/math/transform2d.hpp ../../foundation/math/vec2.hpp
        ../../foundation/memory/allocator.hpp ../../foundation/memory/capacity.hpp
        ../../foundation/memory/ownership.hpp ../../foundation/sequence/array.hpp
        ../../foundation/sequence/span.hpp ../../foundation/text/string_view.hpp
        ../../foundation/text/utf8.hpp)
    list(TRANSFORM _layout PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
    get_target_property(_runtime_headers Nova::Runtime HEADER_SET)
    list(APPEND _layout ${_runtime_headers})
    set_property(SOURCE ${_sources} APPEND PROPERTY OBJECT_DEPENDS "${_layout}")
endif()
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(nova_world PRIVATE /W4 /permissive- /GR- /EHs-c- /utf-8 /fp:precise)
    target_compile_definitions(nova_world PRIVATE _HAS_EXCEPTIONS=0)
else()
    target_compile_options(nova_world PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti -ffp-contract=off)
endif()

set(_config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaWorld")
# CMake can reuse a same-timestamp archive. Check package-owned paths
# before installing anything, allowing unrelated SDKs in this prefix.
string(CONFIGURE [=[
foreach(_item IN ITEMS
    "@_config_dir@"
    "@CMAKE_INSTALL_LIBDIR@/nova_world.lib"
    "@CMAKE_INSTALL_LIBDIR@/libnova_world.a"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_draw.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_resources.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_prefab.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_update.hpp")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaWorld installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_world EXPORT NovaWorldTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaWorldTargets NAMESPACE Nova:: DESTINATION "${_config_dir}")
configure_package_config_file(NovaWorldConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaWorldConfig.cmake"
    INSTALL_DESTINATION "${_config_dir}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaWorldConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaWorldConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaWorldConfigVersion.cmake" DESTINATION "${_config_dir}")
