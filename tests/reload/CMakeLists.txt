cmake_minimum_required(VERSION 3.22)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaReloadTests LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF)
    set(NOVA_BUILD_REFLECTION_TESTS OFF)
    set(NOVA_STRICT_WARNINGS ON)
    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
    add_subdirectory("${root}/engine/reflection" "${CMAKE_BINARY_DIR}/reflection" EXCLUDE_FROM_ALL)
    add_subdirectory("${root}/engine/scripting/reload" "${CMAKE_BINARY_DIR}/reload" EXCLUDE_FROM_ALL)
endif()

set(NOVA_RELOAD_TEST_TARGETS nova_reload_tests nova_reload_purity_probe)
add_executable(nova_reload_tests ${CMAKE_CURRENT_LIST_DIR}/test_reload.cpp)
add_executable(nova_reload_purity_probe ${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp)
foreach(target ${NOVA_RELOAD_TEST_TARGETS})
    target_include_directories(${target} PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}"
    )
    target_link_libraries(${target} PRIVATE
        nova_script_reload
        nova_reflection
        nova_foundation
    )
    nova_apply_own_target_options(${target})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    target_link_options(${target} PRIVATE
        -O2
        "-Wl,-Map=${CMAKE_BINARY_DIR}/${target}.map"
    )
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    endif()
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endforeach()
