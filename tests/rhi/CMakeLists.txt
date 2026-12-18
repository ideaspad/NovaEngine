# M2 TASK-003-02 RHI conformance + golden image runner (ADR-0024: Emscripten WASM + WebGL2 + Null).
cmake_minimum_required(VERSION 3.22)

if(NOT EMSCRIPTEN)
    message(FATAL_ERROR "ADR-0024: tests/rhi conformance runner requires Emscripten wasm32 (WebGL2 + Null).")
endif()

add_executable(rhi_conformance_webgl2
    ${CMAKE_CURRENT_LIST_DIR}/conformance_webgl2.cpp
)
target_include_directories(rhi_conformance_webgl2 PRIVATE
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/../../engine/rendering/rhi/backends/webgl2
)
target_link_libraries(rhi_conformance_webgl2 PRIVATE
    nova_rhi_webgl2
    nova_rhi
    nova_foundation
)
nova_apply_own_target_options(rhi_conformance_webgl2)
target_link_options(rhi_conformance_webgl2 PRIVATE
    -O2
    -sMODULARIZE=1
    -sEXPORT_NAME=createNovaConformance
    -sINVOKE_RUN=0
    -sEXPORTED_FUNCTIONS=_nova_conformance_phase1,_nova_conformance_phase2,_nova_conformance_artifact_count,_nova_conformance_artifact_size,_nova_conformance_artifact_ptr
    -sEXPORTED_RUNTIME_METHODS=ccall
    -sMIN_WEBGL_VERSION=2
    -sMAX_WEBGL_VERSION=2
    -sALLOW_MEMORY_GROWTH=1
    -sENVIRONMENT=web
    -sEXIT_RUNTIME=0
    -sASSERTIONS=1
    -sFORCE_FILESYSTEM=0
)
set_target_properties(rhi_conformance_webgl2 PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    SUFFIX ".js"
)
