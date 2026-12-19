cmake_minimum_required(VERSION 3.22)

# Standalone CMake fragment for P05 (Presentation 4-domain time & event confirmation queue).
# May be included from a parent CMakeLists.txt (P23) or configured directly by out-of-tree tests.

if(NOT TARGET nova_foundation)
    get_filename_component(_nova_p05_repo_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
    set(_nova_p05_saved_src "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${_nova_p05_repo_root}")
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    include("${_nova_p05_repo_root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_nova_p05_saved_src}")
endif()

if(NOT TARGET nova_presentation_time)
    get_filename_component(_nova_p05_pres_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
    if(NOT TARGET nova_presentation_contract AND EXISTS "${_nova_p05_pres_root}/contract/CMakeLists.txt")
        add_subdirectory(
            "${_nova_p05_pres_root}/contract"
            "${CMAKE_CURRENT_BINARY_DIR}/presentation_contract"
        )
    endif()

    add_library(nova_presentation_time STATIC
        "${CMAKE_CURRENT_LIST_DIR}/clock_domains.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/marker_crossing.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/confirmation_queue.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/presentation_scheduler.cpp"
    )
    target_include_directories(nova_presentation_time
        PUBLIC
            "${CMAKE_CURRENT_LIST_DIR}"
            "${_nova_p05_pres_root}"
    )
    target_link_libraries(nova_presentation_time
        PUBLIC
            nova_foundation
    )
    if(TARGET nova_presentation_contract)
        target_link_libraries(nova_presentation_time PUBLIC nova_presentation_contract)
    endif()
    nova_apply_own_target_options(nova_presentation_time)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_presentation_time PRIVATE -ffp-contract=off)
    endif()
endif()
