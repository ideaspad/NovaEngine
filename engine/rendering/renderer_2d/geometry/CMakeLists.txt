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

option(NOVA_BUILD_GEOMETRY_TESTS "Build standalone nova_renderer_2d_geometry_tests" ON)
if(NOVA_BUILD_GEOMETRY_TESTS AND TARGET nova_foundation AND NOT NOVA_SHIPPING
   AND NOT ANDROID AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS"
   AND (NOT DEFINED NOVA_BUILD_RENDERER_2D_TESTS OR NOVA_BUILD_RENDERER_2D_TESTS)
   AND NOT TARGET nova_renderer_2d_geometry_tests)
    add_executable(nova_renderer_2d_geometry_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_painter2d_shapes.cpp
    )
    target_link_libraries(nova_renderer_2d_geometry_tests PRIVATE
        nova_renderer_2d_geometry
        nova_foundation
    )
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_renderer_2d_geometry_tests)
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_renderer_2d_geometry_tests PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_renderer_2d_geometry_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(EMSCRIPTEN)
        target_link_options(nova_renderer_2d_geometry_tests PRIVATE
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=262144
        )
        set_target_properties(nova_renderer_2d_geometry_tests PROPERTIES SUFFIX ".js")
    endif()
endif()
