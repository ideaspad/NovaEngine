cmake_minimum_required(VERSION 3.22)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    project(NovaVfx LANGUAGES CXX)
    get_filename_component(root "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
    set(NOVA_STRICT_WARNINGS ON)
    set(NOVA_BUILD_FOUNDATION_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RHI_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDER_CORE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_CAMERA_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_RENDERER_2D_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_KERNEL_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_SCENE_TESTS OFF CACHE BOOL "" FORCE)
    set(NOVA_BUILD_PLATFORM_TESTS OFF CACHE BOOL "" FORCE)

    set(CMAKE_SOURCE_DIR "${root}")
    include("${root}/cmake/NovaFoundation.cmake")
    set(CMAKE_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}")

    add_subdirectory(../platform/core platform EXCLUDE_FROM_ALL)
    add_subdirectory(../kernel kernel EXCLUDE_FROM_ALL)
    add_subdirectory(../scene scene EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/rhi rhi EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/core render_core EXCLUDE_FROM_ALL)
    add_subdirectory(../camera/2d camera2d EXCLUDE_FROM_ALL)
    add_subdirectory(../rendering/renderer_2d renderer2d EXCLUDE_FROM_ALL)

    if(MINGW)
        set(CMAKE_CXX_STANDARD_LIBRARIES "-lkernel32 -lmsvcrt")
    endif()
    set(NOVA_BUILD_VFX_TESTS ON)
endif()

# VFX Core static library: links ONLY nova_foundation and nova_rhi (zero Renderer2D dependency).
add_library(nova_vfx STATIC
    ${CMAKE_CURRENT_LIST_DIR}/particle_buffer.cpp
    ${CMAKE_CURRENT_LIST_DIR}/emitter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/vfx_system.cpp
)
target_include_directories(nova_vfx PUBLIC "${CMAKE_CURRENT_LIST_DIR}" "${CMAKE_CURRENT_LIST_DIR}/data")
target_link_libraries(nova_vfx PUBLIC nova_foundation nova_rhi)
nova_apply_own_target_options(nova_vfx)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_vfx PRIVATE -ffp-contract=off)
endif()

option(NOVA_BUILD_VFX_DATA_TESTS "Build standalone nova_vfx_data_tests" OFF)
if(NOVA_BUILD_VFX_DATA_TESTS)
    add_executable(nova_vfx_data_tests "${CMAKE_CURRENT_LIST_DIR}/tests/test_vfx_data_loader.cpp")
    target_link_libraries(nova_vfx_data_tests PRIVATE nova_vfx)
    nova_apply_own_target_options(nova_vfx_data_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_data_tests PRIVATE -ffp-contract=off)
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_vfx_data_tests PRIVATE
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            -sSTACK_OVERFLOW_CHECK=2
            -sALLOW_MEMORY_GROWTH=1
        )
        set_target_properties(nova_vfx_data_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_vfx_data_tests PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
    endif()
endif()

option(NOVA_BUILD_VFX_TESTS "Build standalone nova_vfx2d_tests and nova_vfx_purity_probe" OFF)
if(NOVA_BUILD_VFX_TESTS)
    set(vfx_test_dir "${CMAKE_CURRENT_LIST_DIR}/../../tests/vfx2d")
    file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
         CONTENT "$<TARGET_PROPERTY:nova_vfx,LINK_LIBRARIES>")

    # Explicit 2D canvas output adapter bridging nova_vfx -> nova_renderer_2d.
    add_library(nova_vfx_2d_adapter STATIC
        "${vfx_test_dir}/canvas_output_2d.cpp"
    )
    target_include_directories(nova_vfx_2d_adapter PUBLIC "${vfx_test_dir}")
    target_link_libraries(nova_vfx_2d_adapter PUBLIC nova_vfx nova_renderer_2d)
    nova_apply_own_target_options(nova_vfx_2d_adapter)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_vfx_2d_adapter PRIVATE -ffp-contract=off)
    endif()

    # Pure VFX Core probe linking ONLY nova_vfx (proves zero Renderer2D/Scene/OS/GPU link leakage).
    add_executable(nova_vfx_purity_probe
        "${vfx_test_dir}/purity_probe.cpp"
    )
    target_link_libraries(nova_vfx_purity_probe PRIVATE nova_vfx)

    # Full FX-01..05 acceptance test suite (VFX Core + 2D Canvas adapter + Runtime2D canvas output + Graphics2D + Batcher2D + NullDevice).
    add_executable(nova_vfx2d_tests
        "${vfx_test_dir}/test_vfx2d.cpp"
        "${CMAKE_CURRENT_LIST_DIR}/../runtime_2d/vfx_canvas_output.cpp"
    )
    target_include_directories(nova_vfx2d_tests PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runtime_2d")
    target_link_libraries(nova_vfx2d_tests PRIVATE nova_vfx nova_vfx_2d_adapter nova_renderer_2d)
    if(EMSCRIPTEN)
        # The tier tests keep multiple emitter assets live while parsing JSON.
        target_link_options(nova_vfx2d_tests PRIVATE -sSTACK_SIZE=131072)
    endif()

    foreach(target nova_vfx2d_tests nova_vfx_purity_probe)
        nova_apply_own_target_options(${target})
        if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
            target_compile_options(${target} PRIVATE -ffp-contract=off)
        endif()
        target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
        if(EMSCRIPTEN)
            target_link_options(${target} PRIVATE
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -sSTACK_OVERFLOW_CHECK=2
                -sALLOW_MEMORY_GROWTH=1
            )
            set_target_properties(${target} PROPERTIES SUFFIX ".js")
        elseif(MINGW)
            target_link_options(${target} PRIVATE -static-libgcc -static-libstdc++ -Wl,--no-insert-timestamp)
        endif()
    endforeach()
endif()
