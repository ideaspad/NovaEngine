cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaDiagnostics LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
    set(NOVA_BUILD_DIAGNOSTICS_TESTS ON CACHE BOOL "Build diagnostics test and benchmark targets" FORCE)
endif()

set(NOVA_DIAG_PROFILE_MODE "DEVELOPMENT" CACHE STRING "Diagnostics build profile: DEBUG, DEVELOPMENT, or SHIPPING")
set_property(CACHE NOVA_DIAG_PROFILE_MODE PROPERTY STRINGS DEBUG DEVELOPMENT SHIPPING)

# Diagnostics core static library: links ONLY nova_foundation (zero Renderer/UI/Scene/OS/PAL dependency).
add_library(nova_diagnostics STATIC
    ${CMAKE_CURRENT_LIST_DIR}/diag_profile.cpp
    ${CMAKE_CURRENT_LIST_DIR}/debug_draw.cpp
    ${CMAKE_CURRENT_LIST_DIR}/telemetry.cpp
    ${CMAKE_CURRENT_LIST_DIR}/memory_pressure.cpp
    ${CMAKE_CURRENT_LIST_DIR}/log_crash.cpp
)
target_include_directories(nova_diagnostics PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_diagnostics PUBLIC nova_foundation)
nova_apply_own_target_options(nova_diagnostics)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_diagnostics PRIVATE -ffp-contract=off)
endif()

if(NOVA_DIAG_PROFILE_MODE STREQUAL "SHIPPING" OR NOVA_SHIPPING)
    target_compile_definitions(nova_diagnostics PUBLIC NOVA_DIAG_SHIPPING=1)
elseif(NOVA_DIAG_PROFILE_MODE STREQUAL "DEBUG")
    target_compile_definitions(nova_diagnostics PUBLIC NOVA_DIAG_DEBUG=1)
elseif(NOVA_DIAG_PROFILE_MODE STREQUAL "DEVELOPMENT")
    target_compile_definitions(nova_diagnostics PUBLIC NOVA_DIAG_PROFILE=1)
else()
    message(FATAL_ERROR "Unsupported NOVA_DIAG_PROFILE_MODE: ${NOVA_DIAG_PROFILE_MODE}")
endif()

option(NOVA_BUILD_DIAGNOSTICS_TESTS "Build standalone diagnostics tests, purity probe, and overhead benchmark" OFF)
if(NOVA_BUILD_DIAGNOSTICS_TESTS)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
         CONTENT "$<TARGET_PROPERTY:nova_diagnostics,LINK_LIBRARIES>")
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../tests/diagnostics" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
