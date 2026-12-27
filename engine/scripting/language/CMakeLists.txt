cmake_minimum_required(VERSION 3.23)
project(NovaLanguage VERSION 1.0.0 LANGUAGES CXX)

include(CMakePackageConfigHelpers)
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
find_package(NovaRuntime 1.0.0 EXACT CONFIG REQUIRED)
find_package(NovaHalo CONFIG REQUIRED)

set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
get_filename_component(cs "${CMAKE_CURRENT_SOURCE_DIR}/../../../sdk/csharp" ABSOLUTE)
set(generated "${CMAKE_CURRENT_BINARY_DIR}/generated")
string(TOLOWER "${CMAKE_SYSTEM_NAME}" platform)
if(EMSCRIPTEN)
    set(platform web)
endif()

# This identity follows actual archives and compiler inputs, not installation
# paths. A development Halo package can share a public digest with shipping.
get_target_property(configs Nova::Runtime IMPORTED_CONFIGURATIONS)
list(LENGTH configs count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "Provide one installed Runtime configuration per language SDK")
endif()
list(GET configs 0 runtime_config)
get_target_property(runtime_archive Nova::Runtime "IMPORTED_LOCATION_${runtime_config}")
file(SHA256 "${runtime_archive}" runtime_digest)
if(NOT NovaHalo_ARCHIVE_DIGEST)
    message(FATAL_ERROR "The installed NovaHalo must identify its archive")
endif()
get_target_property(halo_include Nova::Halo INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(runtime_include Nova::Runtime INTERFACE_INCLUDE_DIRECTORIES)
string(REGEX REPLACE "^[$]<BUILD_INTERFACE:([^>]+)>$" "\\1" runtime_include "${runtime_include}")
foreach(root IN ITEMS "${halo_include}" "${runtime_include}")
    if(NOT IS_DIRECTORY "${root}")
        message(FATAL_ERROR "Expected a single installed include directory, got ${root}")
    endif()
endforeach()
set(dependency_headers
    "${runtime_include}/nova/runtime.hpp" "${runtime_include}/nova/frame.hpp"
    "${halo_include}/nova/halo.hpp" "${halo_include}/nova/metadata.hpp")
set(dependency_hashes "")
foreach(header IN LISTS dependency_headers)
    file(SHA256 "${header}" digest)
    list(APPEND dependency_hashes "${digest}")
endforeach()
set(inputs "${cs}/abi.json" "${cs}/generate.py" "${cs}/Nova.Language.cs"
    ${dependency_headers}
    "${runtime_archive}" "${NovaHalo_DESCRIPTION}"
    CMakeLists.txt NovaLanguageConfig.cmake.in public/nova/language_host.hpp
    src/detail.hpp src/language.cpp src/requests.cpp src/transport.cpp)
set(identity "${PROJECT_VERSION}|${platform}|${CMAKE_SIZEOF_VOID_P}|${CMAKE_CXX_COMPILER_ARCHITECTURE_ID}")
string(APPEND identity "|${CMAKE_ANDROID_ARCH_ABI}|${CMAKE_CXX_COMPILER_ID}|${CMAKE_CXX_COMPILER_VERSION}")
string(APPEND identity "|${runtime_config}|${NovaHalo_ARCHIVE_DIGEST}")
foreach(input IN LISTS inputs)
    get_filename_component(path "${input}" ABSOLUTE)
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
    file(SHA256 "${path}" content_digest)
    string(APPEND identity "|${content_digest}")
endforeach()
string(SHA256 build_id "${identity}")
execute_process(COMMAND "${Python3_EXECUTABLE}" -I -B "${cs}/generate.py"
    --abi "${cs}/abi.json" --description "${NovaHalo_DESCRIPTION}" --digest "${NovaHalo_DIGEST}"
    --platform "${platform}" --build-id "${build_id}" --out "${generated}"
    COMMAND_ERROR_IS_FATAL ANY)

add_library(nova_language STATIC src/language.cpp src/requests.cpp src/transport.cpp)
add_library(Nova::Language ALIAS nova_language)
set_target_properties(nova_language PROPERTIES EXPORT_NAME Language POSITION_INDEPENDENT_CODE ON)
target_compile_features(nova_language PUBLIC cxx_std_20)
target_include_directories(nova_language PUBLIC
    "$<BUILD_INTERFACE:${generated}/include>" "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/public>"
    "$<INSTALL_INTERFACE:include>")
target_link_libraries(nova_language PUBLIC Nova::Runtime PRIVATE Nova::Halo)
if(MSVC)
    target_compile_definitions(nova_language PRIVATE _HAS_EXCEPTIONS=0)
    target_compile_options(nova_language PRIVATE /W4 /WX /permissive- /GR- /EHs-c- /utf-8 /fp:precise)
else()
    target_compile_options(nova_language PRIVATE -Wall -Wextra -Wpedantic -Werror -fno-exceptions -fno-rtti -fno-fast-math)
endif()

set(package lib/cmake/NovaLanguage)
set(archive "${CMAKE_STATIC_LIBRARY_PREFIX}nova_language${CMAKE_STATIC_LIBRARY_SUFFIX}")
set(components "${generated}/include/nova/language.h" "${CMAKE_CURRENT_SOURCE_DIR}/public/nova/language_host.hpp"
    "${generated}/Nova.Language.g.cs" "${cs}/Nova.Language.cs" "${generated}/manifest.json")
set(hashes "")
foreach(source IN LISTS components)
    file(SHA256 "${source}" digest)
    list(APPEND hashes "${digest}")
endforeach()
configure_package_config_file(NovaLanguageConfig.cmake.in "${CMAKE_CURRENT_BINARY_DIR}/NovaLanguageConfig.cmake"
    INSTALL_DESTINATION "${package}")
write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/NovaLanguageConfigVersion.cmake"
    VERSION "${PROJECT_VERSION}" COMPATIBILITY ExactVersion)

install(CODE [[
    set(prefix "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}")
    foreach(item IN ITEMS include/nova/language.h include/nova/language_host.hpp
            lib/nova_language.lib lib/libnova_language.a share/NovaLanguage lib/cmake/NovaLanguage)
        if(EXISTS "${prefix}/${item}" OR IS_SYMLINK "${prefix}/${item}")
            message(FATAL_ERROR "Use a fresh prefix for NovaLanguage")
        endif()
    endforeach()
]])
install(TARGETS nova_language EXPORT NovaLanguageTargets ARCHIVE DESTINATION lib)
install(FILES "${generated}/include/nova/language.h" public/nova/language_host.hpp DESTINATION include/nova)
install(FILES "${generated}/Nova.Language.g.cs" "${cs}/Nova.Language.cs" "${generated}/manifest.json"
    DESTINATION share/NovaLanguage)
install(EXPORT NovaLanguageTargets NAMESPACE Nova:: DESTINATION "${package}")
install(FILES "${CMAKE_CURRENT_BINARY_DIR}/NovaLanguageConfig.cmake"
    "${CMAKE_CURRENT_BINARY_DIR}/NovaLanguageConfigVersion.cmake" DESTINATION "${package}")
install(CODE "file(SHA256 \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/lib/${archive}\" hash)
    file(WRITE \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${package}/archive.sha256\" \"\${hash}\")")
