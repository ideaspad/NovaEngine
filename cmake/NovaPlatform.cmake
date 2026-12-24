# RFC-0014: the toolchain must agree with the requested target. The host
# system is never used to infer a cross-compiled backend.

set(_nova_retired_targets
    ohos harmonyos minigame_wx minigame_tt wechat douyin minigame windows_vulkan mingw)
set(_nova_retired_systems ohos harmonyos)
set(_nova_retired_backends warp moltenvk null auto opengl opengles d3d11 dx11)

if(DEFINED NOVA_TARGET)
    string(TOLOWER "${NOVA_TARGET}" _nova_req_target_lc)
    if(_nova_req_target_lc IN_LIST _nova_retired_targets)
        message(FATAL_ERROR
            "Retired NOVA_TARGET='${NOVA_TARGET}' is not supported "
            "(ADR-0020/ADR-0024/ADR-0026/ADR-0027); supported targets: web, android, windows, ios")
    endif()
endif()

string(TOLOWER "${CMAKE_SYSTEM_NAME}" _nova_sys_lc)
if(_nova_sys_lc IN_LIST _nova_retired_systems)
    message(FATAL_ERROR
        "Retired target system '${CMAKE_SYSTEM_NAME}' is not supported (ADR-0024/ADR-0027)")
endif()

if(MINGW OR MSYS OR CYGWIN)
    message(FATAL_ERROR
        "Retired MinGW/MSYS/Cygwin toolchain is not supported; "
        "windows/D3D12 requires MSVC x64 (ADR-0021/ADR-0026)")
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Emscripten")
    if(NOT EMSCRIPTEN)
        message(FATAL_ERROR
            "Inconsistent Emscripten toolchain: CMAKE_SYSTEM_NAME='${CMAKE_SYSTEM_NAME}', EMSCRIPTEN='${EMSCRIPTEN}'")
    endif()
    if(MSVC OR ANDROID OR APPLE)
        message(FATAL_ERROR "web/WebGL2 toolchain cannot mix MSVC, Android, or Apple markers")
    endif()
    if(NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "web/WebGL2 requires wasm32")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "web/WebGL2 requires Emscripten Clang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
    endif()
    if(DEFINED CMAKE_C_COMPILER_ID AND NOT "${CMAKE_C_COMPILER_ID}" STREQUAL ""
            AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "web/WebGL2 requires matching Clang C compiler, got '${CMAKE_C_COMPILER_ID}'")
    endif()
    set(_nova_platform web)
    set(_nova_backends WebGL2)
    set(_nova_profiles release-2d-web-static release-2d-web-source dev-desktop experiment-2d-serialized)
    set(NOVA_TARGET_PLATFORM wasm32-emscripten)
    set(NOVA_PLATFORM_TOOLCHAIN_FAMILY emscripten)
    set(NOVA_PLATFORM_CXX_FLAGS -fno-exceptions -fno-rtti -ffp-contract=off -ffunction-sections -fdata-sections)
    set(NOVA_PLATFORM_LINKER_FLAGS -Wl,--gc-sections)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Android")
    if(NOT ANDROID)
        message(FATAL_ERROR
            "Inconsistent Android toolchain: CMAKE_SYSTEM_NAME='${CMAKE_SYSTEM_NAME}', ANDROID='${ANDROID}'")
    endif()
    if(MSVC OR EMSCRIPTEN OR APPLE)
        message(FATAL_ERROR "android toolchain cannot mix MSVC, Emscripten, or Apple markers")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "android requires NDK Clang compiler, got '${CMAKE_CXX_COMPILER_ID}'")
    endif()
    if(DEFINED CMAKE_C_COMPILER_ID AND NOT "${CMAKE_C_COMPILER_ID}" STREQUAL ""
            AND NOT CMAKE_C_COMPILER_ID STREQUAL "Clang")
        message(FATAL_ERROR "android requires matching Clang C compiler, got '${CMAKE_C_COMPILER_ID}'")
    endif()
    if(NOT CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|armeabi-v7a|x86_64|x86)$")
        message(FATAL_ERROR "Unsupported or missing CMAKE_ANDROID_ARCH_ABI='${CMAKE_ANDROID_ARCH_ABI}'")
    endif()
    if(CMAKE_ANDROID_ARCH_ABI MATCHES "^(arm64-v8a|x86_64)$" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR
            "Android ABI '${CMAKE_ANDROID_ARCH_ABI}' conflicts with pointer width ${CMAKE_SIZEOF_VOID_P}")
    endif()
    if(CMAKE_ANDROID_ARCH_ABI MATCHES "^(armeabi-v7a|x86)$" AND NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR
            "Android ABI '${CMAKE_ANDROID_ARCH_ABI}' conflicts with pointer width ${CMAKE_SIZEOF_VOID_P}")
    endif()
    set(_nova_platform android)
    set(_nova_backends GLES3 Vulkan)
    set(_nova_profiles release-2d-mobile)
    set(NOVA_TARGET_PLATFORM "android-${CMAKE_ANDROID_ARCH_ABI}")
    set(NOVA_PLATFORM_TOOLCHAIN_FAMILY clang)
    set(NOVA_PLATFORM_CXX_FLAGS -fno-exceptions -fno-rtti -ffp-contract=off -ffunction-sections -fdata-sections)
    set(NOVA_PLATFORM_LINKER_FLAGS -Wl,--gc-sections)
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows")
    if(EMSCRIPTEN OR ANDROID OR APPLE)
        message(FATAL_ERROR "windows/D3D12 toolchain cannot mix Emscripten, Android, or Apple markers")
    endif()
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
            OR (DEFINED MSVC AND NOT MSVC)
            OR (DEFINED CMAKE_CXX_SIMULATE_ID AND NOT "${CMAKE_CXX_SIMULATE_ID}" STREQUAL "")
            OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
            OR NOT MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64")
        message(FATAL_ERROR
            "windows/D3D12 requires MSVC x64, got ${CMAKE_CXX_COMPILER_ID} ${MSVC_CXX_ARCHITECTURE_ID}")
    endif()
    if(DEFINED CMAKE_C_COMPILER_ID AND NOT "${CMAKE_C_COMPILER_ID}" STREQUAL ""
            AND NOT CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        message(FATAL_ERROR "windows/D3D12 requires matching MSVC C compiler, got '${CMAKE_C_COMPILER_ID}'")
    endif()
    set(_nova_platform windows)
    set(_nova_backends D3D12)
    set(_nova_profiles release-2d-windows-static)
    set(NOVA_TARGET_PLATFORM windows-x64-msvc)
    set(NOVA_PLATFORM_TOOLCHAIN_FAMILY msvc)
    set(NOVA_PLATFORM_CXX_FLAGS /GR- /EHs-c- /utf-8 /fp:precise /Zc:__cplusplus /permissive-)
    set(NOVA_PLATFORM_LINKER_FLAGS /OPT:REF /OPT:ICF)
elseif(CMAKE_SYSTEM_NAME STREQUAL "iOS")
    if(MSVC OR EMSCRIPTEN OR ANDROID)
        message(FATAL_ERROR "ios/Metal toolchain cannot mix MSVC, Emscripten, or Android markers")
    endif()
    string(TOLOWER "${CMAKE_OSX_SYSROOT}" _nova_sdk)
    if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "AppleClang"
            OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8
            OR NOT CMAKE_OSX_ARCHITECTURES STREQUAL "arm64"
            OR _nova_sdk MATCHES "simulator"
            OR "${CMAKE_OSX_SYSROOT}" MATCHES ";"
            OR NOT _nova_sdk MATCHES "(^|/)iphoneos([0-9.]*[.]sdk)?$")
        message(FATAL_ERROR "ios/Metal requires AppleClang, arm64 and the iPhoneOS device SDK")
    endif()
    if(DEFINED CMAKE_C_COMPILER_ID AND NOT "${CMAKE_C_COMPILER_ID}" STREQUAL ""
            AND NOT CMAKE_C_COMPILER_ID STREQUAL "AppleClang")
        message(FATAL_ERROR "ios/Metal requires matching AppleClang C compiler, got '${CMAKE_C_COMPILER_ID}'")
    endif()
    if(DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND NOT "${CMAKE_OSX_DEPLOYMENT_TARGET}" STREQUAL "")
        if(NOT CMAKE_OSX_DEPLOYMENT_TARGET MATCHES "^([1-9][0-9]*)\\.(0|[1-9][0-9]*)(\\.(0|[1-9][0-9]*))?$"
                OR CMAKE_OSX_DEPLOYMENT_TARGET VERSION_LESS "15.0")
            message(FATAL_ERROR
                "ADR-0031 requires iOS CMAKE_OSX_DEPLOYMENT_TARGET >= 15.0, got '${CMAKE_OSX_DEPLOYMENT_TARGET}'")
        endif()
    endif()
    set(_nova_platform ios)
    set(_nova_backends Metal)
    set(_nova_profiles release-2d-mobile)
    set(NOVA_TARGET_PLATFORM ios-arm64)
    set(NOVA_PLATFORM_TOOLCHAIN_FAMILY appleclang)
    set(NOVA_PLATFORM_CXX_FLAGS -fno-exceptions -fno-rtti -ffp-contract=off)
    set(NOVA_PLATFORM_LINKER_FLAGS -Wl,-dead_strip)
else()
    message(FATAL_ERROR "Unsupported Nova target toolchain: ${CMAKE_SYSTEM_NAME} / ${CMAKE_CXX_COMPILER_ID}")
endif()

function(_nova_check_toolchain_flag_isolation family)
    set(_flag_vars
        CMAKE_CXX_FLAGS CMAKE_CXX_FLAGS_DEBUG CMAKE_CXX_FLAGS_RELEASE
        CMAKE_CXX_FLAGS_RELWITHDEBINFO CMAKE_CXX_FLAGS_MINSIZEREL
        CMAKE_C_FLAGS CMAKE_C_FLAGS_DEBUG CMAKE_C_FLAGS_RELEASE
        CMAKE_C_FLAGS_RELWITHDEBINFO CMAKE_C_FLAGS_MINSIZEREL
        CMAKE_EXE_LINKER_FLAGS CMAKE_EXE_LINKER_FLAGS_DEBUG CMAKE_EXE_LINKER_FLAGS_RELEASE
        CMAKE_EXE_LINKER_FLAGS_RELWITHDEBINFO CMAKE_EXE_LINKER_FLAGS_MINSIZEREL
        CMAKE_SHARED_LINKER_FLAGS CMAKE_SHARED_LINKER_FLAGS_DEBUG CMAKE_SHARED_LINKER_FLAGS_RELEASE
        CMAKE_SHARED_LINKER_FLAGS_RELWITHDEBINFO CMAKE_SHARED_LINKER_FLAGS_MINSIZEREL
        CMAKE_MODULE_LINKER_FLAGS CMAKE_MODULE_LINKER_FLAGS_DEBUG CMAKE_MODULE_LINKER_FLAGS_RELEASE
        CMAKE_MODULE_LINKER_FLAGS_RELWITHDEBINFO CMAKE_MODULE_LINKER_FLAGS_MINSIZEREL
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
                message(FATAL_ERROR "Cross-toolchain flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for msvc")
            endif()
        else()
            if(_val MATCHES "${_msvc_re}")
                message(FATAL_ERROR "Cross-toolchain MSVC flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for ${family}")
            endif()
            if(NOT family STREQUAL "emscripten" AND _val MATCHES "${_emscripten_re}")
                message(FATAL_ERROR "Cross-toolchain Emscripten flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for ${family}")
            endif()
            if(NOT family STREQUAL "appleclang" AND _val MATCHES "${_apple_re}")
                message(FATAL_ERROR "Cross-toolchain Apple flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for ${family}")
            endif()
            if(family STREQUAL "appleclang" AND _val MATCHES "${_elf_ld_re}")
                message(FATAL_ERROR "Cross-toolchain ELF linker flag '${CMAKE_MATCH_2}' in ${_var} is forbidden for appleclang")
            endif()
        endif()
    endforeach()
endfunction()

_nova_check_toolchain_flag_isolation("${NOVA_PLATFORM_TOOLCHAIN_FAMILY}")

if(DEFINED CMAKE_BUILD_TYPE AND NOT "${CMAKE_BUILD_TYPE}" STREQUAL "")
    set(_nova_valid_build_types Debug Release RelWithDebInfo MinSizeRel)
    if("${CMAKE_BUILD_TYPE}" MATCHES ";" OR NOT CMAKE_BUILD_TYPE IN_LIST _nova_valid_build_types)
        message(FATAL_ERROR
            "Unsupported CMAKE_BUILD_TYPE='${CMAKE_BUILD_TYPE}'; expected Debug, Release, RelWithDebInfo, or MinSizeRel")
    endif()
endif()

if(DEFINED NOVA_DIAG_PROFILE_MODE)
    set(_nova_valid_diag_modes DEBUG DEVELOPMENT SHIPPING)
    if("${NOVA_DIAG_PROFILE_MODE}" MATCHES ";" OR NOT NOVA_DIAG_PROFILE_MODE IN_LIST _nova_valid_diag_modes)
        message(FATAL_ERROR
            "Unsupported NOVA_DIAG_PROFILE_MODE='${NOVA_DIAG_PROFILE_MODE}'; expected DEBUG, DEVELOPMENT, or SHIPPING")
    endif()
endif()

if(DEFINED NOVA_PROFILE)
    string(TOLOWER "${NOVA_PROFILE}" _nova_profile_lc)
    if(_nova_profile_lc MATCHES "^release-2d-minigame-")
        message(FATAL_ERROR "Retired NOVA_PROFILE='${NOVA_PROFILE}' is not supported (ADR-0020)")
    endif()
    if("${NOVA_PROFILE}" STREQUAL "" OR "${NOVA_PROFILE}" MATCHES ";" OR NOT NOVA_PROFILE IN_LIST _nova_profiles)
        message(FATAL_ERROR
            "Unsupported NOVA_PROFILE='${NOVA_PROFILE}' for ${_nova_platform}, expected ${_nova_profiles}")
    endif()
endif()

if(NOT _NOVA_PLATFORM_CONFIGURED)
    if(DEFINED NOVA_BACKEND_DEFINE OR DEFINED NOVA_RHI_TARGET)
        message(FATAL_ERROR
            "NOVA_BACKEND_DEFINE and NOVA_RHI_TARGET are derived by NovaPlatform.cmake and cannot be injected directly")
    endif()
endif()

# Preserve the legacy Web and NDK library-only configurations. An explicit
# graphics request always builds a real backend; Android has no default.
set(_nova_explicit OFF)
if(DEFINED NOVA_TARGET OR DEFINED NOVA_BACKEND)
    set(_nova_explicit ON)
endif()
option(NOVA_BUILD_RHI_BACKENDS "Build the selected hardware backend" ${_nova_explicit})
if(_nova_explicit OR NOVA_BUILD_RHI_BACKENDS OR NOVA_BUILD_SHELLS)
    set(NOVA_TARGET "${_nova_platform}" CACHE STRING "web, android, windows or ios")
    if(NOT NOVA_TARGET STREQUAL _nova_platform)
        message(FATAL_ERROR "NOVA_TARGET='${NOVA_TARGET}' conflicts with ${CMAKE_SYSTEM_NAME} (expected ${_nova_platform})")
    endif()
    if(_nova_platform STREQUAL "android")
        if(NOT DEFINED NOVA_BACKEND OR "${NOVA_BACKEND}" STREQUAL "")
            message(FATAL_ERROR "Android requires explicit NOVA_BACKEND=GLES3 or Vulkan")
        endif()
        if(NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
            message(FATAL_ERROR "Android graphics require arm64-v8a, got ${CMAKE_ANDROID_ARCH_ABI}")
        endif()
    endif()
    if(DEFINED NOVA_BACKEND)
        string(TOLOWER "${NOVA_BACKEND}" _nova_req_backend_lc)
        if(_nova_req_backend_lc IN_LIST _nova_retired_backends)
            message(FATAL_ERROR
                "Unsupported NOVA_BACKEND='${NOVA_BACKEND}' (retired/disallowed backend) for ${NOVA_TARGET}, expected ${_nova_backends}")
        endif()
    endif()
    set(NOVA_BACKEND "${_nova_backends}" CACHE STRING "Graphics backend (case-sensitive)")
    if(NOT NOVA_BACKEND IN_LIST _nova_backends)
        message(FATAL_ERROR "Unsupported NOVA_BACKEND='${NOVA_BACKEND}' for ${NOVA_TARGET}, expected ${_nova_backends}")
    endif()
    if(NOT NOVA_BUILD_RHI_BACKENDS)
        message(FATAL_ERROR "Requested ${NOVA_TARGET}/${NOVA_BACKEND} requires NOVA_BUILD_RHI_BACKENDS=ON")
    endif()
    string(TOLOWER "${NOVA_BACKEND}" _nova_backend_dir)
    string(TOUPPER "${NOVA_BACKEND}" _nova_backend_upper)
    set(NOVA_BACKEND_DEFINE "NOVA_BACKEND_${_nova_backend_upper}")
    set(NOVA_RHI_TARGET "nova_rhi_${_nova_backend_dir}")
    message(STATUS "Nova: ${NOVA_TARGET}/${NOVA_BACKEND} (${NOVA_TARGET_PLATFORM})")
else()
    unset(NOVA_BACKEND_DEFINE)
    unset(NOVA_RHI_TARGET)
endif()
set(_NOVA_PLATFORM_CONFIGURED TRUE)

function(nova_add_platform_module directory required_target)
    if(NOT NOVA_BUILD_RHI_BACKENDS OR NOT NOVA_TARGET OR NOT NOVA_BACKEND)
        message(FATAL_ERROR
            "nova_add_platform_module requires configured NOVA_TARGET/NOVA_BACKEND with NOVA_BUILD_RHI_BACKENDS=ON")
    endif()
    if("${directory}" STREQUAL "" OR "${directory}" MATCHES ";" OR IS_ABSOLUTE "${directory}"
            OR "${directory}" MATCHES "(^|[/\\\\])\\.\\.([/\\\\]|$)")
        message(FATAL_ERROR
            "nova_add_platform_module requires a clean relative path, got '${directory}'")
    endif()
    if(NOT "${required_target}" MATCHES "^[A-Za-z_][A-Za-z0-9_.-]*$")
        message(FATAL_ERROR
            "nova_add_platform_module requires a valid target name, got '${required_target}'")
    endif()
    if(TARGET ${required_target})
        message(FATAL_ERROR
            "Target ${required_target} is already registered before adding ${directory}")
    endif()
    if(NOT EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${directory}/CMakeLists.txt")
        message(FATAL_ERROR "${NOVA_TARGET}/${NOVA_BACKEND} requires ${directory}/CMakeLists.txt (${required_target})")
    endif()
    add_subdirectory("${directory}")
    if(NOT TARGET ${required_target})
        message(FATAL_ERROR "${directory} did not register ${required_target} for ${NOVA_TARGET}/${NOVA_BACKEND}")
    endif()
endfunction()
