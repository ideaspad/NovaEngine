cmake_minimum_required(VERSION 3.23)
project(HaloAuthoring LANGUAGES CXX)

option(AUTHORING_DEVELOPMENT "Also generate the inspection description" OFF)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_package(NovaMetadata 1.0.0 EXACT CONFIG REQUIRED COMPONENTS Generator)
if(TARGET Nova::Runtime OR TARGET Nova::Services)
    message(FATAL_ERROR "An authoring consumer must not require Runtime services")
endif()

set(output "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(data "${CMAKE_CURRENT_SOURCE_DIR}")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${NovaMetadata_GENERATOR}" "${NovaMetadata_REGISTRATION}"
    "${data}/halo.json" "${data}/history.json" "${data}/references.json")
set(profile)
if(AUTHORING_DEVELOPMENT)
    set(profile --development)
endif()
string(TOLOWER "${CMAKE_SYSTEM_NAME}" platform)
if(EMSCRIPTEN)
    set(platform "web")
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" -I -S -B "${NovaMetadata_GENERATOR}"
    --registration "${NovaMetadata_REGISTRATION}" --platform "${platform}"
    --project "${data}/halo.json" --history "${data}/history.json"
    --references "${data}/references.json" --out "${output}" ${profile}
    COMMAND_ECHO STDOUT COMMAND_ERROR_IS_FATAL ANY)
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/resolved.txt"
    "${NovaMetadata_INCLUDE_DIR}\n${NovaModules_INCLUDE_DIR}\n"
    "${NovaMetadata_GENERATOR}\n${NovaMetadata_REGISTRATION}\n")

add_executable(halo_authoring tool.cpp "${output}/tool/halo.cpp" "${output}/tool/registry.cpp")
target_link_libraries(halo_authoring PRIVATE Nova::Metadata Nova::Modules)
target_include_directories(halo_authoring PRIVATE "${output}/include" "${output}/tool")
set_target_properties(halo_authoring PROPERTIES CXX_EXTENSIONS OFF
    DISABLE_PRECOMPILE_HEADERS ON UNITY_BUILD OFF)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    target_compile_options(halo_authoring PRIVATE /W4 /WX /permissive- /GR- /EHs-c- /fp:precise /utf-8)
    target_link_options(halo_authoring PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/halo_authoring.map")
else()
    target_compile_options(halo_authoring PRIVATE -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fno-fast-math)
endif()

enable_testing()
add_test(NAME halo_authoring COMMAND halo_authoring)
