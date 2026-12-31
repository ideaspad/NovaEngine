cmake_minimum_required(VERSION 3.23)
include(../../../cmake/library/NovaWindowsCompiler.cmake OPTIONAL)
project(NovaEffects VERSION 1.0.0 LANGUAGES CXX)

include(GNUInstallDirs)
include(CMakePackageConfigHelpers)

# Only the CPU implementation is used. Its descriptors reference private RHI
# value types, but neither a graphics backend nor the asset compiler is needed.
get_filename_component(_root "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
add_library(nova_effects SHARED
    src/effects.cpp
    src/simulation.cpp
    ../emitter.cpp
    ../particle_buffer.cpp
    ../vfx_system.cpp)
add_library(Nova::Effects ALIAS nova_effects)
set_target_properties(nova_effects PROPERTIES
    OUTPUT_NAME NovaEffects EXPORT_NAME Effects
    CXX_EXTENSIONS OFF CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_sources(nova_effects PUBLIC FILE_SET HEADERS BASE_DIRS public FILES public/nova/effects.h)
target_compile_features(nova_effects PRIVATE cxx_std_20)
target_include_directories(nova_effects PRIVATE
    "${_root}" "${_root}/engine/foundation" "${_root}/engine/rendering/rhi")
target_compile_definitions(nova_effects PRIVATE
    NOVA_EFFECTS_BUILD=1 NOVA_VFX_SEPARATE_DATA_LOADER_TU=1 NOVA_SHIPPING=1 NOVA_RHI_ENABLE_TEST_HOOKS=0)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")
    target_compile_definitions(nova_effects PRIVATE _HAS_EXCEPTIONS=0)
    target_compile_options(nova_effects PRIVATE /W4 /WX /GR- /EHs-c- /utf-8 /permissive- /Zc:__cplusplus /fp:precise)
else()
    target_compile_options(nova_effects PRIVATE -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
endif()

set(_config "${CMAKE_INSTALL_LIBDIR}/cmake/NovaEffects")
configure_package_config_file(NovaEffectsConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaEffectsConfig.cmake"
    INSTALL_DESTINATION "${_config}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaEffectsConfigVersion.cmake"
    COMPATIBILITY ExactVersion)
install(TARGETS nova_effects EXPORT NovaEffectsTargets
    ARCHIVE DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    FILE_SET HEADERS DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
install(EXPORT NovaEffectsTargets NAMESPACE Nova:: DESTINATION "${_config}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaEffectsConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaEffectsConfigVersion.cmake" DESTINATION "${_config}")
