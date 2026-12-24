# Native AOT bridge dependency. The Web probe retains its own wasm32 target.

set(_NOVA_DAS_NANO_LOCKED_MANIFEST_SHA256
    "1f67e8cbfc0d7fe9429f6507f0441d38415632bd5ebdb958c8fa0c2b3f2541e6")
set(_NOVA_DAS_NANO_LOCKED_CONTRACT_VERSION "1.0")
set(_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256
    "9eabd05317606873d338d3a975e02adbfaa2e9566dea56cde54f330eb5653ae3")

if(DEFINED NOVA_DAS_NANO_CONTRACT_VERSION
        AND NOT "${NOVA_DAS_NANO_CONTRACT_VERSION}" STREQUAL "${_NOVA_DAS_NANO_LOCKED_CONTRACT_VERSION}")
    message(FATAL_ERROR
        "NOVA_DAS_NANO_CONTRACT_VERSION mismatch: got '${NOVA_DAS_NANO_CONTRACT_VERSION}', "
        "expected '${_NOVA_DAS_NANO_LOCKED_CONTRACT_VERSION}'")
endif()
if(DEFINED NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256
        AND NOT "${NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256}" STREQUAL "${_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256}")
    message(FATAL_ERROR
        "NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256 mismatch: got '${NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256}', "
        "expected '${_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256}'")
endif()

# P21 script dual-bridge contract version & SHA-256 digests for P23 integration/manifest checks.
set(NOVA_DAS_NANO_CONTRACT_VERSION "${_NOVA_DAS_NANO_LOCKED_CONTRACT_VERSION}"
    CACHE INTERNAL "P21 script presentation protocol version")
set(NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256 "${_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256}"
    CACHE INTERNAL "P21 frozen presentation operation table SHA-256")

function(_nova_das_nano_check_flag_isolation family)
    set(_flag_vars
        CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE
        CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL
        CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE
        CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL
        CMAKE_EXE_LINKER_FLAGS CMAKE_EXE_LINKER_FLAGS_DEBUG CMAKE_EXE_LINKER_FLAGS_RELEASE
        CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO CMAKE_EXE_LINKER_FLAGS_MINSIZEREL
        CMAKE_SHARED_LINKER_FLAGS CMAKE_SHARED_LINKER_FLAGS_DEBUG CMAKE_SHARED_LINKER_FLAGS_RELEASE
        CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO CMAKE_SHARED_LINKER_FLAGS_MINSIZEREL
        CMAKE_STATIC_LINKER_FLAGS CMAKE_STATIC_LINKER_FLAGS_DEBUG CMAKE_STATIC_LINKER_FLAGS_RELEASE
        CMAKE_STATIC_LINKER_FLAGS_RELWITHDEBINFO CMAKE_STATIC_LINKER_FLAGS_MINSIZEREL
    )
    set(_gnu_clang_re "(^|[ \t])(-f(no-)?(exceptions|rtti|fp-contract=[^ \t]+|function-sections|data-sections|visibility=[^ \t]+|strict-aliasing|wrapv|wasm-exceptions|sanitize=[^ \t]+|objc-arc)|-W(all|extra|error|no-[^ \t]+|l,[^ \t]+)|-m(simd128|nontrapping-fptoint|arch=[^ \t]+)|-s[A-Z0-9_]+=[^ \t]+|--no-entry|-stdlib=[^ \t]+|-pthread)([ \t]|$)")
    set(_msvc_re "(^|[ \t])(/(W[0-4X]|Wall|WX|GR-?|EH[sa]+c?-?|permissive-|utf-8|bigobj|Zc:[^ \t]+|fp:[^ \t]+|wd[0-9]+|M[DT]d?|nologo|RTC1|Zi|Ob[0-2]|O[12dtx]|MAP:[^ \t]+|OPT:[^ \t]+|SUBSYSTEM:[^ \t]+|INCREMENTAL(:[^ \t]+)?|machine:[^ \t]+|LTCG|NXCOMPAT|DYNAMICBASE))([ \t]|$)")
    set(_emscripten_re "(^|[ \t])(-fwasm-exceptions|-msimd128|-mnontrapping-fptoint|--no-entry|-s[A-Z0-9_]+=[^ \t]+)([ \t]|$)")
    set(_apple_re "(^|[ \t])(-fobjc-arc|-Wl,-dead_strip|-Wl,-map,[^ \t]+)([ \t]|$)")
    set(_elf_ld_re "(^|[ \t])(-Wl,--gc-sections|-Wl,--no-undefined|-Wl,-Map=[^ \t]+|-Wl,--exclude-libs,[^ \t]+)([ \t]|$)")

    foreach(_var IN LISTS _flag_vars)
        if(NOT DEFINED ${_var} OR "${${_var}}" STREQUAL "")
            continue()
        endif()
        set(_val "${${_var}}")
        if(family STREQUAL "msvc")
            if(_val MATCHES "${_gnu_clang_re}")
                message(FATAL_ERROR "Cross-toolchain flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for Native Nano (msvc)")
            endif()
        else()
            if(_val MATCHES "${_msvc_re}")
                message(FATAL_ERROR "Cross-toolchain MSVC flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for Native Nano (${family})")
            endif()
            if(_val MATCHES "${_emscripten_re}")
                message(FATAL_ERROR "Cross-toolchain Emscripten flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for Native Nano (${family})")
            endif()
            if(NOT family STREQUAL "appleclang" AND _val MATCHES "${_apple_re}")
                message(FATAL_ERROR "Cross-toolchain Apple flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for Native Nano (${family})")
            endif()
            if(family STREQUAL "appleclang" AND _val MATCHES "${_elf_ld_re}")
                message(FATAL_ERROR "Cross-toolchain ELF linker flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for Native Nano (appleclang)")
            endif()
        endif()
    endforeach()
endfunction()

function(_nova_das_nano_validate_context require_compiler)
    set(_retired_targets
        ohos harmonyos minigame_wx minigame_tt wechat douyin minigame windows_vulkan mingw)
    if(DEFINED NOVA_TARGET)
        string(TOLOWER "${NOVA_TARGET}" _target_lc)
        if(_target_lc IN_LIST _retired_targets)
            message(FATAL_ERROR
                "Retired NOVA_TARGET='${NOVA_TARGET}' is not supported; "
                "NOVA_BUILD_DAS_NANO requires a native 64-bit NOVA_TARGET")
        endif()
    endif()
    if(EMSCRIPTEN OR NOT NOVA_TARGET MATCHES "^(windows|android|ios)$" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "NOVA_BUILD_DAS_NANO requires a native 64-bit NOVA_TARGET")
    endif()
    if(MINGW OR MSYS OR CYGWIN)
        message(FATAL_ERROR
            "Retired MinGW/MSYS/Cygwin toolchain is not supported by Native Nano")
    endif()

    if(DEFINED NOVA_PROFILE)
        string(TOLOWER "${NOVA_PROFILE}" _profile_lc)
        if(_profile_lc MATCHES "^release-2d-minigame-")
            message(FATAL_ERROR "Retired NOVA_PROFILE='${NOVA_PROFILE}' is not supported (ADR-0020)")
        endif()
        if(NOVA_TARGET STREQUAL "windows")
            set(_expected_profile release-2d-windows-static)
        else()
            set(_expected_profile release-2d-mobile)
        endif()
        if(NOT NOVA_PROFILE STREQUAL _expected_profile)
            message(FATAL_ERROR
                "Unsupported NOVA_PROFILE='${NOVA_PROFILE}' for Native Nano (${NOVA_TARGET}), expected ${_expected_profile}")
        endif()
    endif()

    if(NOVA_TARGET STREQUAL "windows")
        if(ANDROID OR APPLE)
            message(FATAL_ERROR "Native Nano windows target cannot mix Android or Apple markers")
        endif()
        if(DEFINED CMAKE_SYSTEM_NAME AND NOT "${CMAKE_SYSTEM_NAME}" STREQUAL ""
                AND NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
            message(FATAL_ERROR
                "CMAKE_SYSTEM_NAME='${CMAKE_SYSTEM_NAME}' conflicts with NOVA_TARGET='windows'")
        endif()
        if(DEFINED MSVC_CXX_ARCHITECTURE_ID AND NOT "${MSVC_CXX_ARCHITECTURE_ID}" STREQUAL ""
                AND NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
            message(FATAL_ERROR
                "Native Nano windows/D3D12 requires MSVC x64, got '${MSVC_CXX_ARCHITECTURE_ID}'")
        endif()
        if(DEFINED CMAKE_CXX_SIMULATE_ID AND NOT "${CMAKE_CXX_SIMULATE_ID}" STREQUAL "")
            message(FATAL_ERROR
                "Native Nano windows requires MSVC without compiler simulation (got '${CMAKE_CXX_SIMULATE_ID}')")
        endif()
        if(DEFINED MSVC AND NOT MSVC)
            message(FATAL_ERROR "Native Nano windows requires MSVC, got MSVC=${MSVC}")
        endif()
        if(require_compiler)
            if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
                message(FATAL_ERROR
                    "Native Nano windows requires MSVC compiler, got '${CMAKE_CXX_COMPILER_ID}'")
            endif()
        elseif(DEFINED CMAKE_CXX_COMPILER_ID AND NOT "${CMAKE_CXX_COMPILER_ID}" STREQUAL ""
                AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
            message(FATAL_ERROR
                "Native Nano windows requires MSVC compiler, got '${CMAKE_CXX_COMPILER_ID}'")
        endif()
        _nova_das_nano_check_flag_isolation("msvc")
    elseif(NOVA_TARGET STREQUAL "android")
        if(MSVC OR APPLE)
            message(FATAL_ERROR "Native Nano android target cannot mix MSVC or Apple markers")
        endif()
        if(DEFINED CMAKE_SYSTEM_NAME AND NOT "${CMAKE_SYSTEM_NAME}" STREQUAL ""
                AND NOT CMAKE_SYSTEM_NAME STREQUAL "Android")
            message(FATAL_ERROR
                "CMAKE_SYSTEM_NAME='${CMAKE_SYSTEM_NAME}' conflicts with NOVA_TARGET='android'")
        endif()
        if(DEFINED CMAKE_ANDROID_ARCH_ABI AND NOT "${CMAKE_ANDROID_ARCH_ABI}" STREQUAL ""
                AND NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
            message(FATAL_ERROR
                "Native Nano android requires arm64-v8a, got '${CMAKE_ANDROID_ARCH_ABI}'")
        endif()
        if(require_compiler)
            if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
                message(FATAL_ERROR
                    "Native Nano android requires NDK Clang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
            endif()
        elseif(DEFINED CMAKE_CXX_COMPILER_ID AND NOT "${CMAKE_CXX_COMPILER_ID}" STREQUAL ""
                AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
            message(FATAL_ERROR
                "Native Nano android requires NDK Clang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
        endif()
        _nova_das_nano_check_flag_isolation("clang")
    elseif(NOVA_TARGET STREQUAL "ios")
        if(MSVC OR ANDROID)
            message(FATAL_ERROR "Native Nano ios target cannot mix MSVC or Android markers")
        endif()
        if(DEFINED CMAKE_SYSTEM_NAME AND NOT "${CMAKE_SYSTEM_NAME}" STREQUAL ""
                AND NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
            message(FATAL_ERROR
                "CMAKE_SYSTEM_NAME='${CMAKE_SYSTEM_NAME}' conflicts with NOVA_TARGET='ios'")
        endif()
        if(DEFINED CMAKE_OSX_ARCHITECTURES AND NOT "${CMAKE_OSX_ARCHITECTURES}" STREQUAL ""
                AND NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64")
            message(FATAL_ERROR
                "Native Nano ios requires arm64, got '${CMAKE_OSX_ARCHITECTURES}'")
        endif()
        if(DEFINED CMAKE_OSX_SYSROOT AND NOT "${CMAKE_OSX_SYSROOT}" STREQUAL "")
            string(TOLOWER "${CMAKE_OSX_SYSROOT}" _ios_sdk)
            if(_ios_sdk MATCHES "simulator" OR "${CMAKE_OSX_SYSROOT}" MATCHES ";"
                    OR NOT _ios_sdk MATCHES "(^|/)iphoneos([0-9.]*[.]sdk)?$")
                message(FATAL_ERROR
                    "Native Nano ios requires the iPhoneOS device SDK, got '${CMAKE_OSX_SYSROOT}'")
            endif()
        endif()
        if(require_compiler)
            if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
                message(FATAL_ERROR
                    "Native Nano ios requires AppleClang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
            endif()
        elseif(DEFINED CMAKE_CXX_COMPILER_ID AND NOT "${CMAKE_CXX_COMPILER_ID}" STREQUAL ""
                AND NOT CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang")
            message(FATAL_ERROR
                "Native Nano ios requires AppleClang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
        endif()
        _nova_das_nano_check_flag_isolation("appleclang")
    endif()
endfunction()

function(nova_das_nano_resolve_compile_options OUT_OPTIONS)
    if(NOT "${OUT_OPTIONS}" MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
        message(FATAL_ERROR
            "nova_das_nano_resolve_compile_options requires a valid output variable name, got '${OUT_OPTIONS}'")
    endif()
    _nova_das_nano_validate_context(TRUE)
    if(NOVA_TARGET STREQUAL "windows")
        set(_opts /bigobj /GR- /EHs-c- /utf-8 /fp:precise /Zc:__cplusplus /wd4100 /wd4127)
    elseif(NOVA_TARGET STREQUAL "android")
        set(_opts -fno-exceptions -fno-rtti -ffp-contract=off -ffunction-sections -fdata-sections)
    elseif(NOVA_TARGET STREQUAL "ios")
        set(_opts -fno-exceptions -fno-rtti -ffp-contract=off)
    endif()
    set(${OUT_OPTIONS} "${_opts}" PARENT_SCOPE)
endfunction()

function(nova_add_das_nano)
    _nova_das_nano_validate_context(FALSE)
    if(NOVA_BUILD_DASCRIPT
            OR NOVA_RUNTIME_2D_ENABLE_DASCRIPT
            OR TARGET nova_das_full
            OR TARGET nova_das_uriparser
            OR TARGET nova_runtime_2d_script_das
            OR TARGET nova_das_nano)
        message(FATAL_ERROR "Native Nano requires a separate build without the daScript VM or probe")
    endif()

    set(DASCRIPT_DIR "$ENV{DASCRIPT_DIR}" CACHE PATH "Locked daScript checkout for native Nano")
    if("${DASCRIPT_DIR}" STREQUAL "")
        message(FATAL_ERROR "Native Nano requires -DDASCRIPT_DIR=<locked daScript checkout>, got '${DASCRIPT_DIR}'")
    endif()
    get_filename_component(DASLANG_NANO_ROOT "${DASCRIPT_DIR}" ABSOLUTE)
    set(NANO_SOURCES_DIR "${DASLANG_NANO_ROOT}/nano")
    if(NOT IS_DIRECTORY "${DASLANG_NANO_ROOT}"
            OR NOT EXISTS "${NANO_SOURCES_DIR}/sources.cmake"
            OR NOT EXISTS "${NANO_SOURCES_DIR}/include/daScript/das_config.h"
            OR NOT EXISTS "${DASLANG_NANO_ROOT}/include/daScript/daScript.h")
        message(FATAL_ERROR "Native Nano requires -DDASCRIPT_DIR=<locked daScript checkout>, got '${DASCRIPT_DIR}'")
    endif()

    # Lock the 5 Nano and 15 shared runtime sources from 886801f9 (baseline.lock.json).
    # CMake reads the text as LF on Windows too. Check before executing vendor CMake.
    file(READ "${NANO_SOURCES_DIR}/sources.cmake" _manifest)
    string(SHA256 _hash "${_manifest}")
    if(NOT _hash STREQUAL "${_NOVA_DAS_NANO_LOCKED_MANIFEST_SHA256}")
        message(FATAL_ERROR "Unexpected daScript nano/sources.cmake (${_hash}), check the locked checkout")
    endif()

    nova_das_nano_resolve_compile_options(_nova_das_nano_compile_options)

    include("${NANO_SOURCES_DIR}/sources.cmake")
    if(NOT NANO_OWN_SRC OR NOT NANO_SHARED_SRC)
        message(FATAL_ERROR "Locked daScript nano/sources.cmake did not populate NANO_OWN_SRC and NANO_SHARED_SRC")
    endif()
    foreach(_src IN LISTS NANO_OWN_SRC NANO_SHARED_SRC)
        if(NOT EXISTS "${_src}")
            message(FATAL_ERROR "Missing locked Native Nano source file: ${_src}")
        endif()
    endforeach()

    add_library(nova_das_nano STATIC ${NANO_OWN_SRC} ${NANO_SHARED_SRC})
    set_target_properties(nova_das_nano PROPERTIES
        POSITION_INDEPENDENT_CODE ON
        CXX_STANDARD_REQUIRED ON
        CXX_EXTENSIONS OFF)
    target_compile_features(nova_das_nano PUBLIC cxx_std_17)
    # Nano's Context and configuration headers must shadow the regular ones
    # for the private AOT bridge as well as for the shared runtime sources.
    target_include_directories(nova_das_nano SYSTEM BEFORE PUBLIC
        "${NANO_SOURCES_DIR}/include" "${DASLANG_NANO_ROOT}/include")
    target_compile_definitions(nova_das_nano PUBLIC DAS_NO_ASSERTIONS=1 SIZE_OF_VOID_P=${CMAKE_SIZEOF_VOID_P})
    target_compile_options(nova_das_nano PRIVATE ${_nova_das_nano_compile_options})
endfunction()

function(nova_das_nano_contract_info OUT_PREFIX)
    if(NOT "${OUT_PREFIX}" MATCHES "^[A-Za-z_][A-Za-z0-9_]*$")
        message(FATAL_ERROR
            "nova_das_nano_contract_info requires a valid output prefix, got '${OUT_PREFIX}'")
    endif()
    get_filename_component(_root "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/.." ABSOLUTE)
    set(_files
        "${_root}/engine/runtime_2d/script_world_api.hpp"
        "${_root}/templates/web/runtime2d_nano_aot_module.das"
        "${_root}/templates/web/runtime2d_nano_aot_host.cpp.tmpl"
        "${_root}/tools/binding_generator/presentation_ops.py"
    )
    set(_combined "")
    foreach(_f IN LISTS _files)
        if(NOT EXISTS "${_f}")
            message(FATAL_ERROR "Missing P21 script bridge contract file: ${_f}")
        endif()
        if(NOT CMAKE_SCRIPT_MODE_FILE)
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_f}")
        endif()
        file(READ "${_f}" _content)
        if(_f MATCHES "(script_world_api\\.hpp|runtime2d_nano_aot_module\\.das)$")
            string(FIND "${_content}" "${_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256}" _proto_pos)
            if(_proto_pos EQUAL -1)
                message(FATAL_ERROR
                    "P21 script bridge contract file ${_f} does not match pinned protocol SHA-256 "
                    "${_NOVA_DAS_NANO_LOCKED_PROTOCOL_SHA256}")
            endif()
        endif()
        string(SHA256 _fhash "${_content}")
        string(APPEND _combined "${_fhash}\n")
    endforeach()
    string(SHA256 _bundle_digest "${_combined}")
    set(${OUT_PREFIX}_VERSION "${NOVA_DAS_NANO_CONTRACT_VERSION}" PARENT_SCOPE)
    set(${OUT_PREFIX}_PROTOCOL_SHA256 "${NOVA_DAS_NANO_PRESENTATION_PROTOCOL_SHA256}" PARENT_SCOPE)
    set(${OUT_PREFIX}_BRIDGE_BUNDLE_SHA256 "${_bundle_digest}" PARENT_SCOPE)
endfunction()
