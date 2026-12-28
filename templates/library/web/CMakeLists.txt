cmake_minimum_required(VERSION 3.24)
project(NovaWebHost LANGUAGES CXX)

if(NOT EMSCRIPTEN OR NOT CMAKE_SIZEOF_VOID_P EQUAL 4)
    message(FATAL_ERROR "Nova Web requires wasm32 Emscripten")
endif()
option(NOVA_LIBRARY_MANAGED "Build the browser-wasm adapter" OFF)
option(NOVA_LIBRARY_DEVELOPMENT "Use the development graphics SDK" OFF)
string(LENGTH "${NOVA_LIBRARY_BUILD_ID}" id_length)
if(NOT id_length EQUAL 64 OR NOT NOVA_LIBRARY_BUILD_ID MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "Expected a lowercase application BuildId")
endif()
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
set(NOVA_WORLD_UPDATES OFF)
set(NOVA_GRAPHICS_TESTS OFF)
set(NOVA_GRAPHICS_TRACE OFF)
if(NOVA_LIBRARY_DEVELOPMENT)
    set(NOVA_PROFILE dev)
    set(NOVA_SHIPPING OFF)
else()
    set(NOVA_PROFILE ship)
    set(NOVA_SHIPPING ON)
endif()

# Resolve these exact prefix locations before any transitive package lookup.
set(NovaRuntime_DIR "${NOVA_LIBRARY_SDK}/runtime/lib/cmake/NovaRuntime")
set(NovaHalo_DIR "${NOVA_LIBRARY_SDK}/ship/lib/cmake/NovaHalo")
set(NovaLanguage_DIR "${NOVA_LIBRARY_SDK}/language/lib/cmake/NovaLanguage")
set(NovaWorld_DIR "${NOVA_LIBRARY_SDK}/world/lib/cmake/NovaWorld")
set(resources_prefix "${NOVA_LIBRARY_SDK}/resources")
if(NOVA_SHIPPING)
    string(APPEND resources_prefix "/ship")
endif()
set(NovaResources_DIR "${resources_prefix}/lib/cmake/NovaResources")
set(NovaGraphics_DIR "${NOVA_LIBRARY_SDK}/graphics/${NOVA_PROFILE}/lib/cmake/NovaGraphics")
foreach(package IN ITEMS NovaRuntime NovaHalo NovaLanguage NovaWorld NovaResources NovaGraphics)
    if(NOT EXISTS "${${package}_DIR}/${package}Config.cmake")
        message(FATAL_ERROR "Missing ${${package}_DIR}/${package}Config.cmake")
    endif()
endforeach()
find_package(NovaLanguage 1.0.0 EXACT CONFIG REQUIRED NO_DEFAULT_PATH)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED NO_DEFAULT_PATH)
# Pre-split SDKs do not declare a strip setting. Only development can use them.
get_property(has_strip TARGET Nova::Resources PROPERTY NOVA_RESOURCES_SHIPPING_STRIP SET)
if(NOVA_SHIPPING OR has_strip)
    get_target_property(stripped Nova::Resources NOVA_RESOURCES_SHIPPING_STRIP)
    if(NOT "${stripped}" STREQUAL "${NOVA_SHIPPING}")
        message(FATAL_ERROR "Expected a matching resources SDK for NOVA_SHIPPING=${NOVA_SHIPPING}")
    endif()
endif()
if(NOT NovaGraphics_BACKEND STREQUAL "webgl2" OR NovaGraphics_TESTS OR NovaGraphics_TRACE OR
   NOT NovaGraphics_SHIPPING STREQUAL NOVA_SHIPPING)
    message(FATAL_ERROR "Expected a matching WebGL2 SDK without fault or trace support")
endif()

set(packages "${NovaLanguage_BUILD_ID}\n")
foreach(name IN ITEMS Graphics Language Halo WorldResources World Resources Runtime)
    list(APPEND archives "$<TARGET_FILE:Nova::${name}>")
    string(APPEND packages "$<TARGET_FILE:Nova::${name}>\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/packages.txt" CONTENT "${packages}")

set(common host.cpp ../project/project.cpp ../shared/application.cpp ../shared/content.cpp ../shared/frame.cpp)
set(site "${CMAKE_CURRENT_BINARY_DIR}/site")
foreach(name IN ITEMS index.html main.js)
    configure_file("${name}" "${site}/${name}" COPYONLY)
endforeach()

if(NOVA_LIBRARY_MANAGED)
    set(target nova_web_bridge)
    add_library(${target} STATIC ${common} ../managed/opacity.cpp)
    set_target_properties(${target} PROPERTIES PREFIX "")
    configure_file(../managed/bootstrap.js "${site}/bootstrap.js" @ONLY)

    # The .NET linker consumes only the selected installed archives and this adapter.
    set(app "${CMAKE_CURRENT_BINARY_DIR}/app")
    get_target_property(flags Nova::Graphics INTERFACE_LINK_OPTIONS)
    string(JOIN " " WEBGL_FLAGS ${flags})
    configure_file(../managed/NovaBrowser.csproj "${app}/NovaBrowser.csproj" @ONLY)
    configure_file(../managed/Browser.cs "${app}/Browser.cs" COPYONLY)
    configure_file(../project/Game.cs "${app}/Game.cs" COPYONLY)
    add_custom_target(stage ALL
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${app}/sdk"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:${target}>" ${archives}
                ${NovaLanguage_CSHARP_SOURCES}
                "${NovaLanguage_MANIFEST}" "${app}/sdk"
        DEPENDS ${target} VERBATIM)
else()
    set(target nova)
    add_executable(${target} ${common} ../project/native.cpp)
    configure_file(native.js "${site}/bootstrap.js" @ONLY)
    set_target_properties(${target} PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${site}" SUFFIX ".js")
    target_link_options(${target} PRIVATE --no-entry -sMODULARIZE=1 -sEXPORT_ES6=1 -sEXPORT_NAME=Nova
        -sENVIRONMENT=web -sEXPORTED_RUNTIME_METHODS=FS -sFORCE_FILESYSTEM=1 -sALLOW_MEMORY_GROWTH=1
        -sEXPORTED_FUNCTIONS=_NovaWebStart,_NovaWebState,_NovaWebInput,_NovaWebTick,_NovaWebStop
        -Wl,-Map=nova.map)
endif()

target_include_directories(${target} PRIVATE ../shared ../project ../generated)
target_link_libraries(${target} PRIVATE Nova::Graphics Nova::Language)
target_compile_features(${target} PRIVATE cxx_std_20)
target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-rtti -fno-exceptions)
target_compile_definitions(${target} PRIVATE
    NOVA_LIBRARY_MANAGED=$<BOOL:${NOVA_LIBRARY_MANAGED}>
    NOVA_LIBRARY_DEVELOPMENT=$<BOOL:${NOVA_LIBRARY_DEVELOPMENT}>
    NOVA_LIBRARY_BUILD_ID="${NOVA_LIBRARY_BUILD_ID}")
