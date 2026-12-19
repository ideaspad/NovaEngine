cmake_minimum_required(VERSION 3.22)

# P03 Official Spine Private Bridge & Isolation Boundary (docs/architecture/presentation/spine.md).
# Standalone fragment consumable via add_subdirectory() by P16/P23 or out-of-tree P03 harnesses.

option(NOVA_ENABLE_SPINE "Enable official Spine private bridge extension (OFF = zero Spine runtime symbols)" OFF)
set(NOVA_SPINE_VENDOR_DIR "" CACHE PATH "Path to admitted official Esoteric spine-runtimes 4.2 checkout (repo root or spine-cpp/spine-cpp)")

# SDK-independent SPN1 v1 payload format and structural validator (usable by P07 even when NOVA_ENABLE_SPINE=OFF).
if(NOT TARGET nova_spine_spn1)
    add_library(nova_spine_spn1 INTERFACE)
    target_include_directories(nova_spine_spn1 INTERFACE
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_spine_spn1 INTERFACE nova_foundation)
endif()

if(NOVA_ENABLE_SPINE)
    set(_nova_spine_vendor_runtime 0)
    set(_nova_spine_cpp_dir "")
    if(NOVA_SPINE_VENDOR_DIR)
        if(EXISTS "${NOVA_SPINE_VENDOR_DIR}/spine-cpp/spine-cpp/include/spine/spine.h")
            set(_nova_spine_cpp_dir "${NOVA_SPINE_VENDOR_DIR}/spine-cpp/spine-cpp")
        elseif(EXISTS "${NOVA_SPINE_VENDOR_DIR}/include/spine/spine.h")
            set(_nova_spine_cpp_dir "${NOVA_SPINE_VENDOR_DIR}")
        else()
            message(FATAL_ERROR
                "NOVA_SPINE_VENDOR_DIR='${NOVA_SPINE_VENDOR_DIR}' does not contain official spine-cpp 4.2 header include/spine/spine.h")
        endif()
        set(_nova_spine_vendor_runtime 1)
    endif()

    if(_nova_spine_vendor_runtime AND NOT TARGET nova_spine_vendor_42)
        file(GLOB _nova_spine_vendor_sources CONFIGURE_DEPENDS "${_nova_spine_cpp_dir}/src/spine/*.cpp")
        if(NOT _nova_spine_vendor_sources)
            message(FATAL_ERROR "No spine-cpp sources found under '${_nova_spine_cpp_dir}/src/spine'")
        endif()
        add_library(nova_spine_vendor_42 STATIC ${_nova_spine_vendor_sources})
        # Public on nova_spine_vendor_42 ONLY — linked strictly PRIVATE into nova_spine_bridge (ADR-0012).
        target_include_directories(nova_spine_vendor_42 PUBLIC
            "${_nova_spine_cpp_dir}/include"
        )
        target_compile_features(nova_spine_vendor_42 PRIVATE cxx_std_17)
        if(MSVC)
            target_compile_options(nova_spine_vendor_42 PRIVATE
                $<$<NOT:$<CONFIG:Debug>>:/O2>
                /W0 /GR- /EHs-c- /D_CRT_SECURE_NO_WARNINGS
            )
        else()
            target_compile_options(nova_spine_vendor_42 PRIVATE
                $<$<NOT:$<CONFIG:Debug>>:-O2>
                -w -fno-exceptions -fno-rtti
            )
        endif()
    endif()

    if(NOT TARGET nova_spine_bridge)
        if(_nova_spine_vendor_runtime)
            set(_nova_spine_bridge_src ${CMAKE_CURRENT_LIST_DIR}/private/spine_vendor_42_bridge.cpp)
        else()
            set(_nova_spine_bridge_src ${CMAKE_CURRENT_LIST_DIR}/private/spine_private_bridge.cpp)
        endif()
        add_library(nova_spine_bridge STATIC
            ${_nova_spine_bridge_src}
        )
        target_include_directories(nova_spine_bridge
            PUBLIC
                ${CMAKE_CURRENT_LIST_DIR}
            PRIVATE
                ${CMAKE_CURRENT_LIST_DIR}/private
        )
        target_compile_definitions(nova_spine_bridge
            PUBLIC
                NOVA_ENABLE_SPINE=1
                NOVA_SPINE_VENDOR_RUNTIME=${_nova_spine_vendor_runtime}
        )
        target_link_libraries(nova_spine_bridge
            PUBLIC
                nova_foundation
                nova_spine_spn1
        )
        if(_nova_spine_vendor_runtime)
            # Vendor library and headers stay strictly PRIVATE to nova_spine_bridge!
            target_link_libraries(nova_spine_bridge PRIVATE nova_spine_vendor_42)
        endif()
        if(COMMAND nova_apply_own_target_options)
            nova_apply_own_target_options(nova_spine_bridge)
        else()
            target_compile_features(nova_spine_bridge PRIVATE cxx_std_20)
        endif()
    endif()

    if(NOT TARGET nova_spine_gate)
        add_library(nova_spine_gate INTERFACE)
        target_link_libraries(nova_spine_gate INTERFACE nova_spine_bridge)
    endif()
else()
    # Disabled path: ZERO Spine runtime sources compiled, ZERO Spine runtime library linked.
    if(NOT TARGET nova_spine_gate)
        add_library(nova_spine_gate INTERFACE)
        target_include_directories(nova_spine_gate INTERFACE
            ${CMAKE_CURRENT_LIST_DIR}
        )
        target_compile_definitions(nova_spine_gate INTERFACE
            NOVA_ENABLE_SPINE=0
            NOVA_SPINE_VENDOR_RUNTIME=0
        )
        target_link_libraries(nova_spine_gate INTERFACE
            nova_foundation
            nova_spine_spn1
        )
    endif()
endif()
