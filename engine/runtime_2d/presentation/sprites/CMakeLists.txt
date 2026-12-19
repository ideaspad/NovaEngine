# P14 Presentation Sprite Extraction Library (NSM1/NAT2, 9-Slice, Tiled, Sorting Groups, Dual-Viewport Batching).
# Strict ADR-0012 zero-STL static library fragment for P23 integration and out-of-tree standalone tests.

add_library(nova_presentation_sprites STATIC
    "${CMAKE_CURRENT_LIST_DIR}/sprite_map_format.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/sprite_binding_cache.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/sprite_geometry.cpp"
    "${CMAKE_CURRENT_LIST_DIR}/sprite_extractor.cpp"
)

target_include_directories(nova_presentation_sprites
    PUBLIC
        "${CMAKE_CURRENT_LIST_DIR}"
)

target_link_libraries(nova_presentation_sprites
    PUBLIC
        nova_foundation
        nova_rhi
        nova_renderer_2d
)

nova_apply_own_target_options(nova_presentation_sprites)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_presentation_sprites PRIVATE -ffp-contract=off)
endif()
