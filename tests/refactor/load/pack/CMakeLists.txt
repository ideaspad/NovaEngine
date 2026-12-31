cmake_minimum_required(VERSION 3.24)
project(NovaFixture LANGUAGES CXX)

if(NOT (WIN32 AND MSVC AND MSVC_CXX_ARCHITECTURE_ID STREQUAL "x64" AND CMAKE_BUILD_TYPE STREQUAL "Release"))
    message(FATAL_ERROR "NovaFixture requires Windows x64 MSVC and Release")
endif()
if(NOVA_SHIPPING OR NOVA_GRAPHICS_TRACE OR NOVA_GRAPHICS_TESTS OR NOVA_WORLD_UPDATES)
    message(FATAL_ERROR "Use the development graphics SDK without trace, tests or World updates")
endif()
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/preview_bridge.cpp")
    message(FATAL_ERROR "The fixed application cannot include the preview control bridge")
endif()
set(NOVA_SHIPPING OFF)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
find_package(NovaCoreClr 1.0.0 EXACT CONFIG REQUIRED)
if(NovaGraphics_SHIPPING OR NovaGraphics_TESTS OR NovaGraphics_TRACE OR
   NOT NovaGraphics_BACKEND STREQUAL "d3d12" OR NovaLanguage_HAS_HALO)
    message(FATAL_ERROR "Unexpected graphics or language configuration")
endif()

string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")
add_executable(NovaFixture native_main.cpp preview_surface.cpp hidden_window.cpp
    ../coreclr/coreclr_launcher.cpp ../project/project.cpp)
set_target_properties(NovaFixture PROPERTIES CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_compile_features(NovaFixture PRIVATE cxx_std_20)
target_compile_options(NovaFixture PRIVATE /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /Zc:__cplusplus /fp:precise)
target_compile_definitions(NovaFixture PRIVATE _HAS_EXCEPTIONS=0 NOVA_SHIPPING=0
    NOVA_LIBRARY_BUILD_ID="${NOVA_LIBRARY_BUILD_ID}" NOVA_LIBRARY_DEVELOPMENT=1 NOVA_LIBRARY_MANAGED=1 NOVA_FIXED_FIXTURE=1
    NOVA_BACKEND_D3D12=1 NOVA_RHI_ENABLE_TEST_HOOKS=0)
# The source texture bridge uses private packet declarations from the exact
# graphics SDK snapshot. World, Resources and Runtime headers come from that SDK.
target_include_directories(NovaFixture PRIVATE . ../project ../shared ../coreclr "${CMAKE_CURRENT_BINARY_DIR}"
    ../engine/rendering/library/src ../engine/asset/library/src ../engine/foundation
    ../engine/rendering/rhi ../engine/rendering/rhi/backends/d3d12)
target_link_libraries(NovaFixture PRIVATE Nova::CoreClr Nova::Graphics
    windowscodecs ole32 bcrypt user32 d3d12 dxgi)
target_link_options(NovaFixture PRIVATE /MAP:NovaFixture.map /INCREMENTAL:NO)

# Keep the order used by the Windows SDK verifier.
set(resolved "${NovaLanguage_BUILD_ID}\n")
foreach(name IN ITEMS Graphics WorldResources World Resources Runtime Language CoreClr)
    string(APPEND resolved "$<TARGET_FILE:Nova::${name}>\n")
endforeach()
file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/packages.txt" CONTENT "${resolved}")
