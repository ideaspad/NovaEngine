cmake_minimum_required(VERSION 3.22)
project(NovaUiWindowStackTests LANGUAGES C CXX)

get_filename_component(NOVA_REPO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

set(NOVA_SANITIZER "" CACHE STRING "Optional Emscripten/Clang sanitizer: address, undefined, or empty")
if(NOVA_SANITIZER)
    if(NOT NOVA_SANITIZER MATCHES "^(address|undefined)$")
        message(FATAL_ERROR "Unexpected NOVA_SANITIZER value: ${NOVA_SANITIZER}")
    endif()
    add_compile_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    add_link_options(-fsanitize=${NOVA_SANITIZER} -fno-sanitize-recover=all -g)
    if(NOVA_SANITIZER STREQUAL "undefined")
        # Own Nova targets compile with -fno-rtti (CPP_STYLE §5) while locked third-party
        # rmlui_core uses RTTI; UBSan vptr checks require RTTI on all polymorphic subclasses.
        add_compile_options(-fno-sanitize=vptr)
        add_link_options(-fno-sanitize=vptr)
    endif()
    if(EMSCRIPTEN)
        add_compile_options(-Wno-limited-postlink-optimizations)
        add_link_options(-Wno-limited-postlink-optimizations)
    endif()
endif()

set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_UI_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_BUILD_LOCALIZATION_TESTS OFF CACHE BOOL "" FORCE)
set(NOVA_STRICT_WARNINGS ON CACHE BOOL "" FORCE)

set(CMAKE_SOURCE_DIR "${NOVA_REPO_ROOT}")
include("${NOVA_REPO_ROOT}/cmake/NovaFoundation.cmake")
set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

add_subdirectory("${NOVA_REPO_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/core" render_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/camera/2d" camera_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/rendering/renderer_2d" renderer_2d EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/ui" ui EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_REPO_ROOT}/engine/localization" localization EXCLUDE_FROM_ALL)

if(NOVA_SANITIZER STREQUAL "undefined")
    # Locked unpatched RmlUi 6.1 (58c75153) Variant.inl:59 binds a 4-byte-aligned Variant::data
    # buffer to `const double&` on 32-bit wasm32. Keep FULL UBSan (including alignment) on
    # ui_window_stack.cpp, nova_localization, nova_foundation, and nova_ui_window_stack_tests;
    # only disable alignment checks on locked third-party rmlui_core and its Variant instantiation site.
    if(TARGET rmlui_core)
        target_compile_options(rmlui_core PRIVATE -fno-sanitize=alignment)
    endif()
    set_source_files_properties(
        "${NOVA_REPO_ROOT}/engine/ui/rmlui_bridge.cpp"
        TARGET_DIRECTORY nova_ui
        PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment"
    )
    if(EXISTS "${NOVA_REPO_ROOT}/engine/ui/rmlui_data_model.cpp")
        set_source_files_properties(
            "${NOVA_REPO_ROOT}/engine/ui/rmlui_data_model.cpp"
            TARGET_DIRECTORY nova_ui
            PROPERTIES COMPILE_OPTIONS "-fno-sanitize=alignment"
        )
    endif()
endif()

add_executable(nova_ui_window_stack_tests
    ${CMAKE_CURRENT_LIST_DIR}/test_ui_window_stack.cpp
)
target_link_libraries(nova_ui_window_stack_tests
    PRIVATE
        nova_ui
        nova_localization
)
nova_apply_own_target_options(nova_ui_window_stack_tests)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_ui_window_stack_tests PRIVATE -ffp-contract=off)
endif()

if(NOVA_SANITIZER)
    target_compile_options(nova_ui_window_stack_tests PRIVATE -O1)
    target_link_options(nova_ui_window_stack_tests PRIVATE -O1 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_ui_window_stack_tests.map")
else()
    target_link_options(nova_ui_window_stack_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_ui_window_stack_tests.map")
endif()

if(EMSCRIPTEN)
    target_link_options(nova_ui_window_stack_tests PRIVATE
        -sENVIRONMENT=node
        -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1
        -sALLOW_MEMORY_GROWTH=1
    )
    if(NOVA_SANITIZER STREQUAL "address")
        target_link_options(nova_ui_window_stack_tests PRIVATE -sINITIAL_MEMORY=134217728)
    else()
        target_link_options(nova_ui_window_stack_tests PRIVATE -sSTACK_OVERFLOW_CHECK=2)
    endif()
    set_target_properties(nova_ui_window_stack_tests PROPERTIES SUFFIX ".js")
else()
    message(FATAL_ERROR "ADR-0021: nova_ui_window_stack_tests requires Emscripten wasm32")
endif()
