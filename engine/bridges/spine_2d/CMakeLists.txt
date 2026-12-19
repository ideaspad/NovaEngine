cmake_minimum_required(VERSION 3.22)

# P16 Spine 2D Character Bridge (engine/bridges/spine_2d/).
# Standalone CMake fragment consumable by P20, P23, P24, and out-of-tree P16 tests.
# Zero vendor Spine headers; consumes P03 exclusively via nova_spine_gate.

if(NOT TARGET nova_spine_2d_bridge)
    add_library(nova_spine_2d_bridge STATIC
        ${CMAKE_CURRENT_LIST_DIR}/spine_2d_bridge.cpp
    )
    target_include_directories(nova_spine_2d_bridge
        PUBLIC
            ${CMAKE_CURRENT_LIST_DIR}
            ${CMAKE_CURRENT_LIST_DIR}/../../runtime_2d/presentation/time
    )
    target_link_libraries(nova_spine_2d_bridge
        PUBLIC
            nova_foundation
            nova_scene
            nova_renderer_2d
            nova_spine_gate
    )
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_spine_2d_bridge)
    else()
        target_compile_features(nova_spine_2d_bridge PRIVATE cxx_std_20)
        set_target_properties(nova_spine_2d_bridge PROPERTIES CXX_EXTENSIONS OFF)
    endif()
endif()
