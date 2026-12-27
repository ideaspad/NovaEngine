cmake_minimum_required(VERSION 3.24)
project(NovaGraphicsConsumer LANGUAGES CXX)
option(NOVA_CONSUMER_DEVELOPMENT "Consume a development SDK" ON)
option(NOVA_GRAPHICS_TESTS "Exercise a local fault-test SDK" OFF)
find_package(NovaGraphics 1.0.0 EXACT CONFIG REQUIRED)
if((NOVA_CONSUMER_DEVELOPMENT AND NovaGraphics_SHIPPING) OR
   (NOT NOVA_CONSUMER_DEVELOPMENT AND NOT NovaGraphics_SHIPPING) OR
   (NOVA_GRAPHICS_TESTS AND NOT NovaGraphics_TESTS) OR
   (NOT NOVA_GRAPHICS_TESTS AND NovaGraphics_TESTS))
    message(FATAL_ERROR "Graphics SDK profile mismatch")
endif()

set(_sources suite.cpp scene.cpp ../project/io.cpp switch.cpp hidden.cpp retire.cpp
    direct.cpp invalid.cpp control.cpp load.cpp atlas.cpp)
if(NOVA_GRAPHICS_TESTS)
    list(APPEND _sources loss.cpp)
endif()
if(MSVC AND WIN32 AND NovaGraphics_BACKEND STREQUAL "d3d12")
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    list(APPEND _sources windows.cpp)
elseif(EMSCRIPTEN AND NovaGraphics_BACKEND STREQUAL "webgl2")
    list(APPEND _sources browser.cpp)
else()
    message(FATAL_ERROR "The installed backend must match the host")
endif()

add_executable(nova_graphics_suite ${_sources})
set_target_properties(nova_graphics_suite PROPERTIES CXX_EXTENSIONS OFF
    UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
target_compile_features(nova_graphics_suite PRIVATE cxx_std_20)
target_link_libraries(nova_graphics_suite PRIVATE Nova::Graphics)
target_include_directories(nova_graphics_suite PRIVATE ..)
target_compile_definitions(nova_graphics_suite PRIVATE
    $<$<BOOL:${NOVA_CONSUMER_DEVELOPMENT}>:NOVA_CONSUMER_DEVELOPMENT=1>
    $<$<BOOL:${NOVA_GRAPHICS_TESTS}>:NOVA_GRAPHICS_TESTS=1>)
if(MSVC)
    target_compile_options(nova_graphics_suite PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus)
    target_compile_definitions(nova_graphics_suite PRIVATE _HAS_EXCEPTIONS=0)
    target_link_libraries(nova_graphics_suite PRIVATE user32)
    target_link_options(nova_graphics_suite PRIVATE /MAP:nova_graphics_suite.map)
    if(CMAKE_GENERATOR MATCHES "Ninja")
        set(_layout "${CMAKE_CURRENT_SOURCE_DIR}/suite.hpp" "${CMAKE_CURRENT_SOURCE_DIR}/scene.hpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/../project/io.hpp")
        foreach(owner IN ITEMS Graphics WorldResources Resources World Runtime)
            get_target_property(_headers Nova::${owner} HEADER_SET)
            if(_headers)
                list(APPEND _layout ${_headers})
            endif()
        endforeach()
        set_property(SOURCE ${_sources} APPEND PROPERTY OBJECT_DEPENDS "${_layout}")
    endif()
else()
    target_compile_options(nova_graphics_suite PRIVATE -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    target_link_options(nova_graphics_suite PRIVATE -sMODULARIZE=1 -sEXPORT_NAME=NovaGraphicsSuite
        -sEXPORTED_RUNTIME_METHODS=FS,callMain -sALLOW_MEMORY_GROWTH=1 -sENVIRONMENT=web
        -sEXIT_RUNTIME=1 -sFORCE_FILESYSTEM=1 -Wl,-Map=nova_graphics_suite.map)
endif()
