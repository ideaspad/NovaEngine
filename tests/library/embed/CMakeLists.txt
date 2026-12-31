cmake_minimum_required(VERSION 3.23)
project(NovaEmbed LANGUAGES CXX)

set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
find_package(NovaRuntime CONFIG REQUIRED)

set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_CXX_EXTENSIONS OFF)

add_executable(nova_embed main.cpp)
target_compile_features(nova_embed PRIVATE cxx_std_20)
target_link_libraries(nova_embed PRIVATE Nova::Runtime)
if(MSVC)
    target_compile_options(nova_embed PRIVATE /W4 /WX /permissive-)
    if(NOVA_EMBED_COMPILER_INPUTS)
        # Restrict dependency records to this target, excluding build-time compiler probes.
        target_compile_options(nova_embed PRIVATE /sourceDependencies "${NOVA_EMBED_COMPILER_INPUTS}")
    endif()
    target_link_options(nova_embed PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/nova_embed-$<CONFIG>.map")
else()
    target_compile_options(nova_embed PRIVATE -Wall -Wextra -Werror)
endif()

# A separate translation unit for each installed public header. Never include a source tree.
file(GLOB_RECURSE headers RELATIVE "${NovaRuntime_INCLUDE_DIR}" CONFIGURE_DEPENDS
    "${NovaRuntime_INCLUDE_DIR}/nova/*.hpp" "${NovaRuntime_INCLUDE_DIR}/nova/*.h")
if(NOT "nova/runtime.hpp" IN_LIST headers)
    message(FATAL_ERROR "Nova::Runtime is missing its public header")
endif()
foreach(header IN LISTS headers)
    string(MAKE_C_IDENTIFIER "${header}" filename)
    set(source "${CMAKE_CURRENT_BINARY_DIR}/include_${filename}.cpp")
    file(WRITE "${source}" "#include <${header}>\n")
    target_sources(nova_embed PRIVATE "${source}")
endforeach()

enable_testing()
add_test(NAME nova_embed COMMAND nova_embed)
