cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaP23IntegrationTests LANGUAGES C CXX)
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)

    set(_saved_src "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_saved_src}")
else()
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
endif()

if(NOT TARGET nova_asset)
    set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/asset" "${CMAKE_CURRENT_BINARY_DIR}/engine/asset")
endif()
if(NOT TARGET nova_diagnostics)
    set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/diagnostics" "${CMAKE_CURRENT_BINARY_DIR}/engine/diagnostics")
endif()
if(NOT TARGET nova_presentation_contract)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/contract" "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/contract")
endif()
if(NOT TARGET nova_presentation_time)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/time" "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/time")
endif()
if(NOT TARGET nova_presentation_tween)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/presentation/tween" "${CMAKE_CURRENT_BINARY_DIR}/engine/presentation/tween")
endif()
if(NOT TARGET nova_presentation_quality)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/quality" "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/quality")
endif()
if(NOT TARGET nova_presentation_assembly)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d/presentation/assembly" "${CMAKE_CURRENT_BINARY_DIR}/engine/runtime_2d/presentation/assembly")
endif()

add_executable(nova_p23_assembly_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_presentation_assembly.cpp"
)
target_link_libraries(nova_p23_assembly_tests PRIVATE
    nova_presentation_assembly
    nova_presentation_contract
    nova_presentation_time
    nova_presentation_tween
    nova_presentation_quality
    nova_asset
)
nova_apply_own_target_options(nova_p23_assembly_tests)
if(EMSCRIPTEN)
    set_target_properties(nova_p23_assembly_tests PROPERTIES SUFFIX ".js")
    target_link_options(nova_p23_assembly_tests PRIVATE
        -sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 -sEXIT_RUNTIME=1
    )
endif()

option(NOVA_BUILD_P23_LIVE_RUNTIME_E2E "Build live Runtime2DApp + RmlUi <nova-view> E2E test" OFF)
if(NOVA_BUILD_P23_LIVE_RUNTIME_E2E)
    if(WIN32)
        set(CMAKE_OBJECT_PATH_MAX 220)
    endif()
    if(NOT TARGET nova_runtime_2d)
        set(NOVA_RUNTIME_2D_ENABLE_UI ON CACHE BOOL "" FORCE)
        set(NOVA_BUILD_RUNTIME_2D_TESTS OFF CACHE BOOL "" FORCE)
        set(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY OFF CACHE BOOL "" FORCE)
        set(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE OFF CACHE BOOL "" FORCE)
        set(NOVA_BUILD_VFX_HOST_TOOLS ON CACHE BOOL "" FORCE)
        add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" "${CMAKE_BINARY_DIR}/_r2d" EXCLUDE_FROM_ALL)
    endif()
    add_executable(nova_p23_live_runtime_e2e
        "${CMAKE_CURRENT_LIST_DIR}/test_runtime_presentation_e2e.cpp"
    )
    target_link_libraries(nova_p23_live_runtime_e2e PRIVATE nova_runtime_2d)
    nova_apply_own_target_options(nova_p23_live_runtime_e2e)
    if(EMSCRIPTEN)
        set_target_properties(nova_p23_live_runtime_e2e PROPERTIES SUFFIX ".js")
        target_link_options(nova_p23_live_runtime_e2e PRIVATE
            -sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0
            -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 -sEXIT_RUNTIME=1
        )
    endif()
endif()

if(NOT TARGET nova_runtime_2d)
    if(WIN32)
        set(CMAKE_OBJECT_PATH_MAX 220)
    endif()
    set(NOVA_RUNTIME_2D_ENABLE_UI OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE OFF CACHE BOOL "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" "${CMAKE_BINARY_DIR}/_r2d" EXCLUDE_FROM_ALL)
endif()
if(NOT TARGET nova_renderer_2d_geometry)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d/geometry" "${CMAKE_BINARY_DIR}/_p/g" EXCLUDE_FROM_ALL)
endif()
add_executable(test_tween_painter_w10
    "${CMAKE_CURRENT_LIST_DIR}/test_tween_painter_w10.cpp"
)
target_link_libraries(test_tween_painter_w10 PRIVATE
    nova_runtime_2d
    nova_presentation_tween
    nova_renderer_2d_geometry
)
nova_apply_own_target_options(test_tween_painter_w10)
if(EMSCRIPTEN)
    set_target_properties(test_tween_painter_w10 PROPERTIES SUFFIX ".js")
    target_link_options(test_tween_painter_w10 PRIVATE
        -sENVIRONMENT=node -sNODERAWFS=1 -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1 -sSTACK_SIZE=1048576 -sEXIT_RUNTIME=1
    )
endif()
