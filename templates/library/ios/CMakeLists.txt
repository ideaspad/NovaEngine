cmake_minimum_required(VERSION 3.24)
project(NovaIosHost LANGUAGES CXX OBJCXX)

# ADR-0031: iPhoneOS arm64 + Metal baseline (iOS/iPadOS 15.0+, Xcode 27.0+, Apple3 / MSL 2.4).
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
    message(FATAL_ERROR "Nova iOS host requires arm64 iPhoneOS (got system='${CMAKE_SYSTEM_NAME}', arch='${CMAKE_OSX_ARCHITECTURES}')")
endif()
if(NOT DEFINED CMAKE_OSX_SYSROOT OR "${CMAKE_OSX_SYSROOT}" STREQUAL "" OR
   CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator" OR
   NOT (CMAKE_OSX_SYSROOT STREQUAL "iphoneos" OR CMAKE_OSX_SYSROOT MATCHES "/iPhoneOS[^/]*\\.sdk$"))
    message(FATAL_ERROR "Nova iOS host requires iPhoneOS device sysroot; Simulator is forbidden (got '${CMAKE_OSX_SYSROOT}')")
endif()
if(NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET OR
   NOT CMAKE_OSX_DEPLOYMENT_TARGET MATCHES "^([1-9][0-9]*)\\.(0|[1-9][0-9]*)(\\.(0|[1-9][0-9]*))?$" OR
   CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "15.0")
    message(FATAL_ERROR "ADR-0031 requires explicit CMAKE_OSX_DEPLOYMENT_TARGET >= 15.0 (got '${CMAKE_OSX_DEPLOYMENT_TARGET}')")
endif()
if(CMAKE_GENERATOR STREQUAL "Xcode")
    if(NOT DEFINED XCODE_VERSION OR "${XCODE_VERSION}" STREQUAL "" OR XCODE_VERSION VERSION_LESS "27.0")
        message(FATAL_ERROR "ADR-0031 requires Xcode 27.0 or later (found XCODE_VERSION='${XCODE_VERSION}')")
    endif()
endif()
if(DEFINED NOVA_XCODE_VERSION AND NOT "${NOVA_XCODE_VERSION}" STREQUAL "")
    if(NOT NOVA_XCODE_VERSION MATCHES "^[1-9][0-9]*\\.(0|[1-9][0-9]*)(\\.(0|[1-9][0-9]*))?$" OR
       NOVA_XCODE_VERSION VERSION_LESS "27.0")
        message(FATAL_ERROR "ADR-0031 requires Xcode 27.0 or later (got NOVA_XCODE_VERSION='${NOVA_XCODE_VERSION}')")
    endif()
endif()

option(NOVA_LIBRARY_MANAGED "Build the statically linked .NET iOS host library" OFF)
option(NOVA_LIBRARY_DEVELOPMENT "Use the development graphics SDK" OFF)
option(NOVA_ENABLE_DYNAMIC_PLUGINS "Dynamic plugin loading is forbidden on iOS (App Store static-only policy)" OFF)
if(NOVA_ENABLE_DYNAMIC_PLUGINS)
    message(FATAL_ERROR "Dynamic plugin loading is forbidden on iOS; use static library linking only")
endif()

set(NOVA_IOS_BACKEND "metal" CACHE STRING "Selected iOS graphics backend (metal only per ADR-0031)")
if(NOT NOVA_IOS_BACKEND STREQUAL "metal")
    message(FATAL_ERROR "NOVA_IOS_BACKEND must be metal per ADR-0031 (OpenGL ES and MoltenVK are forbidden)")
endif()

set(NOVA_IOS_BUNDLE_ID "org.novaengine.library" CACHE STRING "CFBundleIdentifier for Info.plist")
set(NOVA_IOS_APP_VERSION "1.0.0" CACHE STRING "CFBundleShortVersionString for Info.plist")
set(NOVA_IOS_BUILD_NUMBER "1" CACHE STRING "CFBundleVersion for Info.plist")
set(NOVA_IOS_MIN_OS_VERSION "${CMAKE_OSX_DEPLOYMENT_TARGET}" CACHE STRING "MinimumOSVersion for Info.plist (ADR-0031 >= 15.0)")
if(NOT NOVA_IOS_MIN_OS_VERSION MATCHES "^([1-9][0-9]*)\\.(0|[1-9][0-9]*)(\\.(0|[1-9][0-9]*))?$" OR
   NOVA_IOS_MIN_OS_VERSION VERSION_LESS "15.0")
    message(FATAL_ERROR "ADR-0031 requires NOVA_IOS_MIN_OS_VERSION >= 15.0 (got '${NOVA_IOS_MIN_OS_VERSION}')")
endif()
if(NOT NOVA_IOS_MIN_OS_VERSION STREQUAL CMAKE_OSX_DEPLOYMENT_TARGET)
    message(FATAL_ERROR "NOVA_IOS_MIN_OS_VERSION (${NOVA_IOS_MIN_OS_VERSION}) must match CMAKE_OSX_DEPLOYMENT_TARGET (${CMAKE_OSX_DEPLOYMENT_TARGET})")
endif()

string(LENGTH "${NOVA_LIBRARY_BUILD_ID}" id_length)
if(NOT id_length EQUAL 64 OR NOT NOVA_LIBRARY_BUILD_ID MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Expected a lowercase application BuildId")
endif()

set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_OBJCXX_EXTENSIONS OFF)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
set(NOVA_WORLD_UPDATES OFF)
set(NOVA_GRAPHICS_TESTS OFF)
set(NOVA_GRAPHICS_TRACE OFF)
if(NOVA_LIBRARY_DEVELOPMENT)
    set(NOVA_PROFILE dev)
    set(NOVA_SHIPPING OFF)
else()
    set(NOVA_PROFILE ship)
    set(NOVA_SHIPPING ON)
endif()

# Resolve installed iOS SDK prefixes explicitly without host search paths.
set(NovaRuntime_DIR "${NOVA_LIBRARY_SDK}/runtime/lib/cmake/NovaRuntime")
set(NovaHalo_DIR "${NOVA_LIBRARY_SDK}/ship/lib/cmake/NovaHalo")
# Do not resolve a missing sample dependency from the build host.
if(NOT EXISTS "${NovaHalo_DIR}/NovaHaloConfig.cmake")
    set(CMAKE_DISABLE_FIND_PACKAGE_NovaHalo ON)
endif()
set(NovaLanguage_DIR "${NOVA_LIBRARY_SDK}/language/lib/cmake/NovaLanguage")
set(NovaWorld_DIR "${NOVA_LIBRARY_SDK}/world/lib/cmake/NovaWorld")
set(resources_prefix "${NOVA_LIBRARY_SDK}/resources")
# Mirror platform_ios.resolve_resources_root. Only older single-prefix SDKs
# may omit the strip property. A partial shipping prefix must not fall back.
if(NOVA_SHIPPING)
    if(IS_SYMLINK "${resources_prefix}/ship")
        message(FATAL_ERROR "Invalid iOS shipping resources prefix")
    elseif(EXISTS "${resources_prefix}/ship")
        string(APPEND resources_prefix "/ship")
    endif()
endif()
foreach(role IN ITEMS resources world_resources)
    set(archive "${resources_prefix}/lib/libnova_${role}.a")
    if(NOT EXISTS "${archive}" OR IS_DIRECTORY "${archive}" OR IS_SYMLINK "${archive}")
        message(FATAL_ERROR "Missing or invalid iOS resource archive: ${archive}")
    endif()
endforeach()
set(NovaResources_DIR "${resources_prefix}/lib/cmake/NovaResources")
set(NovaGraphics_DIR "${NOVA_LIBRARY_SDK}/graphics/${NOVA_IOS_BACKEND}/${NOVA_PROFILE}/lib/cmake/NovaGraphics")
if(NOT EXISTS "${NovaGraphics_DIR}/NovaGraphicsConfig.cmake" AND
   EXISTS "${NOVA_LIBRARY_SDK}/graphics/${NOVA_PROFILE}/lib/cmake/NovaGraphics/NovaGraphicsConfig.cmake")
    set(NovaGraphics_DIR "${NOVA_LIBRARY_SDK}/graphics/${NOVA_PROFILE}/lib/cmake/NovaGraphics")
endif()
foreach(package IN ITEMS NovaRuntime NovaLanguage NovaWorld NovaResources NovaGraphics)
    if(NOT EXISTS "${${package}_DIR}/${package}Config.cmake")
        message(FATAL_ERROR "Missing ${${package}_DIR}/${package}Config.cmake")
    endif()
endforeach()
find_package(NovaLanguage 1.0.0 EXACT CONFIG REQUIRED NO_DEFAULT_PATH)
# Pre-profile SDKs always depended on the sample package.
if(NOT DEFINED NovaLanguage_HAS_HALO)
    set(NovaLanguage_HAS_HALO ON)
endif()
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED NO_DEFAULT_PATH)
get_property(has_strip TARGET Nova::Resources PROPERTY NOVA_RESOURCES_SHIPPING_STRIP SET)
if(has_strip OR EXISTS "${NOVA_LIBRARY_SDK}/resources/ship" OR IS_SYMLINK "${NOVA_LIBRARY_SDK}/resources/ship")
    get_target_property(stripped Nova::Resources NOVA_RESOURCES_SHIPPING_STRIP)
    if(NOT stripped STREQUAL NOVA_SHIPPING)
        message(FATAL_ERROR "Expected a matching iOS resources SDK for ${NOVA_PROFILE}")
    endif()
endif()
if(NOT NovaGraphics_BACKEND STREQUAL "metal" OR NovaGraphics_TESTS OR NovaGraphics_TRACE OR
   NOT NovaGraphics_SHIPPING STREQUAL NOVA_SHIPPING)
    message(FATAL_ERROR "Expected a matching iOS metal SDK without fault or trace support")
endif()

set(packages "${NovaLanguage_BUILD_ID}\n")
foreach(name IN ITEMS Graphics Language Halo WorldResources World Resources Runtime)
    if(name STREQUAL "Halo" AND NOT NovaLanguage_HAS_HALO)
        continue()
    endif()
    string(APPEND packages "$<TARGET_FILE:Nova::${name}>\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/packages.txt" CONTENT "${packages}")

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/Info.plist.in" "${CMAKE_CURRENT_BINARY_DIR}/Info.plist" @ONLY)

# App Store static-only policy: both native no-VM and managed builds produce a static
# host library (libnova_ios_host.a) linked statically with the SDK archives and zero .dylibs.
# The entry is selected separately. All other translation units share the project bridge.
file(GLOB_RECURSE project_cpp RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "../project/*.cpp")
list(REMOVE_ITEM project_cpp "../project/native.cpp")
set(common host.mm ${project_cpp} ../shared/application.cpp ../shared/content.cpp ../shared/frame.cpp)
if(NOVA_LIBRARY_MANAGED)
    add_library(nova_ios_host STATIC ${common})
else()
    # Only the no-VM executable owns UIApplicationMain. NativeAOT provides its own main.
    add_library(nova_ios_host STATIC ${common} native_main.mm ../project/native.cpp)
    target_link_libraries(nova_ios_host PUBLIC "-framework AVFAudio")
endif()

set_target_properties(nova_ios_host PROPERTIES
    CXX_STANDARD 20
    CXX_STANDARD_REQUIRED YES
    CXX_EXTENSIONS NO
    OBJCXX_STANDARD 20
    OBJCXX_STANDARD_REQUIRED YES
    OBJCXX_EXTENSIONS NO
    XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS iphoneos
    XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_ENABLE_BITCODE NO
    XCODE_ATTRIBUTE_SKIP_INSTALL YES)

target_include_directories(nova_ios_host PRIVATE . ../shared ../project ../generated)
target_link_libraries(nova_ios_host PUBLIC
    Nova::Graphics
    Nova::Language
    "-framework Metal"
    "-framework QuartzCore"
    "-framework UIKit"
    "-framework Foundation"
    "-framework CoreGraphics")
target_compile_features(nova_ios_host PRIVATE cxx_std_20)
target_compile_options(nova_ios_host PRIVATE
    -Wall -Wextra -Wpedantic -Werror -fno-rtti -fno-exceptions
    -ffile-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=nova/ios
    -ffile-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=nova/build
    -ffile-prefix-map=${NOVA_LIBRARY_SDK}=nova/sdk
    -fdebug-prefix-map=${CMAKE_CURRENT_SOURCE_DIR}=nova/ios
    -fdebug-prefix-map=${CMAKE_CURRENT_BINARY_DIR}=nova/build
    -fdebug-prefix-map=${NOVA_LIBRARY_SDK}=nova/sdk
    $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
target_compile_definitions(nova_ios_host PRIVATE
    NOVA_LIBRARY_MANAGED=$<BOOL:${NOVA_LIBRARY_MANAGED}>
    NOVA_LIBRARY_DEVELOPMENT=$<BOOL:${NOVA_LIBRARY_DEVELOPMENT}>
    NOVA_LIBRARY_BUILD_ID="${NOVA_LIBRARY_BUILD_ID}"
    NOVA_IOS_BACKEND_METAL=1
    NOVA_IOS_STATIC_PLUGINS_ONLY=1
    NOVA_ENABLE_DYNAMIC_PLUGINS=0)

if(NOVA_SHIPPING)
    target_compile_options(nova_ios_host PRIVATE -g0)
    target_compile_definitions(nova_ios_host PRIVATE NDEBUG=1 NOVA_SHIPPING=1)
    target_link_options(nova_ios_host INTERFACE -Wl,-S -Wl,-dead_strip)
    set_target_properties(nova_ios_host PROPERTIES
        XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS NO
        XCODE_ATTRIBUTE_DEPLOYMENT_POSTPROCESSING YES
        XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES
        XCODE_ATTRIBUTE_STRIP_STYLE "debugging")
endif()
target_link_options(nova_ios_host INTERFACE
    -ObjC
    "SHELL:-Xlinker -map -Xlinker \"${CMAKE_CURRENT_BINARY_DIR}/nova_ios_host.map\"")
