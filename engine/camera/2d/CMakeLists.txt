# 2D Camera & Screen Adaptation library (CAM-01..CAM-05).
# Links ONLY nova_foundation (zero GPU/window/UI/scene/PAL dependencies).
add_library(nova_camera_2d STATIC
    ${CMAKE_CURRENT_LIST_DIR}/screen_adapter.cpp
    ${CMAKE_CURRENT_LIST_DIR}/camera2d_controller.cpp
    ${CMAKE_CURRENT_LIST_DIR}/camera2d_system.cpp
    ${CMAKE_CURRENT_LIST_DIR}/camera2d_director.cpp
    ${CMAKE_CURRENT_LIST_DIR}/parallax2d.cpp
)
target_include_directories(nova_camera_2d PUBLIC ${CMAKE_CURRENT_LIST_DIR})
target_link_libraries(nova_camera_2d PUBLIC nova_foundation)
nova_apply_own_target_options(nova_camera_2d)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_camera_2d PRIVATE -ffp-contract=off)
endif()

option(NOVA_BUILD_CAMERA_2D_TESTS "Build standalone nova_camera_2d_tests" ON)
if(NOVA_BUILD_CAMERA_2D_TESTS)
    add_executable(nova_camera_2d_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_camera2d.cpp
    )
    target_include_directories(nova_camera_2d_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_camera_2d_tests PRIVATE nova_camera_2d nova_foundation)
    nova_apply_own_target_options(nova_camera_2d_tests)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_camera_2d_tests PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_camera_2d_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    add_executable(nova_camera_2d_purity_probe
        ${CMAKE_CURRENT_LIST_DIR}/tests/purity_probe.cpp
    )
    target_include_directories(nova_camera_2d_purity_probe PRIVATE ${CMAKE_CURRENT_LIST_DIR})
    target_link_libraries(nova_camera_2d_purity_probe PRIVATE nova_camera_2d)
    nova_apply_own_target_options(nova_camera_2d_purity_probe)
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_camera_2d_purity_probe PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_camera_2d_purity_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    if(EMSCRIPTEN)
        foreach(test_target nova_camera_2d_tests nova_camera_2d_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -sENVIRONMENT=node
                -sWASM_ASYNC_COMPILATION=0
                -sEXIT_RUNTIME=1
                -sSTACK_OVERFLOW_CHECK=2
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
            set_target_properties(${test_target} PROPERTIES SUFFIX ".js")
        endforeach()
    elseif(NOT MSVC)
        foreach(test_target nova_camera_2d_tests nova_camera_2d_purity_probe)
            target_link_options(${test_target} PRIVATE
                -O2
                -static-libgcc
                -Wl,--no-insert-timestamp
                -Wl,-Map=${CMAKE_BINARY_DIR}/${test_target}.map
            )
        endforeach()
    endif()
endif()
