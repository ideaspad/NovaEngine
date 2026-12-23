cmake_minimum_required(VERSION 3.22)
get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaSpineD3D12 LANGUAGES C CXX)
    set(CMAKE_OBJECT_PATH_MAX 220)
    set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
    set(NOVA_RUNTIME_2D_ENABLE_UI ON CACHE BOOL "" FORCE)
    set(NOVA_ENABLE_SPINE ON CACHE BOOL "" FORCE)
    set(NOVA_BUILD_VFX_HOST_TOOLS ON CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(_saved_root "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_saved_root}")
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" _r2d EXCLUDE_FROM_ALL)
endif()
if(NOT NOVA_ENABLE_SPINE OR NOT NOVA_SPINE_VENDOR_DIR OR NOT NOVA_RUNTIME_2D_ENABLE_UI)
    message(FATAL_ERROR "Spine readback requires official spine-cpp and RmlUi")
endif()
if(NOT TARGET nova_rhi_d3d12)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi/backends/d3d12" d3d12)
endif()
set_property(SOURCE "${NOVA_REPO_ROOT}/engine/runtime_2d/renderer_2d.cpp"
    TARGET_DIRECTORY nova_runtime_2d APPEND PROPERTY COMPILE_DEFINITIONS NOVA_BACKEND_D3D12=1)
add_executable(nova_runtime_spine_d3d12 ../integration/test_runtime_spine_app.cpp)
target_compile_definitions(nova_runtime_spine_d3d12 PRIVATE NOVA_SPINE_D3D12=1)
target_link_libraries(nova_runtime_spine_d3d12 PRIVATE
    nova_runtime_2d nova_scene nova_asset nova_spine_2d_bridge nova_rhi_d3d12 user32)
nova_apply_own_target_options(nova_runtime_spine_d3d12)

add_executable(nova_spine_fixture_writer write_fixture.cpp)
target_link_libraries(nova_spine_fixture_writer PRIVATE nova_spine_spn1)
nova_apply_own_target_options(nova_spine_fixture_writer)

# Optional daScript 0.6.6 interpreter from the Windows SDK. Keep SDK headers and
# its exception and fusion settings private to the existing interpreter bridge.
set(NOVA_SPINE_DAS_NATIVE "" CACHE PATH "Windows SDK native directory with nova_das_full.lib")
set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}" CACHE PATH "daScript checkout used to build the native SDK")
if(NOVA_SPINE_DAS_NATIVE)
    foreach(_dep IN ITEMS
            "${NOVA_SPINE_DAS_NATIVE}/nova_das_full.lib"
            "${NOVA_SPINE_DAS_NATIVE}/nova_das_uriparser.lib"
            "${NOVA_SPINE_DAS_NATIVE}/das_gen/include/nova_embedded_builtin_das.h"
            "${DASCRIPT_DIR}/include/daScript/daScript.h")
        if(NOT EXISTS "${_dep}")
            message(FATAL_ERROR "Missing daScript SDK input ${_dep}")
        endif()
    endforeach()
    add_library(nova_spine_test_das STATIC "${NOVA_REPO_ROOT}/engine/runtime_2d/script_bridge_das.cpp")
    target_compile_features(nova_spine_test_das PRIVATE cxx_std_20)
    target_compile_options(nova_spine_test_das PRIVATE /EHsc /GR- /bigobj /utf-8)
    target_include_directories(nova_spine_test_das PRIVATE "${DASCRIPT_DIR}/include"
        "${NOVA_SPINE_DAS_NATIVE}/das_gen/include")
    target_compile_definitions(nova_spine_test_das PRIVATE
        DAS_ENABLE_DYN_INCLUDES=1 DAS_ENABLE_EXCEPTIONS=1 DAS_FUSION=2 DAS_NO_ASSERTIONS=1
        SIZE_OF_VOID_P=8 NOMINMAX URIPARSER_BUILD_CHAR URI_STATIC_BUILD _CRT_SECURE_NO_WARNINGS _USE_MATH_DEFINES)
    target_link_libraries(nova_spine_test_das PRIVATE nova_runtime_2d
        "${NOVA_SPINE_DAS_NATIVE}/nova_das_full.lib" "${NOVA_SPINE_DAS_NATIVE}/nova_das_uriparser.lib")
    add_executable(nova_runtime_spine_das ../integration/test_runtime_spine_app.cpp)
    target_link_libraries(nova_runtime_spine_das PRIVATE nova_runtime_2d nova_scene nova_asset nova_spine_2d_bridge)
    nova_apply_own_target_options(nova_runtime_spine_das)
    foreach(_target IN ITEMS nova_runtime_spine_das nova_runtime_spine_d3d12)
        target_link_libraries(${_target} PRIVATE nova_spine_test_das)
        target_compile_definitions(${_target} PRIVATE NOVA_SPINE_SCRIPT=1)
    endforeach()
endif()
