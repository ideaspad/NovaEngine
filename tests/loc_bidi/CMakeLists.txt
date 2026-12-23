cmake_minimum_required(VERSION 3.22)
project(NovaLocBidiTests LANGUAGES CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
set(NOVA_FOUNDATION_DIR "${NOVA_REPO_ROOT}/engine/foundation")
set(NOVA_LOC_DIR "${NOVA_REPO_ROOT}/engine/localization")

set(NOVA_SANITIZER "" CACHE STRING "Optional sanitizer mode: address or undefined")

set(NOVA_CXX20_FLAGS -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
set(NOVA_SAN_FLAGS)
set(NOVA_SAN_LINK_FLAGS)

if(NOVA_SANITIZER STREQUAL "address")
    set(NOVA_CXX20_FLAGS -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
    list(APPEND NOVA_SAN_FLAGS -fsanitize=address -fno-sanitize-recover=all)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=address -fno-sanitize-recover=all)
    if(EMSCRIPTEN)
        list(APPEND NOVA_SAN_FLAGS -Wno-limited-postlink-optimizations)
        list(APPEND NOVA_SAN_LINK_FLAGS -Wno-limited-postlink-optimizations)
    endif()
elseif(NOVA_SANITIZER STREQUAL "undefined")
    set(NOVA_CXX20_FLAGS -O1 -g -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
    list(APPEND NOVA_SAN_FLAGS -fsanitize=undefined -fno-sanitize-recover=all)
    list(APPEND NOVA_SAN_LINK_FLAGS -fsanitize=undefined -fno-sanitize-recover=all)
    if(EMSCRIPTEN)
        list(APPEND NOVA_SAN_FLAGS -Wno-limited-postlink-optimizations)
        list(APPEND NOVA_SAN_LINK_FLAGS -Wno-limited-postlink-optimizations)
    endif()
endif()

function(nova_loc_bidi_configure_cxx target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target_name} PRIVATE ${NOVA_CXX20_FLAGS} ${NOVA_SAN_FLAGS})
endfunction()

add_library(nova_loc_bidi_foundation STATIC
    ${NOVA_FOUNDATION_DIR}/nova_foundation.cpp
)
target_include_directories(nova_loc_bidi_foundation PUBLIC ${NOVA_FOUNDATION_DIR})
nova_loc_bidi_configure_cxx(nova_loc_bidi_foundation)

add_library(nova_loc_bidi_localization STATIC
    ${NOVA_LOC_DIR}/complex_text.cpp
    ${NOVA_LOC_DIR}/locale_id.cpp
    ${NOVA_LOC_DIR}/message_format.cpp
    ${NOVA_LOC_DIR}/string_table.cpp
    ${NOVA_LOC_DIR}/localization_server.cpp
)
target_include_directories(nova_loc_bidi_localization PUBLIC ${NOVA_LOC_DIR})
target_link_libraries(nova_loc_bidi_localization PUBLIC nova_loc_bidi_foundation)
nova_loc_bidi_configure_cxx(nova_loc_bidi_localization)

add_executable(nova_loc_bidi_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_loc_bidi_main.cpp
)
target_include_directories(nova_loc_bidi_tests PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${NOVA_LOC_DIR}
    ${NOVA_FOUNDATION_DIR}
)
target_link_libraries(nova_loc_bidi_tests PRIVATE
    nova_loc_bidi_localization
    nova_loc_bidi_foundation
)
nova_loc_bidi_configure_cxx(nova_loc_bidi_tests)
set_target_properties(nova_loc_bidi_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(EMSCRIPTEN)
    if(NOVA_SANITIZER STREQUAL "")
        target_link_options(nova_loc_bidi_tests PRIVATE -O2)
    else()
        # Instrumentation needs extra stack. Release exercises the default wasm stack.
        target_link_options(nova_loc_bidi_tests PRIVATE -sSTACK_SIZE=524288)
    endif()
    target_link_options(nova_loc_bidi_tests PRIVATE
        ${NOVA_SAN_LINK_FLAGS}
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_OVERFLOW_CHECK=2
        "-Wl,-Map=${CMAKE_BINARY_DIR}/nova_loc_bidi_tests.map"
    )
    set_target_properties(nova_loc_bidi_tests PROPERTIES SUFFIX ".js")
endif()
