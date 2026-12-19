cmake_minimum_required(VERSION 3.22)
project(NovaP16SpineTests VERSION 0.1.0 LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

option(NOVA_STRICT_WARNINGS "Treat warnings as errors on Nova targets" ON)
option(NOVA_BUILD_FOUNDATION_TESTS "Build foundation tests" OFF)
option(NOVA_BUILD_SCENE_TESTS "Build scene tests" OFF)
option(NOVA_BUILD_CAMERA_2D_TESTS "Build camera 2d tests" OFF)
option(NOVA_BUILD_RHI_TESTS "Build rhi tests" OFF)
option(NOVA_BUILD_RENDER_CORE_TESTS "Build render core tests" OFF)
option(NOVA_BUILD_RENDERER_2D_TESTS "Build renderer 2d tests" OFF)
option(NOVA_ENABLE_SPINE "Enable Spine private bridge for P16 tests" ON)

include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" "${CMAKE_BINARY_DIR}/engine_scene")
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" "${CMAKE_BINARY_DIR}/engine_camera_2d")
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" "${CMAKE_BINARY_DIR}/engine_rhi")
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" "${CMAKE_BINARY_DIR}/engine_render_core")
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" "${CMAKE_BINARY_DIR}/engine_renderer_2d")
add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/time" "${CMAKE_BINARY_DIR}/engine_pres_time")
add_subdirectory("${NOVA_REPO_ROOT}/engine/extension/spine" "${CMAKE_BINARY_DIR}/engine_ext_spine")
add_subdirectory("${NOVA_REPO_ROOT}/engine/bridges/spine_2d" "${CMAKE_BINARY_DIR}/engine_spine_2d")

# Standalone header compilation purity probe (verifies zero STL & zero vendor header leaks).
add_executable(nova_p16_header_purity_probe
    "${CMAKE_CURRENT_LIST_DIR}/header_purity_probe.cpp"
)
target_link_libraries(nova_p16_header_purity_probe PRIVATE nova_spine_2d_bridge)
nova_apply_own_target_options(nova_p16_header_purity_probe)
set_target_properties(nova_p16_header_purity_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(NOVA_ENABLE_SPINE)
    add_executable(nova_p16_spine_tests
        "${CMAKE_CURRENT_LIST_DIR}/test_p16_spine_bridge.cpp"
    )
    target_link_libraries(nova_p16_spine_tests PRIVATE
        nova_spine_2d_bridge
        nova_presentation_time
        nova_renderer_2d
        nova_scene
        nova_foundation
    )
    nova_apply_own_target_options(nova_p16_spine_tests)
    set_target_properties(nova_p16_spine_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
else()
    add_executable(nova_p16_disabled_gate_tests
        "${CMAKE_CURRENT_LIST_DIR}/test_p16_disabled_gate.cpp"
    )
    target_link_libraries(nova_p16_disabled_gate_tests PRIVATE
        nova_spine_2d_bridge
        nova_foundation
    )
    nova_apply_own_target_options(nova_p16_disabled_gate_tests)
    set_target_properties(nova_p16_disabled_gate_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
