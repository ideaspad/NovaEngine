# Offline shader artifact consumer & PSO warmup manifest runtime (zero STL).
add_library(nova_shader_runtime STATIC
    ${CMAKE_CURRENT_LIST_DIR}/shader_digest.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shader_artifact.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shader_inspector.cpp
    ${CMAKE_CURRENT_LIST_DIR}/warmup_manifest.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shader_package.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shader_pipeline_contract.cpp
    ${CMAKE_CURRENT_LIST_DIR}/material_binding.cpp
    ${CMAKE_CURRENT_LIST_DIR}/shader_runtime.cpp
)
target_include_directories(nova_shader_runtime PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
)
target_link_libraries(nova_shader_runtime PUBLIC nova_rhi nova_foundation)
nova_apply_own_target_options(nova_shader_runtime)
