if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOT NOVA_BACKEND STREQUAL "Metal"
   OR NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64" OR CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
    message(FATAL_ERROR "nova_rhi_metal requires an arm64 iPhoneOS toolchain and Metal")
endif()

add_library(nova_rhi_metal STATIC metal_device.mm)
set_target_properties(nova_rhi_metal PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES
                      OBJCXX_EXTENSIONS NO)
# MetalDevice derives from DeviceBase. Both targets must use the same RTTI policy.
nova_apply_own_target_options(nova_rhi_metal)
target_compile_options(nova_rhi_metal PRIVATE -fobjc-arc -fblocks)
target_include_directories(nova_rhi_metal PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(nova_rhi_metal PUBLIC nova_rhi PRIVATE
                      "-framework Metal" "-framework QuartzCore" "-framework Foundation")
