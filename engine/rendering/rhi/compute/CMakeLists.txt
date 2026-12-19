# P18 GPU Compute RHI infrastructure (storage access, reflection, out-of-pass dispatch protocol).
add_library(nova_rhi_compute STATIC
    ${CMAKE_CURRENT_LIST_DIR}/compute_reflection.cpp
    ${CMAKE_CURRENT_LIST_DIR}/compute_protocol.cpp
)
target_include_directories(nova_rhi_compute PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
)
target_link_libraries(nova_rhi_compute PUBLIC nova_rhi nova_foundation)
nova_apply_own_target_options(nova_rhi_compute)
if(NOVA_SHIPPING)
    target_compile_definitions(nova_rhi_compute PUBLIC NOVA_SHIPPING=1)
endif()
