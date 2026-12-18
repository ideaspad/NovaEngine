# Native AOT bridge dependency. The Web probe retains its own wasm32 target.
function(nova_add_das_nano)
    if(NOT NOVA_TARGET MATCHES "^(windows|android|ios)$" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "NOVA_BUILD_DAS_NANO requires a native 64-bit NOVA_TARGET")
    endif()
    if(NOVA_BUILD_DASCRIPT OR TARGET nova_das_full OR TARGET nova_das_nano)
        message(FATAL_ERROR "Native Nano requires a separate build without the daScript VM or probe")
    endif()

    set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}" CACHE PATH "Locked daScript checkout for native Nano")
    set(DASLANG_NANO_ROOT "${DASCRIPT_DIR}")
    set(NANO_SOURCES_DIR "${DASLANG_NANO_ROOT}/nano")
    if(NOT EXISTS "${NANO_SOURCES_DIR}/sources.cmake"
            OR NOT EXISTS "${NANO_SOURCES_DIR}/include/daScript/das_config.h"
            OR NOT EXISTS "${DASLANG_NANO_ROOT}/include/daScript/daScript.h")
        message(FATAL_ERROR "Native Nano requires -DDASCRIPT_DIR=<locked daScript checkout>, got '${DASCRIPT_DIR}'")
    endif()

    # Lock the 5 Nano and 15 shared runtime sources from 886801f9 (baseline.lock.json).
    # CMake reads the text as LF on Windows too. Check before executing vendor CMake.
    file(READ "${NANO_SOURCES_DIR}/sources.cmake" _manifest)
    string(SHA256 _hash "${_manifest}")
    if(NOT _hash STREQUAL "1f67e8cbfc0d7fe9429f6507f0441d38415632bd5ebdb958c8fa0c2b3f2541e6")
        message(FATAL_ERROR "Unexpected daScript nano/sources.cmake (${_hash}), check the locked checkout")
    endif()
    include("${NANO_SOURCES_DIR}/sources.cmake")
    add_library(nova_das_nano STATIC ${NANO_OWN_SRC} ${NANO_SHARED_SRC})
    set_target_properties(nova_das_nano PROPERTIES POSITION_INDEPENDENT_CODE ON)
    target_compile_features(nova_das_nano PUBLIC cxx_std_17)
    # Nano's Context and configuration headers must shadow the regular ones
    # for the private AOT bridge as well as for the shared runtime sources.
    target_include_directories(nova_das_nano SYSTEM BEFORE PUBLIC
        "${NANO_SOURCES_DIR}/include" "${DASLANG_NANO_ROOT}/include")
    target_compile_definitions(nova_das_nano PUBLIC DAS_NO_ASSERTIONS=1 SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P})
    if(MSVC)
        target_compile_options(nova_das_nano PRIVATE /bigobj /GR- /EHs-c- /utf-8 /wd4100 /wd4127)
    else()
        target_compile_options(nova_das_nano PRIVATE
            -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections)
    endif()
endfunction()
