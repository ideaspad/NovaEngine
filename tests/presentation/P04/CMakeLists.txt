cmake_minimum_required(VERSION 3.22)
project(NovaPresentationP04 LANGUAGES CXX)

set(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../../..")

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    if(MSVC)
        target_compile_options(${target} PRIVATE /utf-8 /W4 /WX /GR- /EHs-c- /D_HAS_EXCEPTIONS=0)
    else()
        target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
    endif()
endfunction()

add_library(nova_foundation STATIC "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

set(NOVA_BUILD_SCENE_TESTS ON CACHE BOOL "" FORCE)
set(NOVA_SCENE_WITH_PRESENTATION ON CACHE BOOL "" FORCE)
add_subdirectory("${NOVA_ROOT}/engine/scene" scene)

add_executable(nova_p04_scene_tests "${CMAKE_CURRENT_LIST_DIR}/test_p04_scene.cpp")
target_link_libraries(nova_p04_scene_tests PRIVATE nova_scene)
target_include_directories(nova_p04_scene_tests PRIVATE "${NOVA_ROOT}/engine/runtime_2d/presentation/contract")
nova_apply_own_target_options(nova_p04_scene_tests)

if(EMSCRIPTEN)
    target_link_options(nova_p04_scene_tests PRIVATE
        -O2 -sENVIRONMENT=node -sALLOW_MEMORY_GROWTH=1 -sWASM_ASYNC_COMPILATION=0
        -sEXIT_RUNTIME=1 -sSTACK_OVERFLOW_CHECK=2)
    set_target_properties(nova_p04_scene_tests PROPERTIES SUFFIX ".js")
endif()
