cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP15 LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(NOVA_OWN_COMPILE_OPTIONS /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus)
else()
    set(NOVA_OWN_COMPILE_OPTIONS -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
endif()

function(nova_apply_own_target_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target_name} PRIVATE ${NOVA_OWN_COMPILE_OPTIONS})
endfunction()

if(NOT TARGET nova_foundation)
    add_library(nova_foundation STATIC
        ${NOVA_REPO_ROOT}/engine/foundation/nova_foundation.cpp
    )
    target_include_directories(nova_foundation PUBLIC
        ${NOVA_REPO_ROOT}/engine/foundation
    )
    nova_apply_own_target_options(nova_foundation)
endif()

if(NOT TARGET nova_rhi)
    # Header-only interface sufficient for P15 geometry (handles/types/IndexFormat).
    add_library(nova_rhi INTERFACE)
    target_include_directories(nova_rhi INTERFACE
        ${NOVA_REPO_ROOT}/engine/rendering/rhi
    )
endif()

if(NOT TARGET nova_renderer_2d_geometry)
    add_subdirectory(
        ${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry
        ${CMAKE_CURRENT_BINARY_DIR}/geometry_build
    )
endif()

add_executable(nova_p15_geometry_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_p15_geometry.cpp
)
target_link_libraries(nova_p15_geometry_tests PRIVATE
    nova_renderer_2d_geometry
    nova_foundation
)
nova_apply_own_target_options(nova_p15_geometry_tests)
set_target_properties(nova_p15_geometry_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(nova_p15_purity_probe
    ${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp
)
target_link_libraries(nova_p15_purity_probe PRIVATE
    nova_renderer_2d_geometry
    nova_foundation
)
nova_apply_own_target_options(nova_p15_purity_probe)
set_target_properties(nova_p15_purity_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(EMSCRIPTEN)
    foreach(t nova_p15_geometry_tests nova_p15_purity_probe)
        target_link_options(${t} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
        )
        set_target_properties(${t} PROPERTIES SUFFIX ".js")
    endforeach()
endif()
