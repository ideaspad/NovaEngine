cmake_minimum_required(VERSION 3.22)

project(NovaPresentationP22Tests LANGUAGES CXX)

get_filename_component(_nova_repo_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)

include("${_nova_repo_root}/cmake/NovaFoundation.cmake")
add_subdirectory("${_nova_repo_root}/engine/diagnostics" "${CMAKE_BINARY_DIR}/nova_diagnostics")
include("${_nova_repo_root}/engine/runtime_2d/presentation/quality/CMakeLists.txt")

# 1. Main P22 test suite (inherits NOVA_DIAG_PROFILE_MODE: DEVELOPMENT by default, SHIPPING when configured).
add_executable(nova_p22_quality_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p22_quality.cpp"
)
target_link_libraries(nova_p22_quality_tests PRIVATE nova_presentation_quality)
nova_apply_own_target_options(nova_p22_quality_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p22_quality_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p22_quality_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

# 2. Standalone header purity probes (CPP_STYLE.md §2.2 & §7: each public header compiles alone without PCH).
add_library(nova_p22_header_probe_telemetry OBJECT
    "${CMAKE_CURRENT_LIST_DIR}/probe_telemetry_header.cpp"
)
target_link_libraries(nova_p22_header_probe_telemetry PRIVATE nova_presentation_quality)
nova_apply_own_target_options(nova_p22_header_probe_telemetry)

add_library(nova_p22_header_probe_types OBJECT
    "${CMAKE_CURRENT_LIST_DIR}/probe_types_header.cpp"
)
target_link_libraries(nova_p22_header_probe_types PRIVATE nova_presentation_quality)
nova_apply_own_target_options(nova_p22_header_probe_types)

add_library(nova_p22_header_probe_quota OBJECT
    "${CMAKE_CURRENT_LIST_DIR}/probe_quota_header.cpp"
)
target_link_libraries(nova_p22_header_probe_quota PRIVATE nova_presentation_quality)
nova_apply_own_target_options(nova_p22_header_probe_quota)

add_library(nova_p22_header_probe_controller OBJECT
    "${CMAKE_CURRENT_LIST_DIR}/probe_controller_header.cpp"
)
target_link_libraries(nova_p22_header_probe_controller PRIVATE nova_presentation_quality)
nova_apply_own_target_options(nova_p22_header_probe_controller)

if(EMSCRIPTEN)
    target_link_options(nova_p22_quality_tests PRIVATE
        -O2
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sSTACK_OVERFLOW_CHECK=2
        -sALLOW_MEMORY_GROWTH=1
    )
    set_target_properties(nova_p22_quality_tests PROPERTIES SUFFIX ".js")
endif()
