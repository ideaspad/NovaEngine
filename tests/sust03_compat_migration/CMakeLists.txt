cmake_minimum_required(VERSION 3.22)
project(NovaSust03CompatMigrationTests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(NOVA_SANITIZER "" CACHE STRING "Optional sanitizer mode: address or undefined")

set(NOVA_SAN_COMPILE_FLAGS)
set(NOVA_SAN_LINK_FLAGS)
if(NOVA_SANITIZER STREQUAL "address")
    list(APPEND NOVA_SAN_COMPILE_FLAGS -O1 -g -fsanitize=address -fno-sanitize-recover=all -Wno-limited-postlink-optimizations)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=address -fno-sanitize-recover=all -Wno-limited-postlink-optimizations)
    add_compile_options(${NOVA_SAN_COMPILE_FLAGS})
    add_link_options(${NOVA_SAN_LINK_FLAGS})
elseif(NOVA_SANITIZER STREQUAL "undefined")
    list(APPEND NOVA_SAN_COMPILE_FLAGS -O1 -g -fsanitize=undefined -fno-sanitize-recover=all -Wno-limited-postlink-optimizations)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=undefined -fno-sanitize-recover=all -Wno-limited-postlink-optimizations)
    add_compile_options(${NOVA_SAN_COMPILE_FLAGS})
    add_link_options(${NOVA_SAN_LINK_FLAGS})
endif()

set(NOVA_STRICT_WARNINGS ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_REFLECTION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_EXTENSION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_COOK_READER_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_PACKAGING_TESTS OFF CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_LIST_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection" "${CMAKE_BINARY_DIR}/reflection" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scripting/reload" "${CMAKE_BINARY_DIR}/reload" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/extension" "${CMAKE_BINARY_DIR}/extension" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/packaging" "${CMAKE_BINARY_DIR}/packaging" EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/asset/cook" "${CMAKE_BINARY_DIR}/cook_reader" EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0024 (WASM leg): Use emcmake with Emscripten wasm32")
endif()

function(nova_sust03_configure_c99 target_name)
    set_target_properties(${target_name} PROPERTIES
        C_STANDARD 99
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )
    if(NOVA_SANITIZER STREQUAL "")
        target_compile_options(${target_name} PRIVATE -O2 -Wall -Wextra -Werror -pedantic)
    else()
        target_compile_options(${target_name} PRIVATE -O1 -g -Wall -Wextra -Werror -pedantic ${NOVA_SAN_COMPILE_FLAGS})
    endif()
endfunction()

# Generate the C19 identity from the binding suite's schema, outside the
# source tree. Both C99 plugins and the C++ consumer compile it separately.
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(binding_dir "${NOVA_REPO_ROOT}/tools/binding_generator")
set(schema "${binding_dir}/tests/fixtures/sample_api_schema.json")
set(generated_dir "${CMAKE_CURRENT_BINARY_DIR}/generated")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${binding_dir}/generate.py" "${binding_dir}/export_schema.py" "${schema}")
execute_process(
    COMMAND "${Python3_EXECUTABLE}" -B "${binding_dir}/generate.py"
        --schema "${schema}" --out-dir "${generated_dir}"
    COMMAND_ERROR_IS_FATAL ANY
)

# Static C99 plugin archive for Emscripten WASM (strict C99 ABI, Release + ASan/UBSan testable).
add_library(nova_sust03_plugins_static STATIC
    "${CMAKE_CURRENT_LIST_DIR}/plugin_v1_c99.c"
    "${CMAKE_CURRENT_LIST_DIR}/plugin_v2_c99.c"
    "${CMAKE_CURRENT_LIST_DIR}/plugin_bad_major_c99.c"
    "${CMAKE_CURRENT_LIST_DIR}/plugin_short_struct_c99.c"
    "${CMAKE_CURRENT_LIST_DIR}/plugin_partial_fail_c99.c"
    "${CMAKE_CURRENT_LIST_DIR}/plugin_rec06_ok_c99.c"
)
target_include_directories(nova_sust03_plugins_static PUBLIC
    "${generated_dir}"
    "${CMAKE_CURRENT_LIST_DIR}"
    "${NOVA_REPO_ROOT}/engine/extension"
)
nova_sust03_configure_c99(nova_sust03_plugins_static)

add_executable(nova_sust03_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_sust03_main.cpp"
)
target_include_directories(nova_sust03_tests PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}"
    "${NOVA_REPO_ROOT}/engine/extension"
)
target_link_libraries(nova_sust03_tests PRIVATE
    nova_extension
    nova_script_reload
    nova_reflection
    nova_packaging
    nova_cook_reader
    nova_foundation
    nova_sust03_plugins_static
)

nova_apply_own_target_options(nova_sust03_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_sust03_tests PRIVATE -ffp-contract=off)
endif()
if(NOT NOVA_SANITIZER STREQUAL "")
    target_compile_options(nova_sust03_tests PRIVATE ${NOVA_SAN_COMPILE_FLAGS})
endif()

set_target_properties(nova_sust03_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    SUFFIX ".js"
)

target_link_options(nova_sust03_tests PRIVATE
    ${NOVA_SAN_LINK_FLAGS}
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_OVERFLOW_CHECK=2
    -Wl,-Map=${CMAKE_BINARY_DIR}/nova_sust03_tests.map
)
