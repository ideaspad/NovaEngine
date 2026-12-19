cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP07Tests LANGUAGES CXX)

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
set(NOVA_BUILD_ASSET_TESTS OFF)
set(NOVA_STRICT_WARNINGS ON)

set(_saved_source_dir "${CMAKE_SOURCE_DIR}")
set(CMAKE_SOURCE_DIR "${NOVA_ROOT}")
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${_saved_source_dir}")

add_subdirectory("${NOVA_ROOT}/engine/asset" "${CMAKE_CURRENT_BINARY_DIR}/nova_asset")

add_executable(nova_p07_asset_read_tests test_p07_asset_read.cpp)
target_link_libraries(nova_p07_asset_read_tests PRIVATE nova_asset)
nova_apply_own_target_options(nova_p07_asset_read_tests)

add_executable(nova_p07_p01_alignment test_p07_p01_alignment.cpp)
target_include_directories(nova_p07_p01_alignment PRIVATE "${NOVA_ROOT}/engine/runtime_2d/presentation/contract")
target_link_libraries(nova_p07_p01_alignment PRIVATE nova_asset)
nova_apply_own_target_options(nova_p07_p01_alignment)

if(EMSCRIPTEN)
    foreach(t nova_p07_asset_read_tests nova_p07_p01_alignment)
        target_link_options(${t} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
            "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${t}.map")
        set_target_properties(${t} PROPERTIES SUFFIX ".js")
    endforeach()
elseif(MSVC)
    target_link_options(nova_p07_asset_read_tests PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/nova_p07_asset_read_tests.map")
else()
    target_link_options(nova_p07_asset_read_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_p07_asset_read_tests.map")
endif()
