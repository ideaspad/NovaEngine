cmake_minimum_required(VERSION 3.23)
project(MultipleTypes LANGUAGES CXX)

find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_package(NovaMetadata 1.0.0 EXACT CONFIG REQUIRED COMPONENTS Generator)
if(TARGET Nova::Runtime OR TARGET Nova::Services)
    message(FATAL_ERROR "This project needs only registration and type information")
endif()

set(data "${CMAKE_CURRENT_SOURCE_DIR}")
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
    "${NovaMetadata_GENERATOR}" "${NovaMetadata_REGISTRATION}"
    "${data}/project.json" "${data}/history.json" "${data}/references.json")
string(TOLOWER "${CMAKE_SYSTEM_NAME}" platform)
if(EMSCRIPTEN)
    set(platform "web")
endif()
execute_process(COMMAND "${Python3_EXECUTABLE}" -I -S -B "${NovaMetadata_GENERATOR}"
    --registration "${NovaMetadata_REGISTRATION}" --platform "${platform}"
    --project "${data}/project.json" --history "${data}/history.json"
    --references "${data}/references.json" --out "${generated}"
    COMMAND_ECHO STDOUT COMMAND_ERROR_IS_FATAL ANY)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()

function(configure_consumer target)
    target_link_libraries(${target} PRIVATE Nova::Metadata Nova::Modules)
    target_include_directories(${target} PRIVATE "${generated}/include")
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX /permissive- /GR- /EHs-c- /fp:precise /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Werror -fno-exceptions -fno-rtti -fno-fast-math)
    endif()
endfunction()

# Only the final target owns registry.cpp. Putting one in each archive lets
# the linker satisfy SelectedTypes with the first archive, hiding later types.
set(game "${generated}/game")
set(tool "${generated}/tool")
add_library(glow STATIC halo_impl.cpp "${game}/halo.cpp")
target_compile_definitions(glow PRIVATE NOVA_HALO_BUILD_DEVELOPMENT=0)
add_library(marks STATIC badge.cpp "${game}/badge.cpp")
foreach(provider IN ITEMS glow marks)
    configure_consumer(${provider})
    target_include_directories(${provider} PRIVATE "${game}")
endforeach()

add_executable(multiple_tool tool.cpp "${tool}/registry.cpp" "${tool}/halo.cpp" "${tool}/badge.cpp")
target_include_directories(multiple_tool PRIVATE "${tool}")
add_executable(glow_first game.cpp "${game}/registry.cpp")
add_executable(marks_first game.cpp "${game}/registry.cpp")
target_link_libraries(glow_first PRIVATE glow marks)
target_link_libraries(marks_first PRIVATE marks glow)
enable_testing()
foreach(target IN ITEMS multiple_tool glow_first marks_first)
    configure_consumer(${target})
    if(MSVC)
        target_link_options(${target} PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    endif()
    add_test(NAME ${target} COMMAND ${target})
endforeach()
