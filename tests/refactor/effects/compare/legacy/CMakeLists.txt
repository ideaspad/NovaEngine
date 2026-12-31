cmake_minimum_required(VERSION 3.23)
project(NovaFxLegacy LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "This comparison requires 64-bit Windows and MSVC")
endif()
if(NOT NOVA_ROOT)
    get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../../.." ABSOLUTE)
endif()

# Reuse the unmodified CPU target, matching the Release flags of the Effects DLL.
# The bridge uses only the public C value types from that package.
set(NOVA_STRICT_WARNINGS ON)
set(NOVA_SHIPPING ON)
set(NOVA_BUILD_FOUNDATION_TESTS OFF)
set(NOVA_BUILD_RHI_TESTS OFF)
set(NOVA_BUILD_VFX_TESTS OFF)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")
add_compile_definitions(_HAS_EXCEPTIONS=0 NOVA_RHI_ENABLE_TEST_HOOKS=0)
include("${NOVA_ROOT}/cmake/NovaFoundation.cmake")
add_subdirectory("${NOVA_ROOT}/engine/rendering/rhi" rhi EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/vfx" vfx EXCLUDE_FROM_ALL)

add_library(nova_fx_legacy SHARED legacy.cpp legacy.h)
set_target_properties(nova_fx_legacy PROPERTIES
    OUTPUT_NAME NovaFxLegacy UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
nova_apply_own_target_options(nova_fx_legacy)
target_compile_definitions(nova_fx_legacy PRIVATE NOVA_FX_LEGACY_BUILD=1)
target_include_directories(nova_fx_legacy PRIVATE "${NOVA_ROOT}/engine/vfx/library/public")
target_link_libraries(nova_fx_legacy PRIVATE nova_vfx_cpu)
target_link_options(nova_fx_legacy PRIVATE "/MAP:${CMAKE_CURRENT_BINARY_DIR}/NovaFxLegacy.map")
install(TARGETS nova_fx_legacy RUNTIME DESTINATION bin ARCHIVE DESTINATION lib)
