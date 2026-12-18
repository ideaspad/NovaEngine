# Render core: viewport/canvas/render target/Material/PipelineCache/RenderPipeline.
add_library(nova_render_core STATIC
    ${CMAKE_CURRENT_LIST_DIR}/viewport.cpp
    ${CMAKE_CURRENT_LIST_DIR}/canvas.cpp
    ${CMAKE_CURRENT_LIST_DIR}/render_target.cpp
    ${CMAKE_CURRENT_LIST_DIR}/pipeline_cache.cpp
    ${CMAKE_CURRENT_LIST_DIR}/render_pipeline.cpp
)
target_include_directories(nova_render_core PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/..
)
target_link_libraries(nova_render_core PUBLIC nova_rhi nova_foundation)
if(TARGET nova_kernel)
    target_link_libraries(nova_render_core PUBLIC nova_kernel)
endif()
nova_apply_own_target_options(nova_render_core)

option(NOVA_BUILD_RENDER_CORE_TESTS "Build standalone nova_render_core_tests" ON)
if(NOVA_BUILD_RENDER_CORE_TESTS)
    add_executable(nova_render_core_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_core_main.cpp
    )
    target_include_directories(nova_render_core_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/..
        ${CMAKE_CURRENT_LIST_DIR}/tests
    )
    target_link_libraries(nova_render_core_tests PRIVATE nova_render_core nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_render_core_tests)
    set_target_properties(nova_render_core_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    add_executable(nova_render_core_purity_probe
        ${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp
    )
    target_include_directories(nova_render_core_purity_probe PRIVATE ${CMAKE_CURRENT_LIST_DIR}/..)
    target_link_libraries(nova_render_core_purity_probe PRIVATE nova_render_core)
    nova_apply_own_target_options(nova_render_core_purity_probe)
    set_target_properties(nova_render_core_purity_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    if(EMSCRIPTEN)
        foreach(test_target nova_render_core_tests nova_render_core_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
            set_target_properties(${test_target} PROPERTIES SUFFIX ".js")
        endforeach()
    elseif(NOT MSVC)
        foreach(test_target nova_render_core_tests nova_render_core_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -static-libgcc
                -Wl,--no-insert-timestamp
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
        endforeach()
    endif()
endif()
