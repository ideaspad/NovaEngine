# Never count cross-compiled mobile executables as host smoke tests.
if(ANDROID OR CMAKE_SYSTEM_NAME STREQUAL "iOS")
    message(STATUS "Nova CTest: ${NOVA_TARGET_PLATFORM} requires a device runner")
    return()
endif()
if(CMAKE_CROSSCOMPILING AND NOT CMAKE_CROSSCOMPILING_EMULATOR)
    message(STATUS "Nova CTest: no runner configured for ${NOVA_TARGET_PLATFORM}")
    return()
endif()

function(nova_register_test target group)
    if(TARGET ${target})
        # Using the target name lets CTest resolve the configuration-specific
        # path and prepend CROSSCOMPILING_EMULATOR (Node for emcmake).
        add_test(NAME ${target} COMMAND ${target})
        set_tests_properties(${target} PROPERTIES
            LABELS "${group};${NOVA_TARGET_PLATFORM}"
            TIMEOUT 120)
    endif()
endfunction()

foreach(module IN ITEMS foundation scene reflection extension headless
                        rhi render_core camera_2d renderer_2d localization
                        diagnostics packaging vfx2d asset input
                        ai_probe script_capacity script ui)
    nova_register_test(nova_${module}_tests unit)
endforeach()

foreach(module IN ITEMS rhi render_core camera_2d renderer_2d localization
                        diagnostics packaging vfx asset input ai_probe)
    nova_register_test(nova_${module}_purity_probe purity)
endforeach()

nova_register_test(nova_schema unit)
nova_register_test(nova_shipping unit)
nova_register_test(nova_vm_probe unit)

# Opt-in presentation integration test (OFF by default so 16/16 MSVC & 30/30 WASM CTest inventories stay exact).
if(NOVA_BUILD_PRESENTATION_TESTS)
    nova_register_test(nova_p23_assembly_tests unit)
endif()
