# WebGL2 (Tier 0) backend + real Headless Chrome WebGL2 WASM test harness.
if(NOT TARGET nova_rhi)
    add_subdirectory("${CMAKE_CURRENT_LIST_DIR}/../.." "${CMAKE_BINARY_DIR}/rhi_for_webgl2")
endif()

add_library(nova_rhi_webgl2 STATIC
    ${CMAKE_CURRENT_LIST_DIR}/webgl2_device.cpp
)
if(EMSCRIPTEN)
    target_sources(nova_rhi_webgl2 PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}/webgl2_commands.cpp
    )
endif()
target_include_directories(nova_rhi_webgl2 PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
)
target_link_libraries(nova_rhi_webgl2 PUBLIC
    nova_rhi
    nova_foundation
)
nova_apply_own_target_options(nova_rhi_webgl2)
set_target_properties(nova_rhi_webgl2 PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

if(EMSCRIPTEN)
    add_executable(nova_webgl2_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/webgl2_test_main.cpp
    )
    target_include_directories(nova_webgl2_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
        ${CMAKE_CURRENT_LIST_DIR}/tests
    )
    target_link_libraries(nova_webgl2_tests PRIVATE
        nova_rhi_webgl2
        nova_rhi
        nova_foundation
    )
    nova_apply_own_target_options(nova_webgl2_tests)
    target_link_options(nova_webgl2_tests PRIVATE
        -O2
        -sMODULARIZE=1
        -sEXPORT_NAME=createNovaWebGL2Tests
        -sINVOKE_RUN=0
        -sEXPORTED_FUNCTIONS=_nova_webgl2_phase1,_nova_webgl2_poll_fence,_nova_webgl2_begin_loss,_nova_webgl2_phase2
        -sEXPORTED_RUNTIME_METHODS=ccall
        -sMIN_WEBGL_VERSION=2
        -sMAX_WEBGL_VERSION=2
        -sALLOW_MEMORY_GROWTH=1
        -sENVIRONMENT=web
        -sEXIT_RUNTIME=0
        -sASSERTIONS=1
        -sFORCE_FILESYSTEM=0
    )
    set_target_properties(nova_webgl2_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
        SUFFIX ".js"
    )
else()
    add_executable(nova_rhi_webgl2_header_probe
        ${CMAKE_CURRENT_LIST_DIR}/tests/header_probe.cpp
    )
    target_include_directories(nova_rhi_webgl2_header_probe PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_rhi_webgl2_header_probe PRIVATE
        nova_rhi_webgl2
        nova_rhi
        nova_foundation
    )
    nova_apply_own_target_options(nova_rhi_webgl2_header_probe)
    if(MINGW)
        target_link_options(nova_rhi_webgl2_header_probe PRIVATE
            -O2
            -static-libgcc
            -Wl,--no-insert-timestamp
        )
    endif()
    set_target_properties(nova_rhi_webgl2_header_probe PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
