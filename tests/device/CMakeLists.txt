cmake_minimum_required(VERSION 3.22)
project(NovaDeviceBench LANGUAGES C CXX)

get_filename_component(nova_root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "The device probe requires emcmake cmake (WebGL2 + Node/WASM)")
endif()

set(CMAKE_SOURCE_DIR "${nova_root}")
include("${nova_root}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

foreach(host web headless)
    set(target nova_device_bench_${host})
    add_executable(${target} device_bench.cpp)
    target_link_libraries(${target} PRIVATE nova_foundation)
    nova_apply_own_target_options(${target})
    target_compile_options(${target} PRIVATE -ffp-contract=off)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" SUFFIX ".js")
endforeach()
target_compile_definitions(nova_device_bench_headless PRIVATE NOVA_DEVICE_HEADLESS=1)
target_link_options(nova_device_bench_headless PRIVATE -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1)
target_link_options(nova_device_bench_web PRIVATE
    -O2
    -sUSE_WEBGL2=1
    -sMODULARIZE=1
    -sEXPORT_NAME=createNovaDeviceBench
    -sENVIRONMENT=web
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=33554432
    "-sEXPORTED_FUNCTIONS=['_nova_device_init','_nova_device_replay','_nova_device_trace_word','_nova_device_run_tier','_nova_device_soak_round','_nova_device_teardown','_nova_device_last_fingerprint_lo','_nova_device_last_fingerprint_hi','_nova_device_peak_bytes','_nova_device_live_blocks','_nova_device_gl_errors','_nova_device_last_pixel','_nova_device_uploaded_bytes']"
)
