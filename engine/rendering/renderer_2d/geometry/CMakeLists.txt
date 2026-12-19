# P15: Shared Trail/Ribbon/Line dynamic meshes & 2D dynamic drawing (V07, V14).
# Links ONLY nova_foundation and nova_rhi (headers from parent renderer_2d for Vertex2D / draw_types.hpp).
# Zero dependency on VFX, Spine, RmlUi, Scene, Camera, or platform backends.
add_library(nova_renderer_2d_geometry STATIC
    ${CMAKE_CURRENT_LIST_DIR}/dynamic_mesh.cpp
    ${CMAKE_CURRENT_LIST_DIR}/trail_ribbon.cpp
    ${CMAKE_CURRENT_LIST_DIR}/painter_2d.cpp
)
target_include_directories(nova_renderer_2d_geometry PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/..
)
target_link_libraries(nova_renderer_2d_geometry PUBLIC
    nova_foundation
    nova_rhi
)
if(COMMAND nova_apply_own_target_options)
    nova_apply_own_target_options(nova_renderer_2d_geometry)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_renderer_2d_geometry PRIVATE -ffp-contract=off)
endif()
