# BUILD-01..03: Foundation target inventory, private options and verification.
#
# Options are attached with target_*_options(... PRIVATE ...) per target. No
# INTERFACE options leak into consumers; each target records its own list in
# ${CMAKE_BINARY_DIR}/target_options_<CONFIG>.txt at configure time.

include("${CMAKE_CURRENT_LIST_DIR}/NovaMsvcIncludes.cmake")

if(MSVC)
    set(NOVA_OWN_COMPILE_OPTIONS /W4 /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus)
    if(NOVA_STRICT_WARNINGS)
        list(APPEND NOVA_OWN_COMPILE_OPTIONS /WX)
    endif()
else()
    set(NOVA_OWN_COMPILE_OPTIONS -O2 -Wall -Wextra -fno-exceptions -fno-rtti)
    if(NOVA_STRICT_WARNINGS)
        list(APPEND NOVA_OWN_COMPILE_OPTIONS -Werror)
    endif()
endif()

function(nova_apply_own_target_options target_name)
    target_compile_features(${target_name} PRIVATE cxx_std_20)
    set_target_properties(${target_name} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target_name} PRIVATE ${NOVA_OWN_COMPILE_OPTIONS})
    if(NOVA_BACKEND_DEFINE)
        target_compile_definitions(${target_name} PRIVATE ${NOVA_BACKEND_DEFINE}=1)
    endif()
endfunction()

# Resolve from the module, including when NovaEngine is an exported game's subproject.
get_filename_component(_nova_foundation_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)

# ---- nova_foundation static library ---------------------------------------
add_library(nova_foundation STATIC
    ${_nova_foundation_root}/engine/foundation/nova_foundation.cpp
)
target_include_directories(nova_foundation PUBLIC
    ${_nova_foundation_root}/engine/foundation
)
nova_apply_own_target_options(nova_foundation)
set_target_properties(nova_foundation PROPERTIES
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
)

# Mobile exports suppress runtime tests. Allow a separate opt-in isolation
# check without adding any test executable or library to the packaged game.
option(NOVA_VERIFY_FOUNDATION_LINKS "Enable standalone Foundation isolation target" OFF)
if(MSVC AND NOVA_BUILD_FOUNDATION_TESTS)
    add_executable(nova_foundation_intern_probe EXCLUDE_FROM_ALL
        ${_nova_foundation_root}/tests/foundation_intern/probe.cpp)
    target_link_libraries(nova_foundation_intern_probe PRIVATE nova_foundation)
    nova_apply_own_target_options(nova_foundation_intern_probe)
endif()

# ---- standalone foundation tests ------------------------------------------
if(NOVA_BUILD_FOUNDATION_TESTS OR NOVA_VERIFY_FOUNDATION_LINKS)
    add_executable(nova_foundation_tests
        ${_nova_foundation_root}/engine/foundation/tests/test_main.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_memory.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_accounting.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_sequence.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_hash.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_text.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_math.cpp
        ${_nova_foundation_root}/engine/foundation/tests/test_migration.cpp
    )
    target_link_libraries(nova_foundation_tests PRIVATE nova_foundation)
    if(NOT NOVA_BUILD_FOUNDATION_TESTS)
        set_property(TARGET nova_foundation_tests PROPERTY EXCLUDE_FROM_ALL TRUE)
    endif()
    target_include_directories(nova_foundation_tests PRIVATE
        ${_nova_foundation_root}/engine/foundation
    )
    nova_apply_own_target_options(nova_foundation_tests)
    set_target_properties(nova_foundation_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )

    set(_nova_probe_flags "")
    set(_nova_map "${CMAKE_BINARY_DIR}/nova_foundation_tests.map")
    if(CMAKE_CONFIGURATION_TYPES)
        set(_nova_map "${CMAKE_BINARY_DIR}/nova_foundation_tests_$<CONFIG>.map")
    endif()
    if(EMSCRIPTEN)
        set(NOVA_VERIFY_PLATFORM wasm)
        set(NOVA_TEST_LINK_OPTIONS
            -O2
            -sENVIRONMENT=node
            -sWASM_ASYNC_COMPILATION=0
            -sEXIT_RUNTIME=1
            "-Wl,-Map=${_nova_map}"
        )
        set_target_properties(nova_foundation_tests PROPERTIES SUFFIX ".js")
    elseif(MSVC)
        set(NOVA_VERIFY_PLATFORM windows)
        set(NOVA_TEST_LINK_OPTIONS "/MAP:${_nova_map}")
    elseif(ANDROID)
        set(NOVA_VERIFY_PLATFORM android)
        set(NOVA_TEST_LINK_OPTIONS -O2 "-Wl,-Map=${_nova_map}")
        set(_nova_probe_flags "--target=${CMAKE_CXX_COMPILER_TARGET}" "--sysroot=${CMAKE_SYSROOT}")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
        set(NOVA_VERIFY_PLATFORM ios)
        set(NOVA_TEST_LINK_OPTIONS "-Wl,-map,${_nova_map}")
        set(_nova_probe_flags "--ios-min=${CMAKE_OSX_DEPLOYMENT_TARGET}")
    else()
        message(FATAL_ERROR "No Foundation isolation checker for ${CMAKE_SYSTEM_NAME}")
    endif()
    target_link_options(nova_foundation_tests PRIVATE ${NOVA_TEST_LINK_OPTIONS})

    # BUILD-02 evidence: per-target options emitted for both targets.
    string(CONCAT NOVA_TARGET_OPTIONS_TEXT
        "platform=${NOVA_TARGET_PLATFORM}\n"
        "nova_foundation COMPILE_OPTIONS=$<TARGET_PROPERTY:nova_foundation,COMPILE_OPTIONS>\n"
        "nova_foundation LINK_OPTIONS=$<TARGET_PROPERTY:nova_foundation,LINK_OPTIONS>\n"
        "nova_foundation INTERFACE_COMPILE_OPTIONS=$<TARGET_PROPERTY:nova_foundation,INTERFACE_COMPILE_OPTIONS>\n"
        "nova_foundation_tests COMPILE_OPTIONS=$<TARGET_PROPERTY:nova_foundation_tests,COMPILE_OPTIONS>\n"
        "nova_foundation_tests LINK_OPTIONS=$<TARGET_PROPERTY:nova_foundation_tests,LINK_OPTIONS>\n"
    )
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/target_options_$<CONFIG>.txt"
        CONTENT "${NOVA_TARGET_OPTIONS_TEXT}"
    )

    # BUILD-03 verification helper. Requires Python 3; never replaces the
    # standalone cmake/check_foundation_links.py invocation recorded in evidence.
    if(NOVA_VERIFY_FOUNDATION_LINKS)
        find_package(Python3 COMPONENTS Interpreter REQUIRED)
    else()
        find_package(Python3 COMPONENTS Interpreter QUIET)
    endif()
    if(Python3_Interpreter_FOUND)
        add_custom_target(nova_verify_foundation_links
            COMMAND ${Python3_EXECUTABLE} ${_nova_foundation_root}/cmake/check_foundation_links.py
                --root ${_nova_foundation_root}
                --platform ${NOVA_VERIFY_PLATFORM}
                --compiler ${CMAKE_CXX_COMPILER}
                --map "${_nova_map}"
                --binary "$<TARGET_FILE:nova_foundation_tests>"
                --work-dir "${CMAKE_BINARY_DIR}/verify_work/$<CONFIG>"
                ${_nova_probe_flags}
            DEPENDS nova_foundation_tests
            COMMENT "Verifying Foundation header closure, links and binary imports"
            VERBATIM
        )
    endif()
endif()
