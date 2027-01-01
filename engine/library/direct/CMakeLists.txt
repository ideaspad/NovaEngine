cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake)
project(NovaDirect VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
option(NOVA_SHIPPING "Build the shipping profile" ON)
if(NOT (WIN32 AND CMAKE_SYSTEM_NAME STREQUAL "Windows" AND MSVC AND
        MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64" AND NOVA_SHIPPING))
    message(FATAL_ERROR "NovaDirect requires Windows x64, MSVC and NOVA_SHIPPING=ON")
endif()

find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS Resources)
get_target_property(_strip Nova::Resources NOVA_RESOURCES_SHIPPING_STRIP)
if(NOT _strip OR NOT NovaResources_TEXTURE_PORT_VERSION STREQUAL "1" OR
   EXISTS "${NovaResources_DIR}/NovaWorldResourcesTargets.cmake")
    message(FATAL_ERROR "NovaDirect requires NovaResources texture port 1, NOVA_RESOURCES_WORLD=OFF and NOVA_RESOURCES_SHIPPING_STRIP=ON")
endif()

set(_engine "${CMAKE_CURRENT_SOURCE_DIR}/../..")
set(_graphics "${_engine}/rendering/library")
set(_src "${_graphics}/src")
set(_rhi "${_engine}/rendering/rhi")
set(_foundation "${_engine}/foundation")
set(_port "${_engine}/asset/library/src")
set(_world "${_engine}/scene/library/public")
set(_generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(_shaders "${_generated}/quad_shaders.hpp")
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_program(NOVA_DXC NAMES dxc.exe REQUIRED)
add_custom_command(OUTPUT "${_shaders}"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_generated}"
    COMMAND "${Python3_EXECUTABLE}" -B "${_src}/build_shaders.py"
        --backend d3d12 --out "${_shaders}" --dxc "${NOVA_DXC}"
    DEPENDS "${_src}/build_shaders.py" "${_src}/quad.hlsl" "${NOVA_DXC}" VERBATIM)

# NOVA_GRAPHICS_DIRECT selects the renderer entry without World store submission.
# World record declarations are a private implementation detail of the packet path.
set(_render_units graphics.cpp d3d12.cpp pipeline.cpp vertices.cpp render.cpp packet.cpp
    upload.cpp retire.cpp images.cpp first_use.cpp)
list(TRANSFORM _render_units PREPEND "${_src}/")
set(_rhi_units device/rhi_types.cpp device/device_base.cpp device/release_owner.cpp
    resources/format.cpp resources/descriptors.cpp resources/upload_ring.cpp
    resources/deferred_deletion.cpp binding/binding.cpp binding/pipeline.cpp
    binding/pipeline_cache.cpp commands/command_stream.cpp commands/command_encoder.cpp
    sync/barrier_compiler.cpp sync/tracker.cpp backends/d3d12/d3d12_device.cpp)
list(TRANSFORM _rhi_units PREPEND "${_rhi}/")
set(_units direct.cpp ${_render_units} ${_rhi_units} "${_foundation}/nova_foundation.cpp")
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
add_library(nova_direct STATIC ${_units} "${_shaders}")
add_library(Nova::Direct ALIAS nova_direct)
set_target_properties(nova_direct PROPERTIES EXPORT_NAME Direct CXX_EXTENSIONS OFF
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_direct PUBLIC cxx_std_20)
target_sources(nova_direct PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/direct.hpp)
target_include_directories(nova_direct PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${_generated}" "${_graphics}/public" "${_src}"
    "${_world}" "${_port}" "${_foundation}" "${_rhi}" "${_rhi}/backends/d3d12")
target_compile_definitions(nova_direct PRIVATE NOVA_BACKEND_D3D12=1 NOVA_RHI_ENABLE_TEST_HOOKS=0
    NOVA_GRAPHICS_DIRECT=1 NOVA_SHIPPING=1 _HAS_EXCEPTIONS=0)
target_compile_options(nova_direct PRIVATE /W4 /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise /Gy /Gw)
target_link_libraries(nova_direct PUBLIC Nova::Resources PRIVATE d3d12 dxgi user32)

# Match the existing renderer's incremental checks with localized MSVC output.
if(CMAKE_GENERATOR MATCHES "Ninja")
    file(GLOB_RECURSE _layout CONFIGURE_DEPENDS
        "${_foundation}/*.hpp" "${_rhi}/*.hpp" "${_rhi}/backends/d3d12/*.inc" "${_world}/*.hpp")
    list(APPEND _layout "${_src}/graphics_internal.hpp" "${_port}/texture_port.hpp"
        "${_graphics}/public/nova/graphics.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/direct.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/direct_internal.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/application_port.hpp")
    foreach(_owner IN ITEMS Nova::Runtime Nova::Resources)
        get_target_property(_headers ${_owner} HEADER_SET)
        if(_headers)
            list(APPEND _layout ${_headers})
        endif()
    endforeach()
    set_property(SOURCE ${_units} APPEND PROPERTY OBJECT_DEPENDS "${_layout}")
    set_property(SOURCE "${_src}/pipeline.cpp" APPEND PROPERTY OBJECT_DEPENDS "${_shaders}")
endif()

set(_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaDirect")
string(CONFIGURE [=[
foreach(_item IN ITEMS "@_dir@" "@CMAKE_INSTALL_LIBDIR@/nova_direct.lib" "@CMAKE_INSTALL_INCLUDEDIR@/nova/direct.hpp")
    get_filename_component(_absolute "${_item}" ABSOLUTE BASE_DIR "${CMAKE_INSTALL_PREFIX}")
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaDirect installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_direct EXPORT NovaDirectTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaDirectTargets NAMESPACE Nova:: DESTINATION "${_dir}")
configure_package_config_file(NovaDirectConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectConfig.cmake"
    INSTALL_DESTINATION "${_dir}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaDirectConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaDirectConfigVersion.cmake" DESTINATION "${_dir}")
