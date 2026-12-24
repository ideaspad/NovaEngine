include("${CMAKE_CURRENT_LIST_DIR}/ios_baseline.cmake")
nova_validate_ios_baseline()
foreach(component nova_platform_core nova_runtime_2d nova_ui nova_rhi_metal)
    if(NOT TARGET ${component})
        message(FATAL_ERROR "nova_ios_shell requires ${component}")
    endif()
endforeach()

add_library(nova_ios_shell STATIC ios_host.mm core_text.mm)
target_include_directories(nova_ios_shell PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(nova_ios_shell PRIVATE -fobjc-arc -fno-exceptions -fno-rtti)
set_target_properties(nova_ios_shell PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES
    OBJCXX_EXTENSIONS NO XCODE_ATTRIBUTE_SKIP_INSTALL YES
    XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "${CMAKE_OSX_DEPLOYMENT_TARGET}")
target_link_libraries(nova_ios_shell PUBLIC nova_platform_core PRIVATE nova_runtime_2d nova_rhi_metal nova_ui
    "-framework UIKit" "-framework Foundation" "-framework CoreGraphics" "-framework CoreText"
    "-framework QuartzCore" "-framework Metal" "-framework CoreHaptics" "-framework GameController"
    "-framework AVFoundation")
if(NOVA_IOS_BURST_DIR)
    if(NOT EXISTS "${NOVA_IOS_BURST_DIR}/ios_burst.inc"
       OR NOT "${NOVA_IOS_BURST_REQUIRED}" MATCHES "^[01]$"
       OR NOT "${NOVA_IOS_BURST_INDIRECT}" MATCHES "^[01]$")
        message(FATAL_ERROR "Missing baked iPhoneOS compute bundle or profile flags")
    endif()
    target_include_directories(nova_ios_shell PRIVATE "${NOVA_IOS_BURST_DIR}")
    target_compile_definitions(nova_ios_shell PRIVATE NOVA_IOS_BURST=1
        NOVA_IOS_BURST_REQUIRED=${NOVA_IOS_BURST_REQUIRED}
        NOVA_IOS_BURST_INDIRECT=${NOVA_IOS_BURST_INDIRECT})
    target_link_libraries(nova_ios_shell PRIVATE nova_shader_runtime)
    if(NOVA_IOS_DEVICE_ARENA AND NOT NOVA_NATIVE_PACKAGE_DIR)
        target_compile_definitions(nova_ios_shell PRIVATE NOVA_IOS_BURST_QA=1)
    endif()
endif()
if(NOT TARGET nova_native_package)
    return()
endif()
target_link_libraries(nova_ios_shell PRIVATE nova_native_package)
target_compile_definitions(nova_ios_shell PRIVATE NOVA_NATIVE_PACKAGE=1)
if(NOVA_IOS_DEVICE_ARENA AND NOT NOVA_NATIVE_PACKAGE_DIR)
    target_compile_definitions(nova_ios_shell PRIVATE NOVA_IOS_ARENA_TICK=1)
endif()
if(NOT NOVA_IOS_TEMPLATE_DIR)
    return()
endif()
set(signing_fields BUNDLE_ID TEAM_ID VERSION BUILD_NUMBER)
if(NOT NOVA_IOS_DEVICE_ARENA OR NOVA_NATIVE_PACKAGE_DIR)
    list(APPEND signing_fields PROFILE_UUID CERTIFICATE_SHA1)
endif()
foreach(key IN LISTS signing_fields)
    if(NOT DEFINED NOVA_IOS_${key} OR "${NOVA_IOS_${key}}" STREQUAL "")
        message(FATAL_ERROR "Missing NOVA_IOS_${key} for iPhoneOS archive")
    endif()
endforeach()
set(privacy "${NOVA_IOS_TEMPLATE_DIR}/PrivacyInfo.xcprivacy")
set_source_files_properties("${privacy}" PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
add_executable(NovaGame MACOSX_BUNDLE "${NOVA_IOS_TEMPLATE_DIR}/host_ios.mm" "${privacy}")
target_link_libraries(NovaGame PRIVATE nova_ios_shell)
target_compile_options(NovaGame PRIVATE -fobjc-arc -fno-exceptions -fno-rtti)
set_target_properties(NovaGame PROPERTIES
    OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES OBJCXX_EXTENSIONS NO
    MACOSX_BUNDLE_INFO_PLIST "${NOVA_IOS_TEMPLATE_DIR}/Info.plist"
    XCODE_GENERATE_SCHEME YES
    XCODE_ATTRIBUTE_CLANG_CXX_LANGUAGE_STANDARD "c++20"
    XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS iphoneos
    XCODE_ATTRIBUTE_IPHONEOS_DEPLOYMENT_TARGET "${CMAKE_OSX_DEPLOYMENT_TARGET}"
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${NOVA_IOS_BUNDLE_ID}"
    XCODE_ATTRIBUTE_MARKETING_VERSION "${NOVA_IOS_VERSION}"
    XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "${NOVA_IOS_BUILD_NUMBER}"
    XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${NOVA_IOS_TEAM_ID}"
    XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS "${NOVA_IOS_TEMPLATE_DIR}/entitlements.plist"
    XCODE_ATTRIBUTE_GCC_GENERATE_DEBUGGING_SYMBOLS YES
    XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT "dwarf-with-dsym"
    # Xcode archives collect symbols under BUILD_DIR, not CMake's per-target output directory.
    XCODE_ATTRIBUTE_DWARF_DSYM_FOLDER_PATH "$(BUILD_DIR)/$(CONFIGURATION)$(EFFECTIVE_PLATFORM_NAME)"
    XCODE_ATTRIBUTE_STRIP_INSTALLED_PRODUCT YES
    XCODE_ATTRIBUTE_INSTALL_PATH "/Applications"
    XCODE_ATTRIBUTE_SKIP_INSTALL NO)

# Only the dedicated test caller can opt into development signing.
if(NOVA_IOS_DEVICE_ARENA AND NOT NOVA_NATIVE_PACKAGE_DIR)
    set_target_properties(NovaGame PROPERTIES XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
        XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "Apple Development")
else()
    set_target_properties(NovaGame PROPERTIES XCODE_ATTRIBUTE_CODE_SIGN_STYLE Manual
        XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "${NOVA_IOS_CERTIFICATE_SHA1}"
        XCODE_ATTRIBUTE_PROVISIONING_PROFILE "${NOVA_IOS_PROFILE_UUID}")
endif()
