# Standalone P11 Renderer2D presentation tests (V02, V06, V08, P11.a, TD-020).
add_executable(nova_p11_renderer2d_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_p11_renderer2d.cpp
)
target_link_libraries(nova_p11_renderer2d_tests PRIVATE
    nova_renderer_2d
    nova_foundation
    nova_scene
    nova_camera_2d
    nova_rhi
    nova_render_core
)
nova_apply_own_target_options(nova_p11_renderer2d_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p11_renderer2d_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p11_renderer2d_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
if(EMSCRIPTEN)
    target_link_options(nova_p11_renderer2d_tests PRIVATE
        -O2
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sSTACK_OVERFLOW_CHECK=2
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=262144
    )
    set_target_properties(nova_p11_renderer2d_tests PROPERTIES SUFFIX ".js")
endif()
