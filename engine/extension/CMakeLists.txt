# Pure C99 extension ABI host runtime, C99 mock language and C++ test host.
if(NOT CMAKE_C_COMPILER_LOADED)
    enable_language(C)
endif()

function(nova_apply_c99_target_options target_name)
    set_target_properties(${target_name} PROPERTIES
        C_STANDARD 99
        C_STANDARD_REQUIRED ON
        C_EXTENSIONS OFF
    )
    if(MSVC)
        target_compile_options(${target_name} PRIVATE /O2 /W4 /WX /utf-8)
    else()
        target_compile_options(${target_name} PRIVATE -O2 -Wall -Wextra -Werror -pedantic)
    endif()
endfunction()

add_library(nova_extension STATIC
    ${CMAKE_CURRENT_LIST_DIR}/nova_extension.c
)
target_include_directories(nova_extension PUBLIC ${CMAKE_CURRENT_LIST_DIR})
nova_apply_c99_target_options(nova_extension)

add_library(nova_c99_mock STATIC
    ${CMAKE_CURRENT_LIST_DIR}/mock_c99_lang.c
)
target_include_directories(nova_c99_mock PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nova_c99_mock PUBLIC nova_extension)
nova_apply_c99_target_options(nova_c99_mock)

option(NOVA_BUILD_EXTENSION_TESTS "Build standalone nova_extension_tests" ON)
if(NOVA_BUILD_EXTENSION_TESTS)
    add_executable(nova_extension_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_extension_main.cpp
    )
    target_include_directories(nova_extension_tests PRIVATE ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(nova_extension_tests PRIVATE
        nova_c99_mock
        nova_extension
        nova_foundation
    )
    if(TARGET nova_reflection)
        target_link_libraries(nova_extension_tests PRIVATE nova_reflection)
    endif()
    nova_apply_own_target_options(nova_extension_tests)
    set_target_properties(nova_extension_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(EMSCRIPTEN)
        target_link_options(nova_extension_tests PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -Wl,-Map=${CMAKE_BINARY_DIR}/nova_extension_tests.map
        )
        set_target_properties(nova_extension_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_extension_tests PRIVATE
            -O2
            -static-libgcc
            -Wl,--no-insert-timestamp
            -Wl,-Map=${CMAKE_BINARY_DIR}/nova_extension_tests.map
        )
    endif()
endif()
