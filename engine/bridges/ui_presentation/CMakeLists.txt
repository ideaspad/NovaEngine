cmake_minimum_required(VERSION 3.22)

get_filename_component(_nova_ui_pres_root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)

# NovaEngine P20: RmlUi presentation bridge & dynamic UI geometry integration.
# Public headers expose ZERO RmlUi headers/types and ZERO STL containers (ADR-0012).
add_library(nova_ui_presentation STATIC
    ${CMAKE_CURRENT_LIST_DIR}/ui_presentation_bridge.cpp
    ${_nova_ui_pres_root}/engine/ui/presentation_rmlui_element.cpp
)

target_include_directories(nova_ui_presentation
    PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
    PRIVATE
        ${_nova_ui_pres_root}/engine/ui
)

target_link_libraries(nova_ui_presentation
    PUBLIC
        nova_foundation
        nova_rhi
        nova_renderer_2d
        nova_ui
    PRIVATE
        rmlui_core
)

nova_apply_own_target_options(nova_ui_presentation)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_ui_presentation PRIVATE -ffp-contract=off)
endif()
