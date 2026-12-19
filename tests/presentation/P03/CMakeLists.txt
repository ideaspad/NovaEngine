cmake_minimum_required(VERSION 3.22)

project(NovaP03SpineGate LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

# Reuse NovaEngine's canonical foundation target and strict own-code options.
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
add_subdirectory("${NOVA_REPO_ROOT}/engine/extension/spine" spine_ext)

# 1. Public header purity test: compiles all public engine/extension/spine headers
#    WITHOUT any private/ or vendor include directories.
add_executable(p03_header_purity_test
    ${CMAKE_CURRENT_LIST_DIR}/test_header_purity.cpp
)
target_link_libraries(p03_header_purity_test PRIVATE nova_spine_gate)
nova_apply_own_target_options(p03_header_purity_test)
set_target_properties(p03_header_purity_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
if(EMSCRIPTEN)
    target_link_options(p03_header_purity_test PRIVATE
        -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1)
    set_target_properties(p03_header_purity_test PROPERTIES SUFFIX ".js")
endif()

if(NOVA_ENABLE_SPINE)
    # 2. Enabled build: full P03 SPN1 + private bridge + two-instance Sequence isolation suite.
    add_executable(p03_spine_tests
        ${CMAKE_CURRENT_LIST_DIR}/test_p03_spine_gate.cpp
    )
    target_link_libraries(p03_spine_tests PRIVATE nova_spine_gate)
    nova_apply_own_target_options(p03_spine_tests)
    set_target_properties(p03_spine_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(MSVC)
        target_link_options(p03_spine_tests PRIVATE "/MAP:${CMAKE_BINARY_DIR}/p03_spine_tests.map")
    elseif(EMSCRIPTEN)
        target_link_options(p03_spine_tests PRIVATE
            -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1
            "-Wl,-Map=${CMAKE_BINARY_DIR}/p03_spine_tests.map")
        set_target_properties(p03_spine_tests PROPERTIES SUFFIX ".js")
    else()
        target_link_options(p03_spine_tests PRIVATE "-Wl,-Map=${CMAKE_BINARY_DIR}/p03_spine_tests.map")
    endif()
else()
    # 3. Disabled build: pure simulation shell with NOVA_ENABLE_SPINE=0; audited for ZERO Spine symbols.
    add_executable(p03_disabled_shell
        ${CMAKE_CURRENT_LIST_DIR}/test_disabled_shell.cpp
    )
    target_link_libraries(p03_disabled_shell PRIVATE nova_spine_gate)
    nova_apply_own_target_options(p03_disabled_shell)
    set_target_properties(p03_disabled_shell PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(MSVC)
        target_link_options(p03_disabled_shell PRIVATE "/MAP:${CMAKE_BINARY_DIR}/p03_disabled_shell.map")
    elseif(EMSCRIPTEN)
        target_link_options(p03_disabled_shell PRIVATE
            -O2 -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1
            "-Wl,-Map=${CMAKE_BINARY_DIR}/p03_disabled_shell.map")
        set_target_properties(p03_disabled_shell PROPERTIES SUFFIX ".js")
    else()
        target_link_options(p03_disabled_shell PRIVATE "-Wl,-Map=${CMAKE_BINARY_DIR}/p03_disabled_shell.map")
    endif()
endif()
