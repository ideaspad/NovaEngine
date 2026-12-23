# MSVC writes localized include lines in the build console's encoding. CMake
# expects UTF-8 strings internally and re-encodes them when writing Ninja files.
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
    set(prefix "${prefix}" PARENT_SCOPE)
endfunction()

# One order-only dependency per build. Compare actual bytes, not a locale
# name or Ninja's nominal build-file encoding. Never change the user's console.
if(CMAKE_SCRIPT_MODE_FILE AND DEFINED NOVA_CHECK_MSVC_RULES)
    nova_msvc_read_prefix("${NOVA_CHECK_MSVC_DIR}" NONE)
    file(READ "${NOVA_CHECK_MSVC_RULES}" rules)
    string(FIND "\n${rules}\n" "\nmsvc_deps_prefix = ${prefix}\n" pos)
    if(pos EQUAL -1)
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
    foreach(target IN LISTS targets)
        get_property(kind TARGET "${target}" PROPERTY TYPE)
        if(kind MATCHES "^(STATIC_LIBRARY|SHARED_LIBRARY|MODULE_LIBRARY|OBJECT_LIBRARY|EXECUTABLE)$")
            add_dependencies("${target}" nova_check_msvc_includes)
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
    file(WRITE "${dir}/probe.cpp" "#include \"nova_deps_probe.h\"\n")
    # AUTO follows the input code page on Windows, but cl writes to the
    # output code page. In redirected jobs the two can differ. Preserve
    # valid UTF-8 verbatim, otherwise decode the local compiler output.
    foreach(encoding NONE AUTO OEM)
        nova_msvc_read_prefix("${dir}" "${encoding}")
        file(WRITE "${dir}/prefix.raw" "${prefix}")
        file(STRINGS "${dir}/prefix.raw" utf8 ENCODING UTF-8)
        if(utf8 STREQUAL prefix)
            break()
        endif()
    endforeach()
    if(NOT utf8 STREQUAL prefix)
        message(FATAL_ERROR "MSVC /showIncludes prefix is not decodable. "
                "Configure and build in one dedicated UTF-8 command prompt.")
    endif()
    if(prefix MATCHES "[^ -~]" AND NOT TARGET nova_check_msvc_includes)
        add_custom_target(nova_check_msvc_includes
            COMMAND "${CMAKE_COMMAND}" "-DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}"
                    "-DNOVA_CHECK_MSVC_DIR=${dir}"
                    "-DNOVA_CHECK_MSVC_RULES=${CMAKE_BINARY_DIR}/CMakeFiles/rules.ninja"
                    -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
            VERBATIM)
        # Standalone probes may temporarily replace CMAKE_SOURCE_DIR.
        cmake_language(DEFER DIRECTORY "${CMAKE_BINARY_DIR}" CALL nova_attach_msvc_check "${CMAKE_BINARY_DIR}")
    endif()
    if(prefix MATCHES "[^ -~]" OR NOT prefix STREQUAL CMAKE_CL_SHOWINCLUDES_PREFIX)
        # Ninja does not include msvc_deps_prefix in object command hashes.
        # Stamp corrected builds so trees containing incomplete .ninja_deps
        # rebuild once, without deleting or editing any Ninja state.
        string(SHA256 stamp "checked:${prefix}")
        string(SUBSTRING "${stamp}" 0 12 stamp)
        # Keep the C and C++ COMPILE_OPTIONS lists identical for the
        # per-configuration Foundation options manifest.
        add_compile_definitions("$<$<OR:$<COMPILE_LANG_AND_ID:C,MSVC>,$<COMPILE_LANG_AND_ID:CXX,MSVC>>:NOVA_MSVC_DEPS_${stamp}>")
        message(STATUS "Corrected Ninja MSVC include dependency prefix from compiler bytes")
    endif()
    set(CMAKE_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    set(CMAKE_CXX_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    if(CMAKE_C_COMPILER_ID STREQUAL "MSVC")
        set(CMAKE_C_CL_SHOWINCLUDES_PREFIX "${prefix}" PARENT_SCOPE)
    endif()
endfunction()

nova_detect_msvc_prefix()
