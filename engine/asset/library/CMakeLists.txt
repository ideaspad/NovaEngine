cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaResources VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
option(NOVA_RESOURCES_WORLD "Build the optional bridge to NovaWorld" OFF)
option(NOVA_WORLD_UPDATES "Build the development-only World update bridge" OFF)
option(NOVA_SHIPPING "Build the shipping profile" ON)
option(NOVA_RESOURCES_SHIPPING_STRIP "Strip development-only sourceMap/sources.json parsing from nova_resources" OFF)
if(NOVA_WORLD_UPDATES AND NOT NOVA_SHIPPING STREQUAL "OFF")
    message(FATAL_ERROR "NOVA_WORLD_UPDATES requires NOVA_SHIPPING=OFF")
endif()
if(NOVA_WORLD_UPDATES AND NOT NOVA_RESOURCES_WORLD)
    message(FATAL_ERROR "NOVA_WORLD_UPDATES requires NOVA_RESOURCES_WORLD=ON")
endif()
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

set(_config_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaResources")
# CMake can reuse a same-timestamp archive. Check package-owned paths
# before installing anything, allowing unrelated SDKs in this prefix.
string(CONFIGURE [=[
foreach(_item IN ITEMS
    "@_config_dir@"
    "@CMAKE_INSTALL_LIBDIR@/nova_resources.lib"
    "@CMAKE_INSTALL_LIBDIR@/libnova_resources.a"
    "@CMAKE_INSTALL_LIBDIR@/nova_world_resources.lib"
    "@CMAKE_INSTALL_LIBDIR@/libnova_world_resources.a"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/resources.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/resources_change.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_resources_bridge.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/world_update_bridge.hpp")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaResources installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")

function(resource_library name export_name header)
    add_library(${name} STATIC ${ARGN})
    add_library(Nova::${export_name} ALIAS ${name})
    set_target_properties(${name} PROPERTIES EXPORT_NAME ${export_name} CXX_EXTENSIONS OFF
        NOVA_WORLD_UPDATES "${NOVA_WORLD_UPDATES}" EXPORT_PROPERTIES NOVA_WORLD_UPDATES
        UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON POSITION_INDEPENDENT_CODE ON)
    target_compile_features(${name} PUBLIC cxx_std_20)
    target_sources(${name} PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/${header})
    # With localized cl.exe, a mismatched /showIncludes prefix can leave
    # Ninja with zero dependencies. Keep allocations and destructors in sync
    # across the core and bridge even when automatic scanning misses a header.
    if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
        set(layout
            src/catalog.hpp src/store.hpp src/changes.hpp src/owner_read.hpp src/texture_port.hpp
            public/nova/resources.hpp public/nova/resources_change.hpp public/nova/${header}
            ../private/sha256.hpp
            ../../foundation/memory/allocator.hpp ../../foundation/memory/capacity.hpp
            ../../foundation/memory/ownership.hpp ../../foundation/sequence/array.hpp
            ../../foundation/sequence/span.hpp)
        if(name STREQUAL "nova_world_resources" AND NOVA_WORLD_UPDATES)
            list(APPEND layout public/nova/world_update_bridge.hpp)
        endif()
        list(REMOVE_DUPLICATES layout)
        list(TRANSFORM layout PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/")
        foreach(owner IN ITEMS Nova::Runtime Nova::World)
            if(TARGET ${owner})
                get_target_property(headers ${owner} HEADER_SET)
                if(headers)
                    list(APPEND layout ${headers})
                endif()
            endif()
        endforeach()
        set_property(SOURCE ${ARGN} APPEND PROPERTY OBJECT_DEPENDS "${layout}")
    endif()
    if(MSVC)
        target_compile_options(${name} PRIVATE /W4 /permissive- /GR- /EHs-c- /utf-8 /fp:precise)
        target_compile_definitions(${name} PRIVATE _HAS_EXCEPTIONS=0)
    else()
        target_compile_options(${name} PRIVATE -Wall -Wextra -Wpedantic -fno-exceptions -fno-rtti -ffp-contract=off)
    endif()
    install(TARGETS ${name} EXPORT Nova${export_name}Targets
        ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    install(EXPORT Nova${export_name}Targets NAMESPACE Nova:: DESTINATION "${_config_dir}")
endfunction()

resource_library(nova_resources Resources resources.hpp
    src/resources.cpp src/catalog_json.cpp src/catalog_assets.cpp src/catalog_graph.cpp
    src/delivery.cpp src/pack.cpp src/block.cpp src/residency.cpp src/requests.cpp
    src/changes.cpp src/change_plan.cpp src/candidate.cpp src/batches.cpp src/retired.cpp src/texture_port.cpp
    ../../bridges/resources/resource_service.cpp)
set_target_properties(nova_resources PROPERTIES
    NOVA_RESOURCES_SHIPPING_STRIP "${NOVA_RESOURCES_SHIPPING_STRIP}")
set_property(TARGET nova_resources APPEND PROPERTY EXPORT_PROPERTIES NOVA_RESOURCES_SHIPPING_STRIP)
target_compile_definitions(nova_resources PRIVATE
    $<$<BOOL:${NOVA_RESOURCES_SHIPPING_STRIP}>:NOVA_RESOURCES_SHIPPING_STRIP=1>)
target_sources(nova_resources PUBLIC FILE_SET HEADERS FILES public/nova/resources_change.hpp)
target_include_directories(nova_resources PRIVATE src .. ../../foundation)
target_link_libraries(nova_resources PUBLIC Nova::Runtime)

# Keep this bridge out of both the core archive and the core export.
if(NOVA_RESOURCES_WORLD)
    find_package(NovaWorld 2.0.0 EXACT CONFIG REQUIRED)
    # A legacy World 2.0.0 has no update capability or target marker.
    get_target_property(_world_updates Nova::World NOVA_WORLD_UPDATES)
    if((NOVA_WORLD_UPDATES AND NOT _world_updates) OR (NOT NOVA_WORLD_UPDATES AND _world_updates))
        message(FATAL_ERROR "NovaWorld NOVA_WORLD_UPDATES mismatch")
    endif()
    resource_library(nova_world_resources WorldResources world_resources_bridge.hpp
        ../../bridges/resources/world_resources.cpp)
    if(NOVA_WORLD_UPDATES)
        target_sources(nova_world_resources PUBLIC FILE_SET HEADERS FILES public/nova/world_update_bridge.hpp)
        target_compile_definitions(nova_world_resources PUBLIC NOVA_WORLD_UPDATES=1)
    endif()
    target_include_directories(nova_world_resources PRIVATE src .. ../../foundation)
    target_link_libraries(nova_world_resources PUBLIC Nova::Resources Nova::World)
endif()

configure_package_config_file(NovaResourcesConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaResourcesConfig.cmake"
    INSTALL_DESTINATION "${_config_dir}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR CMAKE_INSTALL_LIBDIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaResourcesConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaResourcesConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaResourcesConfigVersion.cmake" DESTINATION "${_config_dir}")
