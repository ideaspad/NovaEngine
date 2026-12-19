option(NOVA_SCENE_WITH_TIMELINE "Include optional Scene Timeline/Replay unit" ON)
option(NOVA_SCENE_WITH_SNAPSHOT "Include optional Scene JSON/Binary Snapshot unit" ON)
option(NOVA_SCENE_WITH_PREFAB "Include optional Scene Prefab unit" ON)
option(NOVA_SCENE_WITH_PRESENTATION "Include optional P04 Presentation Scene unit" ON)
option(NOVA_BUILD_SCENE_TESTS "Build standalone nova_scene_tests" ON)

set(_nova_scene_sources
    world/entity.cpp
    world/world.cpp
    world/world_sync.cpp
    hierarchy/hierarchy.cpp
)
if(NOVA_SCENE_WITH_TIMELINE)
    list(APPEND _nova_scene_sources tick/timeline.cpp)
endif()
if(NOVA_SCENE_WITH_SNAPSHOT)
    list(APPEND _nova_scene_sources snapshot/json.cpp snapshot/binary.cpp)
endif()
if(NOVA_SCENE_WITH_PREFAB)
    list(APPEND _nova_scene_sources prefab/prefab.cpp)
endif()
if(NOVA_SCENE_WITH_PRESENTATION)
    list(APPEND _nova_scene_sources
        presentation/component_slots.cpp
        presentation/presentation_hierarchy.cpp
        presentation/prefab_tree.cpp
        presentation/instance_pool.cpp
    )
endif()

add_library(nova_scene STATIC ${_nova_scene_sources})
target_include_directories(nova_scene PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
# RFC-0012 WP-04: nova_scene depends ONLY on nova_foundation (no nova_kernel inversion).
target_link_libraries(nova_scene PUBLIC nova_foundation)
nova_apply_own_target_options(nova_scene)
if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(nova_scene PRIVATE -ffp-contract=off)
endif()

# Keep the console link independent of the default MinGW GUI archives and force
# static runtime archives (-Wl,-Bstatic) so libstdc++-6.dll / libwinpthread-1.dll
# are never dynamically imported.
if(MINGW)
    set(CMAKE_CXX_STANDARD_LIBRARIES
        "-Wl,--start-group -Wl,-Bstatic -lstdc++ -lpthread -lgcc -lmingw32 -lmingwex -Wl,-Bdynamic -lmsvcrt -lkernel32 -Wl,--end-group")
endif()
if(NOVA_BUILD_SCENE_TESTS)
    add_executable(nova_scene_tests tests/scene_tests.cpp)
    target_link_libraries(nova_scene_tests PRIVATE nova_scene)
    nova_apply_own_target_options(nova_scene_tests)
    if(EMSCRIPTEN OR MINGW)
        target_link_options(nova_scene_tests PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/nova_scene_tests.map")
    endif()
    if(EMSCRIPTEN)
        target_link_options(nova_scene_tests PRIVATE -sENVIRONMENT=node -sALLOW_MEMORY_GROWTH=1 -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1 -sSTACK_OVERFLOW_CHECK=2)
        set_target_properties(nova_scene_tests PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(nova_scene_tests PRIVATE -nodefaultlibs -Wl,--no-insert-timestamp)
    endif()
endif()
