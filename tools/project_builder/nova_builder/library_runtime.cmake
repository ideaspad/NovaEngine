# Opt-in Windows SDK producer. Run in an MSVC x64 developer shell at the repo root.
# Use a fresh build directory. The hook belongs to the producer, outside the SDK.
#
# cmake -S cmake/library -B "F:/Nova Build/runtime" -G Ninja -DCMAKE_BUILD_TYPE=Release "-DCMAKE_PROJECT_INCLUDE=F:/NovaEngine/tools/project_builder/nova_builder/library_runtime.cmake"
# cmake --build "F:/Nova Build/runtime" --verbose
# cmake --install "F:/Nova Build/runtime" --prefix "F:/Nova SDK/windows"
#
# Pass the installed prefix to nova_library_sdk.py --windows. Keep the MSVC
# toolset fixed for repeat builds. Both cl and lib must support deterministic mode.

if(NOT IS_ABSOLUTE "${CMAKE_PROJECT_INCLUDE}" OR NOT PROJECT_IS_TOP_LEVEL
   OR NOT PROJECT_NAME STREQUAL "NovaRuntime" OR NOT CMAKE_SOURCE_DIR MATCHES "/cmake/library$"
   OR NOT EXISTS "${CMAKE_SOURCE_DIR}/nova_runtime.cmake")
    message(FATAL_ERROR "Use an absolute CMAKE_PROJECT_INCLUDE with the standalone cmake/library project")
endif()
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Windows" OR NOT CMAKE_CXX_COMPILER_ID STREQUAL "MSVC"
   OR NOT CMAKE_CXX_COMPILER_ARCHITECTURE_ID STREQUAL "x64"
   OR NOT CMAKE_GENERATOR STREQUAL "Ninja" OR NOT CMAKE_BUILD_TYPE STREQUAL "Release")
    message(FATAL_ERROR "NovaRuntime SDK production requires Windows MSVC x64, Ninja and Release")
endif()

# The two rules below are directory-wide. Check the complete target set after
# project() has returned, before changing either rule for this build.
function(nova_configure_runtime_archive)
    get_directory_property(targets BUILDSYSTEM_TARGETS)
    get_directory_property(children SUBDIRECTORIES)
    # The localized Ninja dependency check has no objects or archive.
    # Still reject every other target and any compiled target under its name.
    if(TARGET nova_check_msvc_includes)
        get_target_property(check_kind nova_check_msvc_includes TYPE)
        if(check_kind STREQUAL "UTILITY")
            list(REMOVE_ITEM targets nova_check_msvc_includes)
        endif()
    endif()
    if(children OR NOT targets STREQUAL "nova_runtime" OR NOT TARGET Nova::Runtime)
        message(FATAL_ERROR "Expected only nova_runtime. Configure tests and other targets separately")
    endif()
    get_target_property(kind nova_runtime TYPE)
    get_target_property(source nova_runtime SOURCES)
    get_filename_component(expected "${CMAKE_SOURCE_DIR}/../../engine/library/src/runtime.cpp" ABSOLUTE)
    get_filename_component(source "${source}" ABSOLUTE)
    if(NOT kind STREQUAL "STATIC_LIBRARY" OR NOT source STREQUAL expected)
        message(FATAL_ERROR "Expected the single-source NovaRuntime static library from runtime.cpp")
    endif()

    # Ninja substitutes the actual relative <OBJECT>, including any shortening
    # chosen by CMake. Map both names so the COFF record and internal names
    # remain independent of the build and source roots.
    file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" build)
    file(TO_NATIVE_PATH "${source}" input)
    string(APPEND CMAKE_CXX_COMPILE_OBJECT
        " /experimental:deterministic \"/pathmap:${build}\\<OBJECT>=.\\runtime.cpp.obj\""
        " \"/pathmap:${input}=.\\runtime.cpp\"")
    set(CMAKE_CXX_COMPILE_OBJECT "${CMAKE_CXX_COMPILE_OBJECT}" PARENT_SCOPE)

    # lib.exe records the input spelling. Pass the same object under a short
    # relative name, leaving the compiler output and normal install rules intact.
    set(CMAKE_CXX_CREATE_STATIC_LIBRARY
        "\"${CMAKE_COMMAND}\" -E copy <OBJECTS> runtime.obj"
        "<CMAKE_AR> /nologo /experimental:deterministic <LINK_FLAGS> /OUT:<TARGET> runtime.obj"
        PARENT_SCOPE)
endfunction()
cmake_language(DEFER CALL nova_configure_runtime_archive)
