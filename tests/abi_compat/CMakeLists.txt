cmake_minimum_required(VERSION 3.22)
project(NovaEngineAbiCompatTests LANGUAGES C CXX)

set(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../..")
set(NOVA_EXT_DIR "${NOVA_REPO_ROOT}/engine/extension")

set(NOVA_SANITIZER "" CACHE STRING "Optional sanitizer mode: address or undefined")

set(NOVA_C99_FLAGS -O2 -Wall -Wextra -Werror -pedantic)
set(NOVA_CXX20_FLAGS -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
set(NOVA_SAN_FLAGS)
set(NOVA_SAN_LINK_FLAGS)

if(NOVA_SANITIZER STREQUAL "address")
    set(NOVA_C99_FLAGS -O1 -g -Wall -Wextra -Werror -pedantic)
    set(NOVA_CXX20_FLAGS -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    list(APPEND NOVA_SAN_FLAGS -fsanitize=address -fno-sanitize-recover=all)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=address -fno-sanitize-recover=all)
    if(EMSCRIPTEN)
        list(APPEND NOVA_SAN_FLAGS -Wno-limited-postlink-optimizations)
        list(APPEND NOVA_SAN_LINK_FLAGS -Wno-limited-postlink-optimizations)
    endif()
elseif(NOVA_SANITIZER STREQUAL "undefined")
    set(NOVA_C99_FLAGS -O1 -g -Wall -Wextra -Werror -pedantic)
    set(NOVA_CXX20_FLAGS -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    list(APPEND NOVA_SAN_FLAGS -fsanitize=undefined -fno-sanitize-recover=all)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=undefined -fno-sanitize-recover=all)
    if(EMSCRIPTEN)
        list(APPEND NOVA_SAN_FLAGS -Wno-limited-postlink-optimizations)
        list(APPEND NOVA_SAN_LINK_FLAGS -Wno-limited-postlink-optimizations)
    endif()
endif()

function(nova_abi_configure_c99 target_name)
    set_target_properties(${target_name} PROPERTIES
        C_STANDARD 99
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )
    target_compile_options(${target_name} PRIVATE ${NOVA_C99_FLAGS} ${NOVA_SAN_FLAGS})
endfunction()

# Real engine/extension v1.0 host runtime (fixed bounded copy at nova_extension.c:153).
add_library(nova_abi_real_host_v10 STATIC
    ${NOVA_EXT_DIR}/nova_extension.c
)
target_include_directories(nova_abi_real_host_v10 PUBLIC ${NOVA_EXT_DIR})
nova_abi_configure_c99(nova_abi_real_host_v10)

# Unmodified real engine/extension v1.0 pure C99 plugin (only sees v1.0 header).
add_library(nova_abi_real_mock_v10 STATIC
    ${NOVA_EXT_DIR}/mock_c99_lang.c
)
target_include_directories(nova_abi_real_mock_v10 PUBLIC ${NOVA_EXT_DIR})
nova_abi_configure_c99(nova_abi_real_mock_v10)

# Independent pure C99 v1.0 heap-exact plugin (only sees v1.0 header).
add_library(nova_abi_plugin_v10_heap STATIC
    ${CMAKE_CURRENT_LIST_DIR}/plugin_v10_heap.c
)
target_include_directories(nova_abi_plugin_v10_heap PRIVATE ${NOVA_EXT_DIR})
nova_abi_configure_c99(nova_abi_plugin_v10_heap)

# Independent pure C99 layout freeze, v1.1/v1.2 host, and v1.1/v1.2 plugin TUs.
add_library(nova_abi_compat_c99 STATIC
    ${CMAKE_CURRENT_LIST_DIR}/layout_freeze_c99.c
    ${CMAKE_CURRENT_LIST_DIR}/host_v1x_c99.c
    ${CMAKE_CURRENT_LIST_DIR}/plugin_v11_c99.c
    ${CMAKE_CURRENT_LIST_DIR}/plugin_v12_c99.c
)
target_include_directories(nova_abi_compat_c99 PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
    ${NOVA_EXT_DIR}
)
nova_abi_configure_c99(nova_abi_compat_c99)

# Zero-STL C++20 test host orchestrator.
add_executable(nova_abi_compat_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_abi_compat_main.cpp
)
target_include_directories(nova_abi_compat_tests PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${NOVA_EXT_DIR}
)
target_link_libraries(nova_abi_compat_tests PRIVATE
    nova_abi_compat_c99
    nova_abi_plugin_v10_heap
    nova_abi_real_mock_v10
    nova_abi_real_host_v10
)
target_compile_features(nova_abi_compat_tests PRIVATE cxx_std_20)
set_target_properties(nova_abi_compat_tests PROPERTIES
    CXX_EXTENSIONS OFF
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
target_compile_options(nova_abi_compat_tests PRIVATE ${NOVA_CXX20_FLAGS} ${NOVA_SAN_FLAGS})

if(EMSCRIPTEN)
    target_link_options(nova_abi_compat_tests PRIVATE
        ${NOVA_SAN_LINK_FLAGS}
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        -Wl,-Map=${CMAKE_BINARY_DIR}/nova_abi_compat_tests.map
    )
    set_target_properties(nova_abi_compat_tests PROPERTIES SUFFIX ".js")
endif()
