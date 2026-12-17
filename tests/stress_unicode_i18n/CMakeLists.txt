cmake_minimum_required(VERSION 3.22)
project(NovaStressUnicodeI18n LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_REFLECTION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_LOCALIZATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/reflection" reflection EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/localization" localization EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" ui EXCLUDE_FROM_ALL)

add_executable(stress_unicode_i18n
    ${CMAKE_CURRENT_LIST_DIR}/test_stress_unicode_i18n.cpp
    ${CMAKE_CURRENT_LIST_DIR}/reflection_stage.cpp
)
target_include_directories(stress_unicode_i18n PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(stress_unicode_i18n
    PRIVATE
        nova_foundation
        nova_localization
        nova_reflection
        nova_ui
)
nova_apply_own_target_options(stress_unicode_i18n)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(stress_unicode_i18n PRIVATE -ffp-contract=off)
endif()
target_link_options(stress_unicode_i18n PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/stress_unicode_i18n.map")

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: stress_unicode_i18n requires Emscripten wasm32")
endif()

target_link_options(stress_unicode_i18n PRIVATE
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sSTACK_SIZE=524288
    -sSTACK_OVERFLOW_CHECK=2
)
set_target_properties(stress_unicode_i18n PROPERTIES SUFFIX ".js")
