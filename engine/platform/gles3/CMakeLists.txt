cmake_minimum_required(VERSION 3.22)

add_library(nova_rhi_gles3 STATIC
    ${CMAKE_CURRENT_LIST_DIR}/gles3_device.cpp
)
target_include_directories(nova_rhi_gles3 PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_rhi_gles3 PUBLIC nova_rhi nova_foundation)
if(ANDROID)
    target_link_libraries(nova_rhi_gles3 PUBLIC EGL GLESv3 android log)
endif()
nova_apply_own_target_options(nova_rhi_gles3)
target_compile_options(nova_rhi_gles3 PRIVATE -ffp-contract=off)
