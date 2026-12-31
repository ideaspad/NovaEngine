cmake_minimum_required(VERSION 3.23)
include(NovaWindowsCompiler.cmake)
project(NovaRuntime VERSION 1.0.0 LANGUAGES CXX)
# Strip CMake's default before adding the core's no-exceptions option.
# Keep these flags local to this standalone directory.
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
endif()
include(nova_runtime.cmake)

option(NOVA_RUNTIME_TESTS "Run private registry checks (never installed)" OFF)
if(NOVA_RUNTIME_TESTS)
    enable_testing()
    add_executable(nova_registry_test ../../tests/library/embed/internal.cpp ../../engine/library/src/runtime.cpp)
    target_compile_features(nova_registry_test PRIVATE cxx_std_20)
    target_include_directories(nova_registry_test PRIVATE ../../engine/library/public)
    target_compile_definitions(nova_registry_test PRIVATE NOVA_RUNTIME_TESTS)
    add_test(NAME runtime_registry COMMAND nova_registry_test)
endif()
