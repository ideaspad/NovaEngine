# Standalone CMake fragment for P19 Stateful GPU Compute Particles (engine/vfx/compute).
# Can be included via add_subdirectory() by engine/vfx/CMakeLists.txt or built standalone.

if(NOT TARGET nova_vfx_compute)
    add_library(nova_vfx_compute STATIC
        "${CMAKE_CURRENT_LIST_DIR}/compute_state_layout.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_plan.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_drain.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_trail.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_kernels.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/compute_runtime.cpp"
    )
    target_include_directories(nova_vfx_compute PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/.."
    )
    target_link_libraries(nova_vfx_compute PUBLIC nova_foundation nova_rhi)
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_vfx_compute)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_compute PRIVATE -ffp-contract=off)
    endif()
endif()
