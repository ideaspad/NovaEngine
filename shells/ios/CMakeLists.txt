if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT NOVA_BACKEND STREQUAL "Metal"
   OR NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64" OR CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    message(FATAL_ERROR "nova_ios_shell requires arm64 iPhoneOS and Metal")
endif()
foreach(component nova_runtime_2d nova_ui nova_rhi_metal)
    if(NOT TARGET ${component})
        message(FATAL_ERROR "nova_ios_shell requires ${component}")
    endif()
endforeach()

add_library(nova_ios_shell STATIC ios_host.mm core_text.mm)
target_include_directories(nova_ios_shell PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_compile_options(nova_ios_shell PRIVATE -fobjc-arc -fno-exceptions -fno-rtti)
set_target_properties(nova_ios_shell PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES
    OBJCXX_EXTENSIONS NO XCODE_ATTRIBUTE_SKIP_INSTALL YES)
target_link_libraries(nova_ios_shell PRIVATE nova_runtime_2d nova_rhi_metal nova_ui
    "-framework UIKit" "-framework Foundation" "-framework CoreGraphics" "-framework CoreText"
    "-framework QuartzCore" "-framework Metal")
if(NOT TARGET nova_native_package)
    return()
endif()
target_link_libraries(nova_ios_shell PRIVATE nova_native_package)
target_compile_definitions(nova_ios_shell PRIVATE NOVA_NATIVE_PACKAGE=1)
if(NOT NOVA_IOS_TEMPLATE_DIR)
    return()
endif()
foreach(key BUNDLE_ID TEAM_ID PROFILE_UUID CERTIFICATE_SHA1 VERSION BUILD_NUMBER)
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
    XCODE_ATTRIBUTE_SUPPORTED_PLATFORMS iphoneos
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2"
    XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER "${NOVA_IOS_BUNDLE_ID}"
    XCODE_ATTRIBUTE_MARKETING_VERSION "${NOVA_IOS_VERSION}"
    XCODE_ATTRIBUTE_CURRENT_PROJECT_VERSION "${NOVA_IOS_BUILD_NUMBER}"
    XCODE_ATTRIBUTE_CODE_SIGN_STYLE Manual
    XCODE_ATTRIBUTE_DEVELOPMENT_TEAM "${NOVA_IOS_TEAM_ID}"
    XCODE_ATTRIBUTE_CODE_SIGN_IDENTITY "${NOVA_IOS_CERTIFICATE_SHA1}"
    XCODE_ATTRIBUTE_PROVISIONING_PROFILE "${NOVA_IOS_PROFILE_UUID}"
    XCODE_ATTRIBUTE_CODE_SIGN_ENTITLEMENTS "${NOVA_IOS_TEMPLATE_DIR}/entitlements.plist"
    XCODE_ATTRIBUTE_DEBUG_INFORMATION_FORMAT "dwarf-with-dsym"
    XCODE_ATTRIBUTE_SKIP_INSTALL NO)
