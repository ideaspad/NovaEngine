cmake_minimum_required(VERSION 3.24)
project(NovaWindowsHost LANGUAGES CXX)

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows" OR NOT MSVC OR
   NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "Use the x64 MSVC developer environment and a Release SDK")
endif()
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
option(NOVA_LIBRARY_MANAGED "Build the installed CoreCLR host" OFF)
option(NOVA_LIBRARY_DEVELOPMENT "Use development graphics and content" OFF)
set(NOVA_SHIPPING ON)
if(NOVA_LIBRARY_DEVELOPMENT)
    set(NOVA_SHIPPING OFF)
endif()
set(NOVA_WORLD_UPDATES OFF)
set(NOVA_GRAPHICS_TRACE OFF)
set(NOVA_GRAPHICS_TESTS OFF)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
if(NOT NovaGraphics_BACKEND STREQUAL "d3d12" OR NovaGraphics_TRACE OR NovaGraphics_TESTS OR
   NOT "${NovaGraphics_SHIPPING}" STREQUAL "${NOVA_SHIPPING}")
    message(FATAL_ERROR "Expected the requested D3D12 SDK without test or trace extensions")
endif()

add_executable(NovaGame main.cpp window.cpp ../shared/application.cpp ../shared/content.cpp
    ../shared/frame.cpp ../project/project.cpp)
set_target_properties(NovaGame PROPERTIES CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_include_directories(NovaGame PRIVATE . ../shared ../project ../generated)
target_compile_features(NovaGame PRIVATE cxx_std_20)
target_compile_options(NovaGame PRIVATE /W4 /WX /utf-8 /permissive- /GR- /EHs-c- /Zc:__cplusplus)
target_compile_definitions(NovaGame PRIVATE _HAS_EXCEPTIONS=0
    NOVA_LIBRARY_BUILD_ID="${NOVA_LIBRARY_BUILD_ID}"
    NOVA_LIBRARY_MANAGED=$<BOOL:${NOVA_LIBRARY_MANAGED}>
    NOVA_LIBRARY_DEVELOPMENT=$<BOOL:${NOVA_LIBRARY_DEVELOPMENT}>)
target_link_libraries(NovaGame PRIVATE Nova::Graphics user32 psapi)
target_link_options(NovaGame PRIVATE /MAP:NovaGame.map)
set(archives Graphics WorldResources World Resources Runtime Halo Language)
if(NOVA_LIBRARY_MANAGED)
    find_package(NovaCoreClr 1.0.0 EXACT CONFIG REQUIRED)
    target_include_directories(NovaGame PRIVATE ../coreclr "${CMAKE_CURRENT_BINARY_DIR}")
    target_sources(NovaGame PRIVATE ../coreclr/coreclr_launcher.cpp)
    target_link_libraries(NovaGame PRIVATE Nova::CoreClr bcrypt)
    list(APPEND archives CoreClr)
else()
    find_package(NovaLanguage 1.0.0 EXACT CONFIG REQUIRED)
    target_sources(NovaGame PRIVATE ../project/native.cpp)
    target_link_libraries(NovaGame PRIVATE Nova::Language)
endif()

# Resolve the imported files used by the linker. The builder compares all paths
# against the chosen SDK before compiling the consumer.
set(resolved "${NovaLanguage_BUILD_ID}\n")
foreach(name IN LISTS archives)
    string(APPEND resolved "$<TARGET_FILE:Nova::${name}>\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/packages.txt" CONTENT "${resolved}")
