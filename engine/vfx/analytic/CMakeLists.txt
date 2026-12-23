# Standalone build fragment for P17 Analytic GPU Particles (specs/vfx-plan.md P12.a & P17.a).
# Owned exclusively by engine/vfx/analytic/ to avoid parent CMakeLists.txt write contention.

add_library(nova_vfx_analytic STATIC
    ${CMAKE_CURRENT_LIST_DIR}/analytic_curve_table.cpp
    ${CMAKE_CURRENT_LIST_DIR}/analytic_eval.cpp
    ${CMAKE_CURRENT_LIST_DIR}/analytic_birth_page.cpp
    ${CMAKE_CURRENT_LIST_DIR}/analytic_runtime.cpp
)
target_include_directories(nova_vfx_analytic PUBLIC "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_vfx_analytic PUBLIC nova_vfx nova_rhi nova_foundation)
if(COMMAND nova_apply_own_target_options)
    nova_apply_own_target_options(nova_vfx_analytic)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx_analytic PRIVATE -ffp-contract=off)
endif()

option(NOVA_BUILD_VFX_ANALYTIC_TESTS "Build standalone nova_vfx_analytic_tests" OFF)
if(NOVA_BUILD_VFX_ANALYTIC_TESTS)
    add_executable(nova_vfx_analytic_tests
        "${CMAKE_CURRENT_LIST_DIR}/tests/test_vfx_analytic_expanded.cpp"
    )
    target_link_libraries(nova_vfx_analytic_tests PRIVATE nova_vfx_analytic nova_vfx_host_cook)
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_vfx_analytic_tests)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_analytic_tests PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_vfx_analytic_tests PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_SIZE=262144
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(nova_vfx_analytic_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_vfx_analytic_tests PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endif()
