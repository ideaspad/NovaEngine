# Reflection, Variant and call dispatch library (REF/VAL/CALL/GEN-01).
add_library(nova_reflection STATIC
    ${CMAKE_CURRENT_LIST_DIR}/value/variant.cpp
    ${CMAKE_CURRENT_LIST_DIR}/registry/class_db.cpp
    ${CMAKE_CURRENT_LIST_DIR}/registry/schema_export.cpp
    ${CMAKE_CURRENT_LIST_DIR}/registry/schema_evolution.cpp
    ${CMAKE_CURRENT_LIST_DIR}/call/call.cpp
)
target_include_directories(nova_reflection PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nova_reflection PUBLIC nova_foundation)
nova_apply_own_target_options(nova_reflection)

option(NOVA_BUILD_REFLECTION_TESTS "Build standalone nova_reflection_tests" ON)
if(NOVA_BUILD_REFLECTION_TESTS)
    add_executable(nova_reflection_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_main.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_registry.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_value.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_call.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_schema.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_schema_evolution.cpp
    )
    target_include_directories(nova_reflection_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/tests
    )
    target_link_libraries(nova_reflection_tests PRIVATE nova_reflection nova_foundation)
    nova_apply_own_target_options(nova_reflection_tests)
    set_target_properties(nova_reflection_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(EMSCRIPTEN)
        target_link_options(nova_reflection_tests PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -Wl,-Map=${CMAKE_BINARY_DIR}/nova_reflection_tests.map
        )
        set_target_properties(nova_reflection_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_reflection_tests PRIVATE
            -O2
            -static-libgcc
            -Wl,--no-insert-timestamp
            -Wl,-Map=${CMAKE_BINARY_DIR}/nova_reflection_tests.map
        )
    endif()
endif()
