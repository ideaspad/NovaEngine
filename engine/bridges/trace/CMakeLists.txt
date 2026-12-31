cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaTrace VERSION 1.0.0 LANGUAGES CXX)
include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
option(NOVA_SHIPPING "Exclude development facilities" ON)
option(NOVA_GRAPHICS_TRACE "Allow the development observer" OFF)
option(NOVA_GRAPHICS_TESTS "Link the isolated test variant" OFF)
if(NOVA_SHIPPING OR NOT NOVA_GRAPHICS_TRACE)
    message(FATAL_ERROR "NovaTrace requires explicit development graphics")
endif()
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
# Test the imported target as well as directory variables. A rejected
# find_package(QUIET) can leave a stale variable behind for an older SDK.
get_target_property(_nova_trace_headers Nova::Graphics HEADER_SET)
if(NOT NovaGraphics_TRACE OR NovaGraphics_SHIPPING OR
   NOT "${_nova_trace_headers}" MATCHES "/nova/graphics_trace[.]hpp(;|$)")
    message(FATAL_ERROR "Rebuild graphics with the development observer")
endif()

set(_sources copy.cpp history.cpp region.cpp ../dev_session/request.cpp ../dev_session/response.cpp
    ../dev_session/inputs.cpp ../dev_session/controller.cpp ../dev_session/channel.cpp)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
add_library(nova_trace STATIC ${_sources})
add_library(Nova::Trace ALIAS nova_trace)
set_target_properties(nova_trace PROPERTIES EXPORT_NAME Trace CXX_EXTENSIONS OFF
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_trace PUBLIC cxx_std_20)
target_sources(nova_trace PUBLIC FILE_SET HEADERS BASE_DIRS public FILES
    public/nova/trace.hpp public/nova/trace_session.hpp)
target_link_libraries(nova_trace PUBLIC Nova::Graphics)
target_compile_definitions(nova_trace PRIVATE NOVA_SHIPPING=0 NOVA_GRAPHICS_TRACE=1
    $<$<BOOL:${NOVA_GRAPHICS_TESTS}>:NOVA_GRAPHICS_TESTS=1>)
if(MSVC)
    target_compile_options(nova_trace PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(nova_trace PRIVATE _HAS_EXCEPTIONS=0)
    if(CMAKE_GENERATOR MATCHES "Ninja")
        set(_layout "${CMAKE_CURRENT_SOURCE_DIR}/src.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/../dev_session/trace_internal.hpp")
        foreach(owner IN ITEMS nova_trace Nova::Graphics Nova::WorldResources Nova::Resources Nova::World Nova::Runtime)
            get_target_property(_files ${owner} HEADER_SET)
            if(_files)
                list(APPEND _layout ${_files})
            endif()
        endforeach()
        set_property(SOURCE ${_sources} APPEND PROPERTY OBJECT_DEPENDS "${_layout}")
    endif()
else()
    target_compile_options(nova_trace PRIVATE -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off)
endif()

set(_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaTrace")
# Guard this package against timestamp collisions without excluding other packages.
string(CONFIGURE [=[
foreach(_item IN ITEMS
    "@_dir@" "@CMAKE_INSTALL_LIBDIR@/nova_trace.lib" "@CMAKE_INSTALL_LIBDIR@/libnova_trace.a"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/trace.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/trace_session.hpp")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaTrace installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_trace EXPORT NovaTraceTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaTraceTargets NAMESPACE Nova:: DESTINATION "${_dir}")
configure_package_config_file(NovaTraceConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaTraceConfig.cmake"
    INSTALL_DESTINATION "${_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaTraceConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaTraceConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaTraceConfigVersion.cmake" DESTINATION "${_dir}")
