# 2D Renderer library (DRAW-01..06, CAN-01..04, BATCH-01..09).
# Links ONLY nova_foundation, nova_camera_2d, nova_rhi, and nova_render_core.
add_library(nova_renderer_2d STATIC
    ${CMAKE_CURRENT_LIST_DIR}/graphics2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/canvas_composer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/batcher2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/batch_frames2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/material_slots2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/material_params2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/sorting_group2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/mask_clip2d.cpp
    ${CMAKE_CURRENT_LIST_DIR}/texture_view_cache2d.cpp
)
if(NOT NOVA_SHIPPING)
    target_sources(nova_renderer_2d PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/debug_draw2d.cpp
    )
endif()
target_include_directories(nova_renderer_2d PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nova_renderer_2d PUBLIC
    nova_foundation
    nova_camera_2d
    nova_rhi
    nova_render_core
)
nova_apply_own_target_options(nova_renderer_2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_renderer_2d PRIVATE -ffp-contract=off)
endif()

# Runtime adapter owns Scene queries. Consumers of the drawing library need no Scene headers.
set(_scene_extract_dir "${CMAKE_CURRENT_LIST_DIR}/../../runtime_2d/scene_extract")
add_library(nova_scene_extract_2d STATIC "${_scene_extract_dir}/scene_extract.cpp")
target_include_directories(nova_scene_extract_2d PUBLIC "${_scene_extract_dir}")
target_link_libraries(nova_scene_extract_2d PUBLIC nova_renderer_2d nova_scene)
nova_apply_own_target_options(nova_scene_extract_2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_scene_extract_2d PRIVATE -ffp-contract=off)
endif()

option(NOVA_BUILD_RENDERER_2D_TESTS "Build standalone nova_renderer_2d_tests" ON)
if(NOVA_BUILD_RENDERER_2D_TESTS)
    add_executable(nova_renderer_2d_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_renderer2d.cpp
    )
    target_include_directories(nova_renderer_2d_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_renderer_2d_tests PRIVATE
        nova_renderer_2d
        nova_foundation
        nova_scene_extract_2d
        nova_camera_2d
        nova_rhi
        nova_render_core
    )
    nova_apply_own_target_options(nova_renderer_2d_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_renderer_2d_tests PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_renderer_2d_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    add_executable(nova_renderer_2d_purity_probe
        ${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp
    )
    target_include_directories(nova_renderer_2d_purity_probe PRIVATE ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(nova_renderer_2d_purity_probe PRIVATE nova_renderer_2d)
    nova_apply_own_target_options(nova_renderer_2d_purity_probe)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_renderer_2d_purity_probe PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_renderer_2d_purity_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    if(EMSCRIPTEN)
        # The combined G09 fixtures keep several complete draw lists on the stack.
        target_link_options(nova_renderer_2d_tests PRIVATE -sSTACK_SIZE=131072)
        foreach(test_target nova_renderer_2d_tests nova_renderer_2d_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -sSTACK_OVERFLOW_CHECK=2
                -sALLOW_MEMORY_GROWTH=1
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
            set_target_properties(${test_target} PROPERTIES SUFFIX ".js")
        endforeach()
    elseif(NOT MSVC)
        foreach(test_target nova_renderer_2d_tests nova_renderer_2d_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -static-libgcc
                -Wl,--no-insert-timestamp
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
        endforeach()
    endif()
endif()
