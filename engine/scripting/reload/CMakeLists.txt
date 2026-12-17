cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaScriptReload LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_BUILD_REFLECTION_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    add_subdirectory("${root}/engine/reflection" "${CMAKE_BINARY_DIR}/reflection")
    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
endif()

add_library(nova_script_reload STATIC
    ${CMAKE_CURRENT_LIST_DIR}/reload_types.cpp
    ${CMAKE_CURRENT_LIST_DIR}/state_schema.cpp
    ${CMAKE_CURRENT_LIST_DIR}/dependency_graph.cpp
    ${CMAKE_CURRENT_LIST_DIR}/reload_session.cpp
)
target_include_directories(nova_script_reload PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_script_reload PUBLIC
    nova_foundation
    nova_reflection
)
nova_apply_own_target_options(nova_script_reload)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_script_reload PRIVATE -ffp-contract=off)
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/reload_links.txt"
    CONTENT "$<TARGET_PROPERTY:nova_script_reload,LINK_LIBRARIES>")
