cmake_minimum_required(VERSION 3.22)
project(NovaHardenInput LANGUAGES CXX)

get_filename_component(root "../.." ABSOLUTE)

set(NOVA_SANITIZER "" CACHE STRING "undefined, address, or empty")
if(NOVA_SANITIZER)
    if(NOT NOVA_SANITIZER MATCHES "^(undefined|address)$")
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
    add_compile_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    add_link_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    if(EMSCRIPTEN)
        add_compile_options(-Wno-limited-postlink-optimizations)
        add_link_options(-Wno-limited-postlink-optimizations)
    endif()
endif()

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_INPUT_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(NOVA_SANITIZER)
        target_compile_options(${target} PRIVATE -O1 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off)
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-rtti -fno-exceptions -ffp-contract=off)
    endif()
endfunction()

add_library(nova_foundation STATIC "${root}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${root}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${root}/engine/camera/2d" camera2d EXCLUDE_FROM_ALL)
add_subdirectory("${root}/engine/input" input EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: NovaHardenInput requires Emscripten wasm32")
endif()
add_link_options(-sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sALLOW_MEMORY_GROWTH=1)
if(NOT NOVA_SANITIZER)
    add_link_options(-sSTACK_OVERFLOW_CHECK=2)
endif()

add_executable(harden_input_tests test_harden_input.cpp)
target_link_libraries(harden_input_tests PRIVATE nova_input)
nova_apply_own_target_options(harden_input_tests)
if(NOVA_SANITIZER)
    target_link_options(harden_input_tests PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/harden_input_tests.map")
else()
    target_link_options(harden_input_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/harden_input_tests.map")
endif()
set_target_properties(harden_input_tests PROPERTIES SUFFIX ".js")

add_executable(harden_input_adapter_tests
    test_harden_input_adapter.cpp
    "${root}/engine/runtime_2d/input_system_2d.cpp"
)
target_include_directories(harden_input_adapter_tests PRIVATE
    "${root}/engine/runtime_2d"
    "${root}/engine/rendering/rhi"
)
target_link_libraries(harden_input_adapter_tests PRIVATE nova_input)
nova_apply_own_target_options(harden_input_adapter_tests)
if(NOVA_SANITIZER)
    target_link_options(harden_input_adapter_tests PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/harden_input_adapter_tests.map")
else()
    target_link_options(harden_input_adapter_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/harden_input_adapter_tests.map")
endif()
set_target_properties(harden_input_adapter_tests PROPERTIES SUFFIX ".js")
