cmake_minimum_required(VERSION 3.23)
project(NovaGraphics VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
option(NOVA_GRAPHICS_TESTS "Build an isolated device fault-injection variant" OFF)
option(NOVA_SHIPPING "Exclude development facilities" ON)
option(NOVA_GRAPHICS_TRACE "Expose the development-only submission observer" OFF)
option(NOVA_GRAPHICS_METAL "Build the iOS Metal graphics backend (Apple arm64 iPhoneOS only)" OFF)
if(NOVA_GRAPHICS_TRACE AND NOVA_SHIPPING)
    message(FATAL_ERROR "Graphics trace is unavailable in shipping builds")
endif()
if(NOVA_GRAPHICS_TESTS AND NOVA_SHIPPING)
    message(FATAL_ERROR "Device fault injection is unavailable in shipping builds")
endif()

find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS WorldResources)
if(NOT NovaResources_TEXTURE_PORT_VERSION STREQUAL "1")
    message(FATAL_ERROR "Rebuild with NovaResources texture port 1")
endif()
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(_generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(_shaders "${_generated}/quad_shaders.hpp")
set(_src "${CMAKE_CURRENT_SOURCE_DIR}/src")
set(_rhi "${CMAKE_CURRENT_SOURCE_DIR}/../rhi")
set(_foundation "${CMAKE_CURRENT_SOURCE_DIR}/../../foundation")
set(_port "${CMAKE_CURRENT_SOURCE_DIR}/../../asset/library/src")
file(MAKE_DIRECTORY "${_generated}")
set(NOVA_ANDROID_BACKEND "gles3" CACHE STRING "Android graphics backend: gles3 or vulkan")
set(_args)
set(_extra_units)
if(EMSCRIPTEN)
    set(_backend webgl2)
    set(_define NOVA_BACKEND_WEBGL2)
    set(_platform backends/webgl2/webgl2_device.cpp backends/webgl2/webgl2_commands.cpp)
    set(_inputs "${_src}/quad.vert" "${_src}/quad.frag")
elseif(ANDROID)
    if(NOVA_ANDROID_BACKEND STREQUAL "gles3")
        set(_backend gles3)
        set(_define NOVA_BACKEND_GLES3)
        set(_platform)
        set(_extra_units "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/gles3/gles3_device.cpp")
        set(_inputs "${_src}/quad.vert" "${_src}/quad.frag")
    elseif(NOVA_ANDROID_BACKEND STREQUAL "vulkan")
        set(_backend vulkan)
        set(_define NOVA_BACKEND_VULKAN)
        set(_platform backends/vulkan/vulkan_device.cpp backends/vulkan/vma.cpp)
        find_path(NOVA_VMA_INCLUDE vk_mem_alloc.h REQUIRED)
        find_program(NOVA_GLSLC NAMES glslc.exe glslc REQUIRED)
        set(_inputs "${_src}/quad_vk.vert" "${_src}/quad_vk.frag" "${NOVA_GLSLC}")
        set(_args --glslc "${NOVA_GLSLC}")
    else()
        message(FATAL_ERROR "NOVA_ANDROID_BACKEND must be gles3 or vulkan, got ${NOVA_ANDROID_BACKEND}")
    endif()
elseif(WIN32 AND MSVC AND CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(_backend d3d12)
    set(_define NOVA_BACKEND_D3D12)
    set(_platform backends/d3d12/d3d12_device.cpp)
    find_program(NOVA_DXC NAMES dxc.exe REQUIRED)
    set(_inputs "${_src}/quad.hlsl" "${NOVA_DXC}")
    set(_args --dxc "${NOVA_DXC}")
elseif(APPLE AND NOVA_GRAPHICS_METAL)
    # ADR-0031: iPhoneOS arm64 + Metal baseline (iOS 15.0+, Apple3, MSL 2.4; Simulator forbidden).
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64" OR
       CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
        message(FATAL_ERROR "NovaGraphics Metal backend requires arm64 iPhoneOS (ADR-0031: iOS 15.0+, non-simulator)")
    endif()
    if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "15.0")
        message(FATAL_ERROR "NovaGraphics Metal backend requires CMAKE_OSX_DEPLOYMENT_TARGET >= 15.0 (ADR-0031)")
    endif()
    enable_language(OBJCXX)
    set(_backend metal)
    set(_define NOVA_BACKEND_METAL)
    set(_backend_source src/metal.mm)
    set(_platform backends/metal/metal_device.mm)
    find_program(NOVA_XCRUN NAMES xcrun REQUIRED)
else()
    message(FATAL_ERROR "NovaGraphics requires MSVC x64/D3D12, Emscripten/WebGL2, Android (GLES3/Vulkan), or Apple iOS/Metal (NOVA_GRAPHICS_METAL=ON)")
endif()
if(NOT DEFINED _backend_source)
    set(_backend_source src/${_backend}.cpp)
endif()
if(APPLE AND NOVA_GRAPHICS_METAL)
    set(_metal_air "${_generated}/quad_metal.air")
    set(_metal_lib "${_generated}/quad_metal.metallib")
    set(_metal_emit "import hashlib,os,pathlib,sys,tempfile; p=pathlib.Path(sys.argv[1]); o=pathlib.Path(sys.argv[2]); d=p.read_bytes(); assert len(d)>4 and d[:4]==b'MTLB', 'invalid metallib'; h=hashlib.sha256(d).digest(); arr=lambda n,b: f'inline constexpr unsigned char {n}[] = {{\\n' + '\\n'.join('    ' + ', '.join(f'0x{x:02x}' for x in b[i:i+16]) + ',' for i in range(0,len(b),16)) + '\\n}};'; txt='\\n\\n'.join(('#pragma once','namespace nova::graphics::detail {',arr('kVertexShader',d),arr('kFragmentShader',d),arr('kVertexShaderDigest',h),arr('kFragmentShaderDigest',h),'} // namespace nova::graphics::detail'))+'\\n'; o.parent.mkdir(parents=True,exist_ok=True); fd,tmp=tempfile.mkstemp(dir=o.parent,suffix='.hpp'); os.write(fd,txt.encode('ascii')); os.close(fd); os.replace(tmp,o)")
    add_custom_command(OUTPUT "${_shaders}"
        COMMAND "${NOVA_XCRUN}" --sdk iphoneos metal -std=ios-metal2.4
            "-mios-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}"
            -c "${_src}/quad_metal.metal" -o "${_metal_air}"
        COMMAND "${NOVA_XCRUN}" --sdk iphoneos metal
            "-mios-version-min=${CMAKE_OSX_DEPLOYMENT_TARGET}"
            "${_metal_air}" -o "${_metal_lib}"
        COMMAND "${Python3_EXECUTABLE}" -B -c "${_metal_emit}" "${_metal_lib}" "${_shaders}"
        DEPENDS "${_src}/quad_metal.metal" VERBATIM)
else()
    add_custom_command(OUTPUT "${_shaders}"
        COMMAND "${Python3_EXECUTABLE}" -B "${_src}/build_shaders.py"
            --backend ${_backend} --out "${_shaders}" ${_args}
        DEPENDS "${_src}/build_shaders.py" ${_inputs} VERBATIM)
endif()

# Select only the existing RHI and platform units. A standalone source
# distribution needs neither the legacy test hosts nor the root build.
set(_rhi_units device/rhi_types.cpp device/device_base.cpp device/release_owner.cpp
    resources/format.cpp resources/descriptors.cpp resources/upload_ring.cpp
    resources/deferred_deletion.cpp binding/binding.cpp binding/pipeline.cpp
    binding/pipeline_cache.cpp commands/command_stream.cpp commands/command_encoder.cpp
    sync/barrier_compiler.cpp sync/tracker.cpp ${_platform})
list(TRANSFORM _rhi_units PREPEND "${_rhi}/")
set(_units src/graphics.cpp ${_backend_source} src/pipeline.cpp src/vertices.cpp
    src/render.cpp src/packet.cpp src/upload.cpp src/retire.cpp src/images.cpp src/first_use.cpp)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
add_library(nova_graphics STATIC ${_units} "${_shaders}" ${_rhi_units} ${_extra_units} "${_foundation}/nova_foundation.cpp")
add_library(Nova::Graphics ALIAS nova_graphics)
set_target_properties(nova_graphics PROPERTIES EXPORT_NAME Graphics CXX_EXTENSIONS OFF
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_graphics PUBLIC cxx_std_20)
target_sources(nova_graphics PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/graphics.hpp)
target_include_directories(nova_graphics PRIVATE "${_generated}" "${_rhi}" "${_rhi}/backends/${_backend}"
    "${_foundation}" "${_port}")
if(ANDROID AND NOVA_ANDROID_BACKEND STREQUAL "gles3")
    target_include_directories(nova_graphics PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../platform/gles3")
elseif(ANDROID AND NOVA_ANDROID_BACKEND STREQUAL "vulkan")
    target_include_directories(nova_graphics SYSTEM PRIVATE "${NOVA_VMA_INCLUDE}")
    target_compile_definitions(nova_graphics PRIVATE VMA_STATIC_VULKAN_FUNCTIONS=0 VMA_DYNAMIC_VULKAN_FUNCTIONS=1)
endif()
target_link_libraries(nova_graphics PUBLIC Nova::WorldResources)
target_compile_definitions(nova_graphics PRIVATE ${_define}=1 NOVA_RHI_ENABLE_TEST_HOOKS=0
    NOVA_SHIPPING=$<BOOL:${NOVA_SHIPPING}>)
if(MSVC)
    target_compile_options(nova_graphics PRIVATE /W4 /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise)
    target_compile_definitions(nova_graphics PRIVATE _HAS_EXCEPTIONS=0)
    target_link_libraries(nova_graphics PRIVATE d3d12 dxgi user32)
else()
    target_compile_options(nova_graphics PRIVATE -Wall -Wextra -fno-exceptions -fno-rtti -ffp-contract=off)
    if(EMSCRIPTEN)
        target_link_options(nova_graphics INTERFACE -sMIN_WEBGL_VERSION=2 -sMAX_WEBGL_VERSION=2)
    elseif(ANDROID)
        if(NOVA_ANDROID_BACKEND STREQUAL "gles3")
            target_link_libraries(nova_graphics INTERFACE EGL GLESv3 android log)
        else()
            target_link_libraries(nova_graphics INTERFACE vulkan android log)
        endif()
    elseif(APPLE AND NOVA_GRAPHICS_METAL)
        set_target_properties(nova_graphics PROPERTIES
            OBJCXX_STANDARD 20
            OBJCXX_STANDARD_REQUIRED YES
            OBJCXX_EXTENSIONS OFF)
        target_compile_definitions(nova_graphics PRIVATE NOVA_GRAPHICS_METAL=1)
        target_compile_options(nova_graphics PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc -fblocks>)
        target_link_libraries(nova_graphics INTERFACE
            "-framework Metal" "-framework QuartzCore" "-framework Foundation")
    endif()
endif()
if(NOVA_GRAPHICS_TRACE)
    target_sources(nova_graphics PUBLIC FILE_SET HEADERS FILES public/nova/graphics_trace.hpp)
    target_compile_definitions(nova_graphics PRIVATE NOVA_GRAPHICS_TRACE=1)
endif()
if(NOVA_GRAPHICS_TESTS)
    target_sources(nova_graphics PUBLIC FILE_SET HEADERS FILES public/nova/graphics_test.hpp)
    target_compile_definitions(nova_graphics PRIVATE NOVA_GRAPHICS_TESTS=1)
    if(MSVC)
        target_compile_definitions(nova_graphics PRIVATE NOVA_D3D12_LOCAL_RECOVERY_TEST=1)
    endif()
endif()

# Keep layout changes visible with localized MSVC /showIncludes.
if(MSVC AND CMAKE_GENERATOR MATCHES "Ninja")
    file(GLOB_RECURSE _layout CONFIGURE_DEPENDS
        "${_foundation}/*.hpp" "${_rhi}/*.hpp" "${_rhi}/backends/${_backend}/*.inc")
    list(APPEND _layout "${_src}/graphics_internal.hpp" "${_port}/texture_port.hpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/graphics.hpp")
    if(NOVA_GRAPHICS_TESTS)
        list(APPEND _layout "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/graphics_test.hpp")
    endif()
    if(NOVA_GRAPHICS_TRACE)
        list(APPEND _layout "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/graphics_trace.hpp")
    endif()
    foreach(owner IN ITEMS Nova::Runtime Nova::World Nova::Resources Nova::WorldResources)
        get_target_property(_headers ${owner} HEADER_SET)
        if(_headers)
            list(APPEND _layout ${_headers})
        endif()
    endforeach()
    set_property(SOURCE ${_units} ${_rhi_units} "${_foundation}/nova_foundation.cpp"
        APPEND PROPERTY OBJECT_DEPENDS "${_layout}")
    set_property(SOURCE src/pipeline.cpp APPEND PROPERTY OBJECT_DEPENDS "${_shaders}")
endif()

set(_dir "${CMAKE_INSTALL_LIBDIR}/cmake/NovaGraphics")
# Guard this package against timestamp collisions without excluding other packages.
string(CONFIGURE [=[
foreach(_item IN ITEMS
    "@_dir@" "@CMAKE_INSTALL_LIBDIR@/nova_graphics.lib" "@CMAKE_INSTALL_LIBDIR@/libnova_graphics.a"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/graphics.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/graphics_test.hpp"
    "@CMAKE_INSTALL_INCLUDEDIR@/nova/graphics_trace.hpp")
    cmake_path(APPEND CMAKE_INSTALL_PREFIX "${_item}" OUTPUT_VARIABLE _absolute)
    set(_prior "$ENV{DESTDIR}${_absolute}")
    if(EXISTS "${_prior}" OR IS_SYMLINK "${_prior}")
        message(FATAL_ERROR "NovaGraphics installation conflict: ${_prior}")
    endif()
endforeach()
]=] _preflight @ONLY)
install(CODE "${_preflight}")
install(TARGETS nova_graphics EXPORT NovaGraphicsTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaGraphicsTargets NAMESPACE Nova:: DESTINATION "${_dir}")
configure_package_config_file(NovaGraphicsConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaGraphicsConfig.cmake"
    INSTALL_DESTINATION "${_dir}" PATH_VARS CMAKE_INSTALL_INCLUDEDIR)
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaGraphicsConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaGraphicsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaGraphicsConfigVersion.cmake" DESTINATION "${_dir}")
