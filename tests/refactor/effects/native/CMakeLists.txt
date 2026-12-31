cmake_minimum_required(VERSION 3.23)
project(EffectsNativeConsumer LANGUAGES CXX)

find_package(NovaEffects CONFIG REQUIRED)
add_executable(effects_native consumer.cpp)
target_link_libraries(effects_native PRIVATE Nova::Effects)
target_compile_features(effects_native PRIVATE cxx_std_20)
set_target_properties(effects_native PROPERTIES
    CXX_EXTENSIONS OFF UNITY_BUILD OFF DISABLE_PRECOMPILE_HEADERS ON)
if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    set(CMAKE_CXX_STANDARD_LIBRARIES "kernel32.lib")
    target_compile_definitions(effects_native PRIVATE _HAS_EXCEPTIONS=0)
    target_compile_options(effects_native PRIVATE /W4 /WX /GR- /EHs-c- /permissive- /utf-8 /Zc:__cplusplus /fp:precise)
    target_link_options(effects_native PRIVATE /INCREMENTAL:NO /MAP:effects_native.map)
else()
    target_compile_options(effects_native PRIVATE -Wall -Wextra -Werror -fno-rtti -fno-exceptions)
endif()
if(WIN32)
    add_custom_command(TARGET effects_native POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_FILE:Nova::Effects>" "$<TARGET_FILE_DIR:effects_native>"
        VERBATIM)
endif()
