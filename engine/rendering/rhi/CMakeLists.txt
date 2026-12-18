# WebGPU-style RHI core library (DEV / GPU / BIND / CMD / SYNC / NULL).
add_library(nova_rhi STATIC
    ${CMAKE_CURRENT_LIST_DIR}/device/rhi_types.cpp
    ${CMAKE_CURRENT_LIST_DIR}/device/device_base.cpp
    ${CMAKE_CURRENT_LIST_DIR}/device/release_owner.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resources/format.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resources/descriptors.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resources/upload_ring.cpp
    ${CMAKE_CURRENT_LIST_DIR}/resources/deferred_deletion.cpp
    ${CMAKE_CURRENT_LIST_DIR}/binding/binding.cpp
    ${CMAKE_CURRENT_LIST_DIR}/binding/pipeline.cpp
    ${CMAKE_CURRENT_LIST_DIR}/binding/pipeline_cache.cpp
    ${CMAKE_CURRENT_LIST_DIR}/commands/command_stream.cpp
    ${CMAKE_CURRENT_LIST_DIR}/commands/command_encoder.cpp
    ${CMAKE_CURRENT_LIST_DIR}/sync/barrier_compiler.cpp
    ${CMAKE_CURRENT_LIST_DIR}/sync/tracker.cpp
)
if(NOT NOVA_SHIPPING)
    target_sources(nova_rhi PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/backends/null/null_device.cpp
    )
endif()
target_include_directories(nova_rhi PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nova_rhi PUBLIC nova_foundation)
nova_apply_own_target_options(nova_rhi)
if(NOVA_SHIPPING)
    target_compile_definitions(nova_rhi PUBLIC NOVA_SHIPPING=1)
endif()

option(NOVA_BUILD_RHI_TESTS "Build standalone nova_rhi_tests" ON)
if(NOVA_BUILD_RHI_TESTS)
    add_executable(nova_rhi_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_main.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_device.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_resources.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_binding.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_commands.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_sync.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_null.cpp
    )
    target_include_directories(nova_rhi_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/tests
    )
    target_link_libraries(nova_rhi_tests PRIVATE nova_rhi nova_foundation)
    nova_apply_own_target_options(nova_rhi_tests)
    set_target_properties(nova_rhi_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    add_executable(nova_rhi_purity_probe
        ${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp
    )
    target_include_directories(nova_rhi_purity_probe PRIVATE ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(nova_rhi_purity_probe PRIVATE nova_rhi)
    nova_apply_own_target_options(nova_rhi_purity_probe)
    set_target_properties(nova_rhi_purity_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    if(EMSCRIPTEN)
        foreach(test_target nova_rhi_tests nova_rhi_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
            set_target_properties(${test_target} PROPERTIES SUFFIX ".js")
        endforeach()
    elseif(NOT MSVC)
        foreach(test_target nova_rhi_tests nova_rhi_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -static-libgcc
                -Wl,--no-insert-timestamp
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
        endforeach()
    endif()
endif()
