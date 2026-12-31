# Opt-in MSVC SDK producer for the multi-object components. NovaRuntime
# already has a separate single-object rule and is packaged independently.
if(CMAKE_SCRIPT_MODE_FILE)
    # lib.exe records the spelling of each object path. The directory used
    # by CMake for sources outside the target can contain the checkout name.
    # Use stable relative paths within each target, preserving order and
    # multiplicity even when two source files share a basename.
    set(args)
    set(index 0)
    math(EXPR last "${CMAKE_ARGC} - 1")
    foreach(i RANGE 4 ${last})
        set(value "${CMAKE_ARGV${i}}")
        if(value MATCHES "^/OUT:(.+)$")
            set(dir "${CMAKE_MATCH_1}.objects")
            if(IS_ABSOLUTE "${dir}" OR DEFINED output_seen)
                message(FATAL_ERROR "Expected one relative archive output")
            endif()
            set(output_seen YES)
            file(MAKE_DIRECTORY "${dir}")
        elseif(DEFINED output_seen)
            if(NOT value MATCHES "\\.obj$")
                message(FATAL_ERROR "Expected an object file after /OUT, got ${value}")
            endif()
            math(EXPR index "${index} + 1")
            # The host's link map identifies the selected archive member
            # by basename (e.g. nova_coreclr:coreclr.cpp.obj).
            get_filename_component(member "${value}" NAME)
            file(MAKE_DIRECTORY "${dir}/${index}")
            set(copy "${dir}/${index}/${member}")
            file(COPY_FILE "${value}" "${copy}")
            set(value "${copy}")
        endif()
        list(APPEND args "${value}")
    endforeach()
    if(NOT index)
        message(FATAL_ERROR "Empty SDK archive")
    endif()
    execute_process(COMMAND ${args} COMMAND_ERROR_IS_FATAL ANY)
    return()
endif()

if(NOT PROJECT_IS_TOP_LEVEL OR NOT CMAKE_SYSTEM_NAME STREQUAL "Windows"
   OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC" OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"
   OR NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release"
   OR PROJECT_NAME STREQUAL "NovaRuntime")
    message(FATAL_ERROR "This component hook requires Windows MSVC x64, Ninja and Release")
endif()
get_filename_component(root "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" build)
file(TO_NATIVE_PATH "${root}" source)
string(APPEND CMAKE_CXX_COMPILE_OBJECT
    " /experimental:deterministic \"/pathmap:${build}\\<OBJECT>=.\\component.obj\""
    " \"/pathmap:${build}=.\\build\" \"/pathmap:${source}=.\\src\"")
set(CMAKE_CXX_CREATE_STATIC_LIBRARY
    "\"${CMAKE_COMMAND}\" -P \"${CMAKE_CURRENT_LIST_FILE}\" -- <CMAKE_AR> /nologo /experimental:deterministic <LINK_FLAGS> /OUT:<TARGET> <OBJECTS>")
