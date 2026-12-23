cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaLocalization LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR "Standalone localization acceptance requires Emscripten wasm32")
    endif()
    set(NOVA_BUILD_LOCALIZATION_TESTS ON)
endif()

add_library(nova_localization STATIC
    ${CMAKE_CURRENT_LIST_DIR}/complex_text.cpp
    ${CMAKE_CURRENT_LIST_DIR}/locale_id.cpp
    ${CMAKE_CURRENT_LIST_DIR}/message_format.cpp
    ${CMAKE_CURRENT_LIST_DIR}/string_table.cpp
    ${CMAKE_CURRENT_LIST_DIR}/localization_server.cpp
)
target_include_directories(nova_localization PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_localization PUBLIC nova_foundation)
nova_apply_own_target_options(nova_localization)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_localization PRIVATE -ffp-contract=off)
elseif(MSVC)
    target_compile_options(nova_localization PRIVATE /fp:precise)
endif()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/localization_links.txt"
    CONTENT "$<TARGET_PROPERTY:nova_localization,LINK_LIBRARIES>")

option(NOVA_BUILD_LOCALIZATION_TESTS "Build standalone nova_localization_tests" ON)
if(NOVA_BUILD_LOCALIZATION_TESTS)
    add_executable(nova_localization_tests ${CMAKE_CURRENT_LIST_DIR}/tests/test_localization.cpp)
    add_executable(nova_localization_purity_probe ${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp)
    foreach(target nova_localization_tests nova_localization_purity_probe)
        target_include_directories(${target} PRIVATE ${CMAKE_CURRENT_LIST_DIR})
        target_link_libraries(${target} PRIVATE nova_localization nova_foundation)
        nova_apply_own_target_options(${target})
        if(MSVC)
            target_link_options(${target} PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
        else()
            target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
        endif()
        if(EMSCRIPTEN)
            target_link_options(${target} PRIVATE
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -sSTACK_OVERFLOW_CHECK=2
            )
            set_target_properties(${target} PROPERTIES SUFFIX ".js")
        endif()
    endforeach()
endif()
