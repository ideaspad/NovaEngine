cmake_minimum_required(VERSION 3.23)
project(NovaHost LANGUAGES CXX)

if(NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "Configure NovaHost with -G Ninja -DCMAKE_BUILD_TYPE=Release")
endif()
if(NOVA_TARGET STREQUAL "windows")
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows" OR NOT MSVC OR
       NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
        message(FATAL_ERROR "The windows SDK requires a Windows x64 MSVC toolchain")
    endif()
    set(archive "nova_runtime.lib")
elseif(NOVA_TARGET STREQUAL "web")
    if(NOT CMAKE_SYSTEM_NAME STREQUAL "Emscripten" OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
        message(FATAL_ERROR "The web SDK requires an Emscripten wasm32 toolchain")
    endif()
    set(archive "libnova_runtime.a")
else()
    message(FATAL_ERROR "Set NOVA_TARGET to windows or web")
endif()

# Use the requested installation even when cross-compiling with a sysroot.
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
if(NOT IS_ABSOLUTE "${NovaRuntime_DIR}" OR NOT EXISTS "${NovaRuntime_DIR}/NovaRuntimeConfig.cmake")
    message(FATAL_ERROR "NovaRuntime_DIR must name the installed SDK package directory")
endif()
# Use the same path resolver as the installed package, including on Windows.
get_filename_component(expected_config "${NovaRuntime_DIR}" REALPATH)
get_filename_component(prefix "${expected_config}/../../.." ABSOLUTE)
find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED
    PATHS "${expected_config}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
get_filename_component(actual_config "${NovaRuntime_DIR}" REALPATH)
get_target_property(includes Nova::Runtime HEADER_DIRS)
get_target_property(library Nova::Runtime IMPORTED_LOCATION_RELEASE)
if(NOT actual_config STREQUAL expected_config OR NOT includes STREQUAL "${prefix}/include" OR
   NOT library STREQUAL "${prefix}/lib/${archive}")
    message(FATAL_ERROR "Nova::Runtime does not match the selected SDK installation")
endif()

set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/project")
    # The builder creates a private snapshot containing only declared files.
    file(GLOB_RECURSE units RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" LIST_DIRECTORIES FALSE
         "project/*.cpp" "project/*.cc" "project/*.cxx")
    add_executable(nova_host ${units})
    set_property(SOURCE ${units} APPEND PROPERTY INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/project")
else()
    add_executable(nova_host game.cpp)
endif()
target_compile_features(nova_host PRIVATE cxx_std_20)
target_link_libraries(nova_host PRIVATE Nova::Runtime)

set(public_headers nova/frame.hpp nova/runtime.hpp)
if(DEFINED NOVA_RESOURCES_PREFIX)
    set(location "${NOVA_RESOURCES_PREFIX}/lib/cmake/NovaResources")
    set(NovaResources_DIR "${location}")
    find_package(NovaResources 1.0.0 EXACT CONFIG REQUIRED COMPONENTS Resources
        PATHS "${location}" NO_DEFAULT_PATH NO_CMAKE_FIND_ROOT_PATH)
    get_target_property(resource_headers Nova::Resources HEADER_DIRS)
    get_target_property(resource_library Nova::Resources IMPORTED_LOCATION_RELEASE)
    get_target_property(stripped Nova::Resources NOVA_RESOURCES_SHIPPING_STRIP)
    string(REPLACE "nova_runtime" "nova_resources" resource_archive "${archive}")
    if(NOT resource_headers STREQUAL "${NOVA_RESOURCES_PREFIX}/include" OR
       NOT resource_library STREQUAL "${NOVA_RESOURCES_PREFIX}/lib/${resource_archive}" OR
       NOT stripped STREQUAL NOVA_RESOURCES_STRIP)
        message(FATAL_ERROR "Nova::Resources does not match the selected installation and profile")
    endif()
    target_link_libraries(nova_host PRIVATE Nova::Resources)
    list(APPEND public_headers nova/resources.hpp nova/resources_change.hpp)
endif()

# Each public header must compile as the first and only include in its own unit.
foreach(header IN LISTS public_headers)
    if(NOT EXISTS "${includes}/${header}" AND NOT EXISTS "${resource_headers}/${header}")
        message(FATAL_ERROR "Missing public header: ${header}")
    endif()
    string(MAKE_C_IDENTIFIER "${header}" name)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/include_${name}.cpp")
    file(WRITE "${source}" "#include <${header}>\n")
    target_sources(nova_host PRIVATE "${source}")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/runtime-inputs.txt"
    CONTENT "${includes}\n$<TARGET_FILE:Nova::Runtime>\n" NEWLINE_STYLE UNIX)

if(NOVA_TARGET STREQUAL "windows")
    # Ninja's /showIncludes parser depends on the installed compiler language.
    # Keep the compiler's own dependency report for each translation unit.
    get_target_property(units nova_host SOURCES)
    foreach(unit IN LISTS units)
        get_filename_component(filename "${unit}" NAME)
        if(unit MATCHES "^project/")
            string(SHA256 filename "${unit}")
        endif()
        set_property(SOURCE "${unit}" APPEND PROPERTY COMPILE_OPTIONS
            "/sourceDependencies" "${filename}.json")
    endforeach()
    target_compile_options(nova_host PRIVATE /W4 /WX /permissive- /utf-8)
    target_link_options(nova_host PRIVATE "/MAP:nova_host.map")
else()
    target_compile_options(nova_host PRIVATE -Wall -Wextra -Werror)
    target_link_options(nova_host PRIVATE "-Wl,-Map=nova_host.map" "-sENVIRONMENT=web,node" "-sEXIT_RUNTIME=1")
endif()
