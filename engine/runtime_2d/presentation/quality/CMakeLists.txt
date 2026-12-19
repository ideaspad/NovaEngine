cmake_minimum_required(VERSION 3.22)

# Standalone CMake fragment for P22 (Presentation quality tiers, hysteresis & diagnostic counters).
# Root registration belongs exclusively to P23; consumers/tests include this fragment directly.

get_filename_component(_nova_p22_repo_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)

if(NOT TARGET nova_foundation)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    include("${_nova_p22_repo_root}/cmake/NovaFoundation.cmake")
endif()

if(NOT TARGET nova_diagnostics)
    set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${_nova_p22_repo_root}/engine/diagnostics" "${CMAKE_BINARY_DIR}/nova_diagnostics_build")
endif()

if(NOT TARGET nova_presentation_quality)
    add_library(nova_presentation_quality STATIC
        "${_nova_p22_repo_root}/engine/diagnostics/presentation_telemetry.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/quality_quota.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/quality_controller.cpp"
    )
    target_include_directories(nova_presentation_quality PUBLIC
        "${_nova_p22_repo_root}/engine/diagnostics"
        "${CMAKE_CURRENT_LIST_DIR}"
    )
    target_link_libraries(nova_presentation_quality PUBLIC nova_diagnostics nova_foundation)
    nova_apply_own_target_options(nova_presentation_quality)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_presentation_quality PRIVATE -ffp-contract=off)
    endif()
endif()
