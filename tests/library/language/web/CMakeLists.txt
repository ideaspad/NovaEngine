cmake_minimum_required(VERSION 3.23)
project(NovaWebLanguageTest LANGUAGES CXX)

if(NOT EMSCRIPTEN OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "This consumer requires a wasm32 Emscripten toolchain")
endif()
find_package(NovaLanguage 1.0.0 EXACT CONFIG REQUIRED)

set(NOVA_GAME "${CMAKE_CURRENT_SOURCE_DIR}/../coreclr/Game.cs" CACHE FILEPATH "Shared managed game")
set(NOVA_V04 "${CMAKE_CURRENT_SOURCE_DIR}/../../embed/contract" CACHE PATH "V04 header directory")
set(app "${CMAKE_CURRENT_BINARY_DIR}/app")
foreach(input IN ITEMS Browser.cs Browser.csproj wwwroot/main.js wwwroot/index.html)
    configure_file("${input}" "${app}/${input}" COPYONLY)
endforeach()
configure_file("${NOVA_GAME}" "${app}/Game.cs" COPYONLY)
foreach(header IN ITEMS vectors.h v04.h)
    configure_file("${NOVA_V04}/${header}" "${CMAKE_CURRENT_BINARY_DIR}/fixtures/${header}" COPYONLY)
endforeach()

add_library(nova_web_bridge STATIC web_host.cpp)
target_link_libraries(nova_web_bridge PRIVATE Nova::Language)
target_include_directories(nova_web_bridge PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/fixtures")
target_compile_features(nova_web_bridge PRIVATE cxx_std_20)
target_compile_options(nova_web_bridge PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti)
set_target_properties(nova_web_bridge PROPERTIES PREFIX "" CXX_EXTENSIONS OFF)

# Stage only the selected SDK binaries and managed sources. The app can now
# be moved away from both the provider and the original CMake project.
add_custom_target(stage_web ALL
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${app}/sdk"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:nova_web_bridge>" "$<TARGET_FILE:Nova::Language>"
            "$<TARGET_FILE:Nova::Runtime>" "$<TARGET_FILE:Nova::Halo>"
            ${NovaLanguage_CSHARP_SOURCES} "${NovaLanguage_MANIFEST}" "${app}/sdk"
    DEPENDS nova_web_bridge VERBATIM)
