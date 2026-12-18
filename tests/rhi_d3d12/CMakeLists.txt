set(_d3d12_backend "${CMAKE_CURRENT_LIST_DIR}/../../engine/rendering/rhi/backends/d3d12")
if(CMAKE_GENERATOR MATCHES "Ninja")
    set_property(SOURCE test_d3d12.cpp APPEND PROPERTY OBJECT_DEPENDS "${_d3d12_backend}/d3d12_device.hpp")
endif()
add_executable(nova_rhi_d3d12_tests test_d3d12.cpp)
target_link_libraries(nova_rhi_d3d12_tests PRIVATE nova_rhi_d3d12 user32)
nova_apply_own_target_options(nova_rhi_d3d12_tests)
add_test(NAME nova_rhi_d3d12_tests COMMAND nova_rhi_d3d12_tests)
set_tests_properties(nova_rhi_d3d12_tests PROPERTIES RUN_SERIAL TRUE LABELS "hardware;windows")

# Explicit target and command-line opt-in only. No device-removal code in nova_rhi_d3d12 or normal CTest.
if(NOT NOVA_SHIPPING AND NOT NOVA_NATIVE_PACKAGE_DIR)
    add_executable(nova_rhi_d3d12_recovery_tests EXCLUDE_FROM_ALL
        test_d3d12.cpp "${_d3d12_backend}/d3d12_device.cpp")
    target_include_directories(nova_rhi_d3d12_recovery_tests PRIVATE "${_d3d12_backend}")
    target_compile_definitions(nova_rhi_d3d12_recovery_tests PRIVATE NOVA_D3D12_LOCAL_RECOVERY_TEST=1)
    target_link_libraries(nova_rhi_d3d12_recovery_tests PRIVATE nova_rhi d3d12 dxgi user32)
    nova_apply_own_target_options(nova_rhi_d3d12_recovery_tests)
endif()
