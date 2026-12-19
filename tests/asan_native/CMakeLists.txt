cmake_minimum_required(VERSION 3.22)
project(NovaWinNativeTests LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR
        "NovaWinNativeTests requires Windows x64 MSVC "
        "(got system=${CMAKE_SYSTEM_NAME}, compiler=${CMAKE_CXX_COMPILER_ID}, ptr=${CMAKE_SIZEOF_VOID_P})")
endif()

option(BUILD_TESTING "Register native Windows x64 MSVC core tests with CTest" ON)
option(NOVA_NATIVE_ENABLE_ASAN "Enable MSVC /fsanitize=address on native targets" OFF)
set(NOVA_MSVC_ASAN_ROOT "" CACHE PATH
    "Optional MSVC toolset version directory containing lib/x64 and bin/Hostx64/x64 ASan runtime")

get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)

# Avoid CMake's default /EHsc colliding with Nova's /EHs-c- (D9025 under /WX).
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

set(NOVA_NATIVE_ASAN_LIB_DIR "")
set(NOVA_NATIVE_ASAN_BIN_DIR "")
if(NOVA_NATIVE_ENABLE_ASAN)
    # MSVC /fsanitize=address is incompatible with /RTC* and incremental linking.
    foreach(flag_var CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE
                     CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL)
        if(DEFINED ${flag_var})
            string(REGEX REPLACE "/RTC[1csu]+" "" ${flag_var} "${${flag_var}}")
        endif()
    endforeach()
    foreach(link_var CMAKE_EXE_LINKER_FLAGS CMAKE_EXE_LINKER_FLAGS_DEBUG
                     CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO)
        if(DEFINED ${link_var})
            string(REPLACE "/INCREMENTAL" "/INCREMENTAL:NO" ${link_var} "${${link_var}}")
            string(REPLACE "/INCREMENTAL:NO:NO" "/INCREMENTAL:NO" ${link_var} "${${link_var}}")
        endif()
    endforeach()
    if(NOVA_MSVC_ASAN_ROOT)
        set(NOVA_NATIVE_ASAN_LIB_DIR "${NOVA_MSVC_ASAN_ROOT}/lib/x64")
        set(NOVA_NATIVE_ASAN_BIN_DIR "${NOVA_MSVC_ASAN_ROOT}/bin/Hostx64/x64")
    endif()
endif()

set(NOVA_NATIVE_COMPILE_OPTIONS
    /W4
    /WX
    /permissive-
    /utf-8
    /GR-
    /EHs-c-
    /fp:precise
    /Zc:__cplusplus
)

function(nova_native_apply_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target_name} PRIVATE ${NOVA_NATIVE_COMPILE_OPTIONS})
    if(NOVA_NATIVE_ENABLE_ASAN)
        target_compile_options(${target_name} PRIVATE /fsanitize=address /Zi)
    endif()
endfunction()

function(nova_native_configure_exe target_name)
    nova_native_apply_options(${target_name})
    set_target_properties(${target_name} PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
    if(NOVA_NATIVE_ENABLE_ASAN)
        target_link_options(${target_name} PRIVATE /INCREMENTAL:NO /DEBUG:FULL)
        if(NOVA_NATIVE_ASAN_LIB_DIR)
            target_link_options(${target_name} PRIVATE "/LIBPATH:${NOVA_NATIVE_ASAN_LIB_DIR}")
        endif()
    endif()
endfunction()

# ---- Core engine static libraries (compiled out-of-tree without touching root CMake) ----

add_library(nova_native_foundation STATIC
    "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp"
)
target_include_directories(nova_native_foundation PUBLIC
    "${NOVA_ROOT}/engine/foundation"
)
nova_native_apply_options(nova_native_foundation)

add_library(nova_native_scene STATIC
    "${NOVA_ROOT}/engine/scene/world/entity.cpp"
    "${NOVA_ROOT}/engine/scene/world/world.cpp"
    "${NOVA_ROOT}/engine/scene/world/world_sync.cpp"
    "${NOVA_ROOT}/engine/scene/hierarchy/hierarchy.cpp"
    "${NOVA_ROOT}/engine/scene/tick/timeline.cpp"
    "${NOVA_ROOT}/engine/scene/snapshot/json.cpp"
    "${NOVA_ROOT}/engine/scene/snapshot/binary.cpp"
    "${NOVA_ROOT}/engine/scene/prefab/prefab.cpp"
    "${NOVA_ROOT}/engine/scene/presentation/component_slots.cpp"
    "${NOVA_ROOT}/engine/scene/presentation/presentation_hierarchy.cpp"
    "${NOVA_ROOT}/engine/scene/presentation/prefab_tree.cpp"
    "${NOVA_ROOT}/engine/scene/presentation/instance_pool.cpp"
)
target_include_directories(nova_native_scene PUBLIC
    "${NOVA_ROOT}/engine/scene"
)
target_link_libraries(nova_native_scene PUBLIC nova_native_foundation)
nova_native_apply_options(nova_native_scene)

add_library(nova_native_rhi STATIC
    "${NOVA_ROOT}/engine/rendering/rhi/device/rhi_types.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/device/device_base.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/device/release_owner.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/resources/format.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/resources/descriptors.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/resources/upload_ring.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/resources/deferred_deletion.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/binding/binding.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/binding/pipeline.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/binding/pipeline_cache.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/commands/command_stream.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/commands/command_encoder.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/sync/barrier_compiler.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/sync/tracker.cpp"
    "${NOVA_ROOT}/engine/rendering/rhi/backends/null/null_device.cpp"
)
target_include_directories(nova_native_rhi PUBLIC
    "${NOVA_ROOT}/engine/rendering/rhi"
)
target_link_libraries(nova_native_rhi PUBLIC nova_native_foundation)
nova_native_apply_options(nova_native_rhi)

add_library(nova_native_vfx STATIC
    "${NOVA_ROOT}/engine/vfx/particle_buffer.cpp"
    "${NOVA_ROOT}/engine/vfx/emitter.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_system.cpp"
    "${NOVA_ROOT}/engine/vfx/data/nef1_reader.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_plan.cpp"
    "${NOVA_ROOT}/engine/vfx/vfx_cpu_runtime.cpp"
)
target_include_directories(nova_native_vfx PUBLIC
    "${NOVA_ROOT}/engine/vfx"
    "${NOVA_ROOT}/engine/vfx/data"
)
target_link_libraries(nova_native_vfx PUBLIC nova_native_foundation nova_native_rhi)
nova_native_apply_options(nova_native_vfx)

# ---- Core test executables (Foundation, Memory, Handle, Scene, VFX) ----

add_executable(nova_native_foundation_tests
    "${NOVA_ROOT}/engine/foundation/tests/test_main.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_memory.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_accounting.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_sequence.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_hash.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_text.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_math.cpp"
    "${NOVA_ROOT}/engine/foundation/tests/test_migration.cpp"
)
target_link_libraries(nova_native_foundation_tests PRIVATE nova_native_foundation)
nova_native_configure_exe(nova_native_foundation_tests)

add_executable(nova_native_handle_tests
    "${NOVA_ROOT}/tests/harden_handles/harden_handles_runner.cpp"
)
target_link_libraries(nova_native_handle_tests PRIVATE nova_native_foundation)
nova_native_configure_exe(nova_native_handle_tests)

add_executable(nova_native_container_san_tests
    "${NOVA_ROOT}/tests/sust01_container_san/sust01_container_tests.cpp"
)
target_include_directories(nova_native_container_san_tests PRIVATE
    "${NOVA_ROOT}/tests/sust01_container_san"
)
target_link_libraries(nova_native_container_san_tests PRIVATE nova_native_scene nova_native_foundation)
nova_native_configure_exe(nova_native_container_san_tests)

add_executable(nova_native_scene_tests
    "${NOVA_ROOT}/engine/scene/tests/scene_tests.cpp"
)
target_link_libraries(nova_native_scene_tests PRIVATE nova_native_scene)
nova_native_configure_exe(nova_native_scene_tests)

add_executable(nova_native_vfx_data_tests
    "${NOVA_ROOT}/engine/vfx/tests/test_vfx_data_loader.cpp"
)
target_link_libraries(nova_native_vfx_data_tests PRIVATE nova_native_vfx)
nova_native_configure_exe(nova_native_vfx_data_tests)

add_executable(nova_native_vfx_purity_probe
    "${NOVA_ROOT}/tests/vfx2d/purity_probe.cpp"
)
target_link_libraries(nova_native_vfx_purity_probe PRIVATE nova_native_vfx)
nova_native_configure_exe(nova_native_vfx_purity_probe)

# ---- 5-Dimension Core + Sanitizer Probe executable ----

add_executable(nova_native_san_probe
    "${CMAKE_CURRENT_SOURCE_DIR}/native_san_probe.cpp"
)
target_link_libraries(nova_native_san_probe PRIVATE
    nova_native_foundation
    nova_native_scene
    nova_native_rhi
    nova_native_vfx
)
nova_native_configure_exe(nova_native_san_probe)

if(BUILD_TESTING)
    enable_testing()

    add_test(NAME nova_native_foundation_tests COMMAND nova_native_foundation_tests)
    set_tests_properties(nova_native_foundation_tests PROPERTIES LABELS "unit;foundation;memory;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_handle_tests COMMAND nova_native_handle_tests)
    set_tests_properties(nova_native_handle_tests PROPERTIES LABELS "unit;handle;memory;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_container_san_tests COMMAND nova_native_container_san_tests)
    set_tests_properties(nova_native_container_san_tests PROPERTIES LABELS "unit;foundation;memory;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_scene_tests COMMAND nova_native_scene_tests)
    set_tests_properties(nova_native_scene_tests PROPERTIES LABELS "unit;scene;handle;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_vfx_data_tests COMMAND nova_native_vfx_data_tests)
    set_tests_properties(nova_native_vfx_data_tests PROPERTIES LABELS "unit;vfx;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_vfx_purity_probe COMMAND nova_native_vfx_purity_probe)
    set_tests_properties(nova_native_vfx_purity_probe PROPERTIES LABELS "purity;vfx;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_san_probe_clean COMMAND nova_native_san_probe clean)
    set_tests_properties(nova_native_san_probe_clean PROPERTIES LABELS "probe;5dim;windows-x64-msvc" TIMEOUT 120)

    add_test(NAME nova_native_probe_invalid_handle COMMAND nova_native_san_probe invalid_handle)
    set_tests_properties(nova_native_probe_invalid_handle PROPERTIES
        LABELS "negative;handle;windows-x64-msvc"
        WILL_FAIL TRUE
        TIMEOUT 60
    )

    add_test(NAME nova_native_probe_leak_nova COMMAND nova_native_san_probe leak_nova)
    set_tests_properties(nova_native_probe_leak_nova PROPERTIES
        LABELS "negative;memory;windows-x64-msvc"
        WILL_FAIL TRUE
        TIMEOUT 60
    )

    if(NOVA_NATIVE_ENABLE_ASAN)
        foreach(asan_mode oob_heap oob_stack uaf_heap uaf_nova)
            add_test(NAME nova_native_probe_asan_${asan_mode} COMMAND nova_native_san_probe ${asan_mode})
            set_tests_properties(nova_native_probe_asan_${asan_mode} PROPERTIES
                LABELS "negative;asan;windows-x64-msvc"
                WILL_FAIL TRUE
                ENVIRONMENT "ASAN_OPTIONS=halt_on_error=1:abort_on_error=0:exitcode=86"
                TIMEOUT 60
            )
        endforeach()
    endif()
endif()
