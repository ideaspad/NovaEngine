cmake_minimum_required(VERSION 3.22)

add_executable(nova_diagnostics_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_diagnostics.cpp
)
add_executable(nova_diagnostics_purity_probe
    ${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp
)
add_executable(nova_diagnostics_bench
    ${CMAKE_CURRENT_LIST_DIR}/bench_overhead.cpp
)

foreach(target nova_diagnostics_tests nova_diagnostics_purity_probe nova_diagnostics_bench)
    target_link_libraries(${target} PRIVATE nova_diagnostics)
    nova_apply_own_target_options(${target})
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(${target} PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(${target} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    )
    target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_BINARY_DIR}/${target}.map")
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    endif()
endforeach()
