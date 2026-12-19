cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP13Tests LANGUAGES CXX)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS ON CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

set(_saved_source_dir "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_source_dir}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/camera2d_build")
add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/targets" "${CMAKE_BINARY_DIR}/targets_build")

add_executable(nova_p13_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_p13_camera_rt.cpp
)
target_link_libraries(nova_p13_tests PRIVATE
    nova_presentation_targets
    nova_camera_2d
    nova_foundation
)
nova_apply_own_target_options(nova_p13_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p13_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p13_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
if(EMSCRIPTEN)
    target_link_options(nova_p13_tests PRIVATE
        -O2
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sSTACK_OVERFLOW_CHECK=2
    )
    set_target_properties(nova_p13_tests PROPERTIES SUFFIX ".js")
endif()
