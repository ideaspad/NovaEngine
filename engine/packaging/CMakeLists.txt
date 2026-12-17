cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaPackaging LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
    set(NOVA_BUILD_PACKAGING_TESTS ON CACHE BOOL "Build packaging runtime tests and purity probe" FORCE)
endif()

# Runtime packaging, update compliance, paired commit & extension isolation library.
# Links ONLY nova_foundation (zero Renderer/UI/Scene/OS/PAL dependency, zero STL).
add_library(nova_packaging STATIC
    ${CMAKE_CURRENT_LIST_DIR}/crypto_verify.cpp
    ${CMAKE_CURRENT_LIST_DIR}/update_policy.cpp
    ${CMAKE_CURRENT_LIST_DIR}/paired_commit.cpp
    ${CMAKE_CURRENT_LIST_DIR}/platform_extension.cpp
    ${CMAKE_CURRENT_LIST_DIR}/release_checklist.cpp
)
target_include_directories(nova_packaging PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_packaging PUBLIC nova_foundation)
nova_apply_own_target_options(nova_packaging)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_packaging PRIVATE -ffp-contract=off)
endif()

option(NOVA_BUILD_PACKAGING_TESTS "Build standalone packaging tests and purity probe" OFF)
if(NOVA_BUILD_PACKAGING_TESTS)
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
         CONTENT "$<TARGET_PROPERTY:nova_packaging,LINK_LIBRARIES>")
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../../tests/export" "${CMAKE_CURRENT_BINARY_DIR}/tests")
endif()
