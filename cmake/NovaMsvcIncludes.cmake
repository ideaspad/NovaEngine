# MSVC writes localized include lines in the build console's encoding. CMake
# expects UTF-8 strings internally and re-encodes them when writing Ninja files.
set(_nova_utf8_prefix "NovaMSVC: ")

# When Ninja reads UTF-8 but cl writes e.g. CP936, even a correct prefix
# leaves the *paths* in the wrong encoding. Use CMake as a launcher only
# in this case. Keep the existing compiler/launcher argv and diagnostics.
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED NOVA_MSVC_DECODE)
    cmake_minimum_required(VERSION 3.22)
    # cmake -D... -D... -P <this file> -- [launcher...] cl ...
    math(EXPR last "${CMAKE_ARGC} - 1")
    set(command)
    foreach(i RANGE 6 ${last})
        string(REPLACE ";" "\\;" arg "${CMAKE_ARGV${i}}")
        list(APPEND command "${arg}")
    endforeach()
    execute_process(COMMAND ${command} ENCODING "${NOVA_MSVC_DECODE}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE output)
    file(READ "${NOVA_MSVC_PREFIX_FILE}" original)
    string(REPLACE "\n${original}" "\n${_nova_utf8_prefix}" decoded "\n${output}")
    string(SUBSTRING "${decoded}" 1 -1 decoded)
    if(NOT decoded STREQUAL "")
        message("${decoded}")
    endif()
    if(NOT status STREQUAL "0")
        message(FATAL_ERROR "MSVC command failed (${status})")
    endif()
    return()
endif()

function(nova_msvc_read_prefix dir encoding)
    execute_process(
        COMMAND "${CMAKE_CXX_COMPILER}" /nologo /showIncludes /Zs /TP probe.cpp
        WORKING_DIRECTORY "${dir}"
        RESULT_VARIABLE status OUTPUT_VARIABLE raw ERROR_VARIABLE raw ENCODING "${encoding}"
        TIMEOUT 30)
    string(REGEX MATCH "[^\r\n]*nova_deps_probe\\.h" line "${raw}")
    string(REGEX REPLACE "([A-Za-z]:[/\\\\]|\\.[/\\\\]|[/\\\\])[^\r\n]*nova_deps_probe\\.h$" "" prefix "${line}")
    if(NOT status STREQUAL "0" OR prefix STREQUAL line OR NOT prefix MATCHES "[ \t]$")
        message(FATAL_ERROR "Cannot determine MSVC /showIncludes prefix (${status}). "
                "Check ${dir} or supply CMAKE_CL_SHOWINCLUDES_PREFIX explicitly.")
    endif()
    string(REGEX MATCH "NovaEncoding=([^\r\n]+)" marker "${raw}")
    set(marker "${marker}" PARENT_SCOPE)
    set(prefix "${prefix}" PARENT_SCOPE)
endfunction()

# One order-only dependency per build. Compare actual bytes, not a locale
# name or Ninja's nominal build-file encoding. Never change the user's console.
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED NOVA_CHECK_MSVC_RULES)
    nova_msvc_read_prefix("${NOVA_CHECK_MSVC_DIR}" NONE)
    string(SHA256 signature "${prefix}|${marker}")
    if(NOVA_CHECK_MSVC_DECODE)
        set(prefix "${_nova_utf8_prefix}")
    endif()
    file(READ "${NOVA_CHECK_MSVC_RULES}" rules)
    string(FIND "\n${rules}\n" "\nmsvc_deps_prefix = ${prefix}\n" pos)
    if(pos EQUAL -1 OR NOT signature STREQUAL NOVA_CHECK_MSVC_SIGNATURE)
        message(FATAL_ERROR "MSVC /showIncludes bytes differ from Ninja rules. "
                "Reconfigure and build in the same console and code page "
                "(for example, use chcp 65001 in a new dedicated command prompt).")
    endif()
    return()
endif()

function(nova_attach_msvc_check dir)
    # SUBDIRECTORIES contains source paths. Repeating a source path with
    # another binary directory can silently resolve to the first target set.
    get_property(visited DIRECTORY "${dir}" PROPERTY NOVA_MSVC_VISITED)
    if(visited)
        # CMake exposes no list of binary paths for repeated source dirs.
        # Only in this case, check once before Ninja traverses the build graph.
        if(NOT TARGET nova_check_msvc_stamp)
            if(CMAKE_SUPPRESS_REGENERATION)
                message(FATAL_ERROR "Repeated subdirectories need Ninja regeneration for MSVC dependency checks. "
                        "Enable regeneration or supply an explicit CMAKE_CL_SHOWINCLUDES_PREFIX.")
            endif()
            set(stamp "${CMAKE_BINARY_DIR}/CMakeFiles/NovaMsvcCheck.stamp")
            if(NOT EXISTS "${stamp}")
                file(TOUCH "${stamp}")
            endif()
            add_custom_command(OUTPUT "${stamp}"
                COMMAND "${CMAKE_COMMAND}" -E touch "${stamp}"
                DEPENDS nova_check_msvc_includes VERBATIM)
            add_custom_target(nova_check_msvc_stamp DEPENDS "${stamp}")
            set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${stamp}")
        endif()
        return()
    endif()
    set_property(DIRECTORY "${dir}" PROPERTY NOVA_MSVC_VISITED TRUE)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    set_property(DIRECTORY "${CMAKE_BINARY_DIR}" APPEND PROPERTY NOVA_COMPILE_TARGETS ${targets})
    get_property(children DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(child IN LISTS children)
        nova_attach_msvc_check("${child}")
    endforeach()
    if(NOT dir STREQUAL CMAKE_BINARY_DIR OR TARGET nova_check_msvc_stamp)
        return()
    endif()
    get_property(targets DIRECTORY "${CMAKE_BINARY_DIR}" PROPERTY NOVA_COMPILE_TARGETS)
    get_property(wrapper DIRECTORY "${CMAKE_BINARY_DIR}" PROPERTY NOVA_MSVC_WRAPPER)
    get_property(stamp_define DIRECTORY "${CMAKE_BINARY_DIR}" PROPERTY NOVA_MSVC_STAMP_DEFINE)
    foreach(target IN LISTS targets)
        get_property(kind TARGET "${target}" PROPERTY TYPE)
        if(kind MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
            add_dependencies("${target}" nova_check_msvc_includes)
            # A deferred provider entry can run after add_subdirectory().
            # Its existing child targets did not inherit the directory options.
            if(stamp_define)
                target_compile_definitions("${target}" PRIVATE "${stamp_define}")
            endif()
            if(wrapper)
                foreach(lang CXX C)
                    if(CMAKE_${lang}_COMPILER_ID STREQUAL "MSVC")
                        get_property(before TARGET "${target}" PROPERTY ${lang}_COMPILER_LAUNCHER)
                        if(NOT CMAKE_CURRENT_FUNCTION_LIST_FILE IN_LIST before)
                            set_property(TARGET "${target}" PROPERTY ${lang}_COMPILER_LAUNCHER ${wrapper} ${before})
                        endif()
                    endif()
                endforeach()
            endif()
        endif()
    endforeach()
endfunction()

if(NOT CMAKE_HOST_WIN32 OR NOT CMAKE_GENERATOR MATCHES "^Ninja" OR
   NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC")
    return()
endif()

function(nova_detect_msvc_prefix)
    # project() can shadow command-line cache entries with its compiler-ID
    # result. Honor the explicit cache even if the normal variable differs.
    set(keys CMAKE_CL_SHOWINCLUDES_PREFIX CMAKE_CXX_CL_SHOWINCLUDES_PREFIX CMAKE_C_CL_SHOWINCLUDES_PREFIX)
    foreach(key IN LISTS keys)
        if(DEFINED CACHE{${key}})
            set(CMAKE_CL_SHOWINCLUDES_PREFIX "$CACHE{${key}}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    # Preserve toolchain/project overrides made after language detection.
    # Compare to CMake's recorded compiler values, not to any locale string.
    set(detected "")
    foreach(lang CXX C)
        set(config "${CMAKE_PLATFORM_INFO_DIR}/CMake${lang}Compiler.cmake")
        if(EXISTS "${config}")
            file(STRINGS "${config}" recorded REGEX "^set\\(CMAKE_${lang}_CL_SHOWINCLUDES_PREFIX " ENCODING UTF-8)
            if(recorded MATCHES "^set\\(CMAKE_${lang}_CL_SHOWINCLUDES_PREFIX \"([^\"]*)\"\\)$")
                list(APPEND detected "${CMAKE_MATCH_1}")
            endif()
        endif()
    endforeach()
    foreach(key IN LISTS keys)
        if(DEFINED ${key} AND NOT "${${key}}" STREQUAL "" AND NOT "${${key}}" IN_LIST detected)
            set(CMAKE_CL_SHOWINCLUDES_PREFIX "${${key}}" PARENT_SCOPE)
            return()
        endif()
    endforeach()

    set(dir "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/NovaShowIncludes")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/nova_deps_probe.h" "\n")
    # An English prefix and an ASCII probe directory cannot reveal cl's
    # output code page. A UTF-8 BOM keeps this probe independent of /source-charset.
    string(ASCII 239 187 191 bom)
    file(WRITE "${dir}/probe.cpp" "${bom}#pragma message(\"NovaEncoding=中é\")\n#include \"nova_deps_probe.h\"\n")
    # AUTO follows the input code page on Windows, but cl writes to the
    # output code page. In redirected jobs the two can differ. Preserve
    # valid UTF-8 verbatim, otherwise decode the local compiler output.
    execute_process(COMMAND "${CMAKE_MAKE_PROGRAM}" -t wincodepage
                    OUTPUT_VARIABLE ninja_page ERROR_QUIET TIMEOUT 10)
    foreach(candidate NONE OEM AUTO ANSI)
        nova_msvc_read_prefix("${dir}" "${candidate}")
        if(candidate STREQUAL "NONE")
            string(SHA256 signature "${prefix}|${marker}")
            if(ninja_page MATCHES "UTF-8" AND NOT marker STREQUAL "NovaEncoding=中é")
                continue()
            endif()
        endif()
        file(WRITE "${dir}/prefix.raw" "${prefix}")
        file(STRINGS "${dir}/prefix.raw" utf8 ENCODING UTF-8)
        if(utf8 STREQUAL prefix AND (NOT ninja_page MATCHES "UTF-8" OR marker MATCHES "^NovaEncoding=(中|[?])(é|[?])$"))
            set(encoding "${candidate}")
            break()
        endif()
        unset(utf8)
    endforeach()
    if(NOT utf8 STREQUAL prefix)
        message(FATAL_ERROR "MSVC /showIncludes prefix is not decodable. "
                "Configure and build in one dedicated UTF-8 command prompt.")
    endif()
    set(decode OFF)
    if(ninja_page MATCHES "UTF-8" AND NOT encoding STREQUAL "NONE")
        set(decode ON)
        set(wrapper "${CMAKE_COMMAND}" "-DNOVA_MSVC_DECODE=${encoding}"
            "-DNOVA_MSVC_PREFIX_FILE=${dir}/prefix.raw" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}" --)
        set_property(DIRECTORY "${CMAKE_BINARY_DIR}" PROPERTY NOVA_MSVC_WRAPPER ${wrapper})
        foreach(lang CXX C)
            if(CMAKE_${lang}_COMPILER_ID STREQUAL "MSVC")
                set(CMAKE_${lang}_COMPILER_LAUNCHER ${wrapper} ${CMAKE_${lang}_COMPILER_LAUNCHER} PARENT_SCOPE)
            endif()
        endforeach()
        set(prefix "${_nova_utf8_prefix}")
    endif()
    if((decode OR prefix MATCHES "[^ -~]") AND NOT TARGET nova_check_msvc_includes)
        add_custom_target(nova_check_msvc_includes
            COMMAND "${CMAKE_COMMAND}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                    "-DNOVA_CHECK_MSVC_DIR=${dir}"
                    "-DNOVA_CHECK_MSVC_DECODE=${decode}" "-DNOVA_CHECK_MSVC_SIGNATURE=${signature}"
                    "-DNOVA_CHECK_MSVC_RULES=${CMAKE_BINARY_DIR}/CMakeFiles/rules.ninja"
                    -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            VERBATIM)
        # Standalone probes may temporarily replace CMAKE_SOURCE_DIR.
        cmake_language(DEFER DIRECTORY "${CMAKE_BINARY_DIR}" CALL nova_attach_msvc_check "${CMAKE_BINARY_DIR}")
    endif()
    if(decode OR prefix MATCHES "[^ -~]" OR NOT prefix STREQUAL CMAKE_CL_SHOWINCLUDES_PREFIX)
        # Ninja does not include msvc_deps_prefix in object command hashes.
        # Stamp corrected builds so trees containing incomplete .ninja_deps
        # rebuild once, without deleting or editing any Ninja state.
        string(SHA256 stamp "checked:${prefix}")
        string(SUBSTRING "${stamp}" 0 12 stamp)
        # Keep the C and C++ COMPILE_OPTIONS lists identical for the
        # per-configuration Foundation options manifest.
        set(definition "$<$<OR:$<COMPILE_LANG_AND_ID:C,MSVC>,$<COMPILE_LANG_AND_ID:CXX,MSVC>>:NOVA_MSVC_DEPS_${stamp}>")
        add_compile_definitions("${definition}")
        if(DEFINED _nova_msvc_module)
            set_property(DIRECTORY "${CMAKE_BINARY_DIR}" PROPERTY NOVA_MSVC_STAMP_DEFINE "${definition}")
        endif()
        message(STATUS "Corrected Ninja MSVC include dependency prefix from compiler bytes")
    endif()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        set(CMAKE_C_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    endif()
endfunction()

nova_detect_msvc_prefix()
unset(_nova_utf8_prefix)
