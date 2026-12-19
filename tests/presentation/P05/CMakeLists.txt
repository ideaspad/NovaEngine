cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP05Tests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)

set(_nova_p05_test_saved_src "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_nova_p05_test_saved_src}")

add_subdirectory(
    "${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/time"
    "${CMAKE_CURRENT_BINARY_DIR}/presentation_time"
)

add_executable(nova_p05_header_purity
    "${CMAKE_CURRENT_LIST_DIR}/test_header_purity.cpp"
)
target_link_libraries(nova_p05_header_purity PRIVATE nova_presentation_time)
nova_apply_own_target_options(nova_p05_header_purity)

add_executable(nova_p05_time_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p05_time.cpp"
)
target_link_libraries(nova_p05_time_tests PRIVATE nova_presentation_time)
nova_apply_own_target_options(nova_p05_time_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p05_time_tests PRIVATE -ffp-contract=off)
endif()
if(EMSCRIPTEN)
    foreach(_tgt nova_p05_header_purity nova_p05_time_tests)
        set_target_properties(${_tgt} PROPERTIES SUFFIX ".js")
        target_link_options(${_tgt} PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=2097152
        )
    endforeach()
endif()
