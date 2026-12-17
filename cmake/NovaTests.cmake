# Android tests need an installed app and a device runner. Do not launch an
# Android executable on the build host or count it as a passing smoke test.
if(ANDROID)
    message(STATUS "Nova CTest: Android requires a device runner")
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
