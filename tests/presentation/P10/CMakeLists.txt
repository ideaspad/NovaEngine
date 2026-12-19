cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP10Tests LANGUAGES C CXX)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

option(NOVA_STRICT_WARNINGS "Use -Werror on Nova own targets" ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)

include(${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake)
add_subdirectory(${NOVA_REPO_ROOT}/engine/presentation/tween ${CMAKE_CURRENT_BINARY_DIR}/tween)

add_executable(nova_p10_tween_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_tween_v03.cpp
)
target_link_libraries(nova_p10_tween_tests PRIVATE nova_presentation_tween nova_foundation)
nova_apply_own_target_options(nova_p10_tween_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p10_tween_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p10_tween_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(nova_p10_header_purity_probe
    ${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp
)
target_link_libraries(nova_p10_header_purity_probe PRIVATE nova_presentation_tween nova_foundation)
nova_apply_own_target_options(nova_p10_header_purity_probe)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p10_header_purity_probe PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p10_header_purity_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(EMSCRIPTEN)
    foreach(t nova_p10_tween_tests nova_p10_header_purity_probe)
        target_link_options(${t} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sALLOW_MEMORY_GROWTH=1
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -Wl,-Map=${CMAKE_BINARY_DIR}/${t}.map
        )
        set_target_properties(${t} PROPERTIES SUFFIX ".js")
    endforeach()
endif()
