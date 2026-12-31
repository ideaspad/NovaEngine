cmake_minimum_required(VERSION 3.23)
project(NovaCompose LANGUAGES CXX)

find_package(NovaDirect 1.0.0 EXACT CONFIG REQUIRED)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")

# The installer stages the public consumer, file callbacks and hidden HWND together.
add_library(NovaCompose SHARED host.cpp io.cpp hidden_window.cpp)
set_target_properties(NovaCompose PROPERTIES CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_link_libraries(NovaCompose PRIVATE Nova::Direct user32)
target_compile_features(NovaCompose PRIVATE cxx_std_20)
target_compile_definitions(NovaCompose PRIVATE NOVA_COMPOSE_BUILD=1 _HAS_EXCEPTIONS=0)
target_compile_options(NovaCompose PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise)
target_link_options(NovaCompose PRIVATE /MAP:NovaCompose.map /INCREMENTAL:NO)
