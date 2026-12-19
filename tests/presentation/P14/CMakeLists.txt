cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(CMAKE_CXX_LINKER_DEPFILE_SUPPORTED FALSE)
    project(NovaPresentationP14Tests LANGUAGES C CXX)
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
    foreach(component FOUNDATION CAMERA_2D RHI RENDER_CORE RENDERER_2D SCENE)
        set(NOVA_BUILD_${component}_TESTS OFF CACHE BOOL "" FORCE)
    endforeach()

    set(_saved_src "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_saved_src}")
else()
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
endif()

set(_p14_engine_deps
    "scene:nova_scene"
    "camera/2d:nova_camera_2d"
    "rendering/rhi:nova_rhi"
    "rendering/core:nova_render_core"
    "rendering/renderer_2d:nova_renderer_2d"
)
foreach(_entry ${_p14_engine_deps})
    string(REPLACE ":" ";" _parts "${_entry}")
    list(GET _parts 0 _sub)
    list(GET _parts 1 _tgt)
    if(NOT TARGET ${_tgt})
        add_subdirectory("${NOVA_REPO_ROOT}/engine/${_sub}" "${CMAKE_CURRENT_BINARY_DIR}/engine/${_sub}" EXCLUDE_FROM_ALL)
    endif()
endforeach()

if(NOT TARGET nova_presentation_sprites)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/sprites"
                     "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/sprites")
endif()

add_executable(nova_p14_sprites_purity_probe
    "${CMAKE_CURRENT_LIST_DIR}/purity_probe.cpp"
)
target_link_libraries(nova_p14_sprites_purity_probe PRIVATE nova_presentation_sprites)
nova_apply_own_target_options(nova_p14_sprites_purity_probe)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p14_sprites_purity_probe PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p14_sprites_purity_probe PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

add_executable(nova_p14_sprites_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_p14_sprites.cpp"
)
target_link_libraries(nova_p14_sprites_tests PRIVATE nova_presentation_sprites)
nova_apply_own_target_options(nova_p14_sprites_tests)
if(MSVC)
    target_compile_definitions(nova_p14_sprites_tests PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_p14_sprites_tests PRIVATE -ffp-contract=off)
endif()
set_target_properties(nova_p14_sprites_tests PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)

if(EMSCRIPTEN)
    foreach(tgt nova_p14_sprites_purity_probe nova_p14_sprites_tests)
        set_target_properties(${tgt} PROPERTIES SUFFIX ".js")
        target_link_options(${tgt} PRIVATE
            -O2
            -sENVIRONMENT=node
            -sNODERAWFS=1
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sALLOW_MEMORY_GROWTH=1
            -sSTACK_SIZE=524288
        )
    endforeach()
endif()
