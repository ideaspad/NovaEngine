cmake_minimum_required(VERSION 3.22)

if(NOT TARGET nova_presentation_assembly)
    get_filename_component(_nova_pa_repo_root "${CMAKE_CURRENT_LIST_DIR}/../../../.." ABSOLUTE)
    if(NOT TARGET nova_presentation_contract AND EXISTS "${CMAKE_CURRENT_LIST_DIR}/../contract/CMakeLists.txt")
        add_subdirectory(
            "${CMAKE_CURRENT_LIST_DIR}/../contract"
            "${CMAKE_CURRENT_BINARY_DIR}/presentation_contract"
        )
    endif()
    add_library(nova_presentation_assembly STATIC
        "${CMAKE_CURRENT_LIST_DIR}/material_pipeline_registry.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/presentation_assembly.cpp"
    )
    target_include_directories(nova_presentation_assembly
        PUBLIC
            "${CMAKE_CURRENT_LIST_DIR}"
            "${_nova_pa_repo_root}/engine/runtime_2d"
            "${_nova_pa_repo_root}/engine/input"
            "${_nova_pa_repo_root}/engine/camera/2d"
            "${_nova_pa_repo_root}/engine/rendering/rhi"
            "${_nova_pa_repo_root}/engine/rendering/renderer_2d"
    )
    target_link_libraries(nova_presentation_assembly
        PUBLIC
            nova_foundation
    )
    if(TARGET nova_presentation_contract)
        target_link_libraries(nova_presentation_assembly PUBLIC nova_presentation_contract)
    endif()
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_presentation_assembly)
    endif()
endif()
