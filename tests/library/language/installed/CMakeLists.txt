cmake_minimum_required(VERSION 3.23)
project(InstalledLanguage LANGUAGES CXX)

set(CMAKE_DISABLE_FIND_PACKAGE_NovaHalo ON)
find_package(NovaLanguage CONFIG REQUIRED)
if(NovaLanguage_HAS_HALO OR TARGET Nova::Halo)
    message(FATAL_ERROR "Unexpected sample module")
endif()

add_library(installed_host SHARED host.cpp)
target_link_libraries(installed_host PRIVATE Nova::Language)
target_compile_options(installed_host PRIVATE /W4 /WX /permissive- /utf-8)
target_link_options(installed_host PRIVATE /EXPORT:NovaLangBind)

# Hand the exact managed source list resolved by find_package to the .NET build.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/sources.txt"
    "${NovaLanguage_BUILD_ID}\n")
foreach(source IN LISTS NovaLanguage_CSHARP_SOURCES NovaLanguage_GAME_SOURCES)
    file(APPEND "${CMAKE_CURRENT_BINARY_DIR}/sources.txt" "${source}\n")
endforeach()
