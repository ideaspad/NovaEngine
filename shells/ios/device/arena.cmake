# Development-only content provider, selected explicitly via CMAKE_PROJECT_NovaEngine_INCLUDE.
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS" OR NOVA_NATIVE_PACKAGE_DIR OR NOT NOVA_IOS_TEMPLATE_DIR)
    message(FATAL_ERROR "Arena requires a separate iOS test build without a shipping package")
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../ios_baseline.cmake")
nova_validate_ios_baseline()
add_library(nova_native_package STATIC "${CMAKE_CURRENT_LIST_DIR}/arena.mm")
target_include_directories(nova_native_package PUBLIC "${CMAKE_SOURCE_DIR}/templates/native"
    PRIVATE "${NOVA_IOS_TEMPLATE_DIR}")
set_target_properties(nova_native_package PROPERTIES OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES)
target_compile_definitions(nova_native_package PRIVATE NOVA_RUNTIME2D_HAS_UI=1)
target_compile_options(nova_native_package PRIVATE -fobjc-arc -fno-exceptions -fno-rtti)
target_link_libraries(nova_native_package PRIVATE nova_runtime_2d nova_ui nova_localization)
set(NOVA_IOS_DEVICE_ARENA ON)
