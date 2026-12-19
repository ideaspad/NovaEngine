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
