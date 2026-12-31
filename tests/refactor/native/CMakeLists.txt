cmake_minimum_required(VERSION 3.23)
project(DirectConsumer LANGUAGES CXX)

option(RFCORE_IMPLICIT_STORE "Pull a legacy World dependency through a private host library" OFF)
find_package(NovaDirect 1.0.0 EXACT CONFIG REQUIRED)
string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")

# Keep the application unchanged. Its optional host adapter is where an
# unwanted transitive dependency can enter the link, even when unused at run time.
add_library(host_adapter STATIC store.cpp)
target_link_libraries(host_adapter PRIVATE Nova::Runtime)
if(RFCORE_IMPLICIT_STORE)
    find_package(NovaWorld 2.0.0 EXACT CONFIG REQUIRED)
    target_compile_definitions(host_adapter PRIVATE RFCORE_IMPLICIT_STORE=1)
    target_link_libraries(host_adapter PRIVATE Nova::World)
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/include_direct.cpp" "#include <nova/direct.hpp>\n")
add_executable(direct_sprite main.cpp io.cpp "${CMAKE_CURRENT_BINARY_DIR}/include_direct.cpp")
target_link_libraries(direct_sprite PRIVATE host_adapter Nova::Direct user32)
target_link_options(direct_sprite PRIVATE /MAP:direct_sprite.map /INCREMENTAL:NO)
foreach(target IN ITEMS host_adapter direct_sprite)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
    target_compile_features(${target} PRIVATE cxx_std_20)
    target_compile_definitions(${target} PRIVATE _HAS_EXCEPTIONS=0)
    target_compile_options(${target} PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise)
endforeach()
