# Run after user hooks and toolchains but before language detection. Windows
# CMake can abort in the Ninja compiler search when the current directory
# contains e.g. "重定位 SDK". find_package() cannot intercept that search.
if(NOT CMAKE_HOST_WIN32 OR NOT CMAKE_GENERATOR MATCHES "^Ninja")
    return()
endif()

# These standalone producers share this pre-project entry. Check the real
# compiler after project() without replacing user hooks or toolchain choices.
# The same file can be read again as a top-level include during discovery.
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR AND NOT DEFINED _nova_msvc_module)
    set(_nova_msvc_module "${CMAKE_CURRENT_LIST_DIR}/../NovaMsvcIncludes.cmake")
    cmake_language(DEFER CALL include "${_nova_msvc_module}")
endif()

function(_nova_windows_compiler)
    if(CMAKE_CXX_COMPILER)
        # A command can be a list containing a driver and mandatory options.
        list(GET CMAKE_CXX_COMPILER 0 compiler)
        if(IS_ABSOLUTE "${compiler}" AND (IS_DIRECTORY "${compiler}" OR NOT EXISTS "${compiler}"))
            message(FATAL_ERROR "Invalid CMAKE_CXX_COMPILER: ${compiler}")
        endif()
        # A subsequent -DCMAKE_CXX_FLAGS replaces the user's cache entry.
        # Keep the driver's mandatory arguments without rewriting that entry.
        if(DEFINED _NOVA_REQUIRED_CXX_OPTIONS)
            string(FIND " ${CMAKE_CXX_FLAGS} " " ${_NOVA_REQUIRED_CXX_OPTIONS} " present)
            if(present EQUAL -1)
                set(CMAKE_CXX_FLAGS "${_NOVA_REQUIRED_CXX_OPTIONS} ${CMAKE_CXX_FLAGS}" PARENT_SCOPE)
            endif()
        endif()
        return()
    endif()
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows")
        return()
    endif()

    if(NOT "$ENV{CXX}" STREQUAL "")
        # PROGRAM can reject quoted Windows paths containing backslashes.
        string(REPLACE "\\" "/" command "$ENV{CXX}")
        get_filename_component(compiler "${command}" PROGRAM PROGRAM_ARGS args)
        if(NOT compiler OR NOT EXISTS "${compiler}" OR IS_DIRECTORY "${compiler}")
            message(FATAL_ERROR "Could not find the C++ compiler selected by CXX: $ENV{CXX}")
        endif()
        if(args)
            # Preserve original argument spelling. CMake 3.23 overwrites
            # ARG1 during detection. Later versions interpolate ARG1 into
            # CMakeCXXCompiler.cmake without escaping quotes or backslashes.
            string(LENGTH "${command}" length)
            string(LENGTH "${args}" tail)
            math(EXPR offset "${length} - ${tail}")
            string(SUBSTRING "$ENV{CXX}" ${offset} -1 args)
            if(CMAKE_VERSION VERSION_LESS 3.24 OR args MATCHES [=[["\\]]=])
                string(STRIP "${args}" args)
                set(_NOVA_REQUIRED_CXX_OPTIONS "${args}" CACHE INTERNAL "Mandatory CXX arguments")
                if(DEFINED CMAKE_CXX_FLAGS)
                    set(CMAKE_CXX_FLAGS "${args} ${CMAKE_CXX_FLAGS}" PARENT_SCOPE)
                else()
                    set(CMAKE_CXX_FLAGS_INIT "${args} ${CMAKE_CXX_FLAGS_INIT}" PARENT_SCOPE)
                endif()
            else()
                set(CMAKE_CXX_COMPILER_ARG1 "${args}" CACHE STRING "Arguments to CXX compiler")
            endif()
        endif()
    else()
        # Match native Windows Ninja's PATH order without its system search.
        set(compiler NOTFOUND)
        find_program(compiler NAMES c++ g++ cl bcc icx clang++ NAMES_PER_DIR
                     PATHS ENV PATH NO_DEFAULT_PATH NO_CACHE REQUIRED)
    endif()
    set(CMAKE_CXX_COMPILER "${compiler}" CACHE FILEPATH "CXX compiler")
endfunction()

if(CMAKE_CXX_COMPILER OR CMAKE_SYSTEM_LOADED)
    _nova_windows_compiler()
elseif(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    list(APPEND CMAKE_PROJECT_TOP_LEVEL_INCLUDES "${CMAKE_CURRENT_LIST_FILE}")
else()
    # 3.23 writes CMAKE_SYSTEM_LOADED after sourcing the toolchain, but
    # does not yet support top-level includes. Observe that transition.
    macro(_nova_system_loaded variable access value file stack)
        if("${access}" STREQUAL "MODIFIED_ACCESS" AND "${value}")
            _nova_windows_compiler()
        endif()
    endmacro()
    variable_watch(CMAKE_SYSTEM_LOADED _nova_system_loaded)
endif()
