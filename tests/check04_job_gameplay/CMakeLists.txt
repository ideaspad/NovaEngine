cmake_minimum_required(VERSION 3.22)
project(NovaCheck04JobGameplay LANGUAGES CXX)

set(NOVA_ROOT "" CACHE PATH "Path to GameEngine repository root")
if(NOT NOVA_ROOT)
    get_filename_component(NOVA_ROOT "${CMAKE_CURRENT_LIST_DIR}/../.." ABSOLUTE)
endif()

function(nova_apply_own_target_options target)
    target_compile_features(${target} PRIVATE cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)
    target_compile_options(${target} PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti -ffp-contract=off)
endfunction()

add_library(nova_foundation STATIC "${NOVA_ROOT}/engine/foundation/nova_foundation.cpp")
target_include_directories(nova_foundation PUBLIC "${NOVA_ROOT}/engine/foundation")
nova_apply_own_target_options(nova_foundation)

add_subdirectory("${NOVA_ROOT}/engine/platform/core" platform_core EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/kernel" kernel EXCLUDE_FROM_ALL)
add_subdirectory("${NOVA_ROOT}/engine/scene" scene EXCLUDE_FROM_ALL)

if(NOT (EMSCRIPTEN AND CMAKE_SIZEOF_VOID_P EQUAL 4))
    message(FATAL_ERROR "ADR-0021: nova_check04_job_gameplay requires Emscripten wasm32")
endif()

add_executable(nova_check04_job_gameplay
    "${CMAKE_CURRENT_LIST_DIR}/main.cpp"
)
target_include_directories(nova_check04_job_gameplay PRIVATE "${CMAKE_CURRENT_LIST_DIR}")
target_link_libraries(nova_check04_job_gameplay PRIVATE nova_scene nova_jobs nova_foundation)
nova_apply_own_target_options(nova_check04_job_gameplay)

target_link_options(nova_check04_job_gameplay PRIVATE
    -O2
    -sENVIRONMENT=node
    -sWASM_ASYNC_COMPILATION=0
    -sEXIT_RUNTIME=1
    -sALLOW_MEMORY_GROWTH=1
    -sINITIAL_MEMORY=67108864
    -sSTACK_SIZE=2097152
    -sSTACK_OVERFLOW_CHECK=2
    "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_check04_job_gameplay.map"
)
set_target_properties(nova_check04_job_gameplay PROPERTIES SUFFIX ".js")

file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/links.txt"
    CONTENT "$<TARGET_PROPERTY:nova_check04_job_gameplay,LINK_LIBRARIES>\n$<TARGET_PROPERTY:nova_scene,LINK_LIBRARIES>\n$<TARGET_PROPERTY:nova_jobs,LINK_LIBRARIES>\n")
