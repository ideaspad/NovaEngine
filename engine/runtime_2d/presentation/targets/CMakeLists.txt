# Presentation RenderTexture logical pool, dependency preflight & async readback (P13).
# Links ONLY nova_foundation and nova_camera_2d (zero RHI backend pointers / zero STL containers).
add_library(nova_presentation_targets STATIC
    ${CMAKE_CURRENT_LIST_DIR}/target_graph_preflight.cpp
    ${CMAKE_CURRENT_LIST_DIR}/render_texture_pool.cpp
)
target_include_directories(nova_presentation_targets PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(nova_presentation_targets PUBLIC
    nova_foundation
    nova_camera_2d
)
nova_apply_own_target_options(nova_presentation_targets)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_presentation_targets PRIVATE -ffp-contract=off)
endif()
