cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    set(CMAKE_CXX_LINKER_DEPFILE_SUPPORTED FALSE)
    project(NovaTd025AutoMountTests LANGUAGES C CXX)
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_ASSET_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_DIAGNOSTICS_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_VFX_TESTS OFF CACHE BOOL "" FORCE)

    set(_saved_src "${CMAKE_SOURCE_DIR}")
    set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
    include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${_saved_src}")
else()
    get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
endif()

if(WIN32)
    set(CMAKE_OBJECT_PATH_MAX 220)
endif()

if(NOT TARGET nova_runtime_2d)
    set(NOVA_RUNTIME_2D_ENABLE_UI OFF CACHE BOOL "" FORCE)
    set(NOVA_RUNTIME_2D_ENABLE_AI_PROBE OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_GPU_VERIFY OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RUNTIME_2D_SHIPPING_PROBE OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_VFX_HOST_TOOLS ON CACHE BOOL "" FORCE)
    add_subdirectory("${NOVA_REPO_ROOT}/engine/runtime_2d" "${CMAKE_BINARY_DIR}/_r2d" EXCLUDE_FROM_ALL)
endif()

add_executable(nova_td025_auto_mount_tests
    "${CMAKE_CURRENT_LIST_DIR}/test_td025_auto_mount.cpp"
)
target_link_libraries(nova_td025_auto_mount_tests PRIVATE
    nova_runtime_2d
    nova_asset
)
nova_apply_own_target_options(nova_td025_auto_mount_tests)

if(EMSCRIPTEN)
    set_target_properties(nova_td025_auto_mount_tests PROPERTIES SUFFIX ".js")
    target_link_options(nova_td025_auto_mount_tests PRIVATE
        -sENVIRONMENT=node
        -sNODERAWFS=1
        -sWASM_ASYNC_COMPILATION=0
        -sALLOW_MEMORY_GROWTH=1
        -sSTACK_SIZE=1048576
        -sEXIT_RUNTIME=1
    )
endif()
