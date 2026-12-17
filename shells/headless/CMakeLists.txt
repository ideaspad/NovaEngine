add_library(nova_headless_driver STATIC runner.cpp)
target_link_libraries(nova_headless_driver PUBLIC nova_kernel)
nova_apply_own_target_options(nova_headless_driver)

# Restrict the MinGW CMake defaults to this directory (no GUI archives) and
# force static runtime archives (-Wl,-Bstatic) so libstdc++-6.dll / libwinpthread-1.dll
# are never dynamically imported by pure simulation executables.
if(MINGW)
    set(CMAKE_CXX_STANDARD_LIBRARIES
        "-Wl,--start-group -Wl,-Bstatic -lstdc++ -lpthread -lgcc -lmingw32 -lmingwex -Wl,-Bdynamic -lmsvcrt -lkernel32 -Wl,--end-group")
endif()
function(nova_simulation target source)
    add_executable(${target} ${source})
    nova_apply_own_target_options(${target})
    target_link_libraries(${target} PRIVATE nova_headless_driver)
    target_link_options(${target} PRIVATE -O2 "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/${target}.map")
    if(EMSCRIPTEN)
        target_link_options(${target} PRIVATE -sENVIRONMENT=node -sWASM_ASYNC_COMPILATION=0 -sEXIT_RUNTIME=1)
        set_target_properties(${target} PROPERTIES SUFFIX ".js")
    elseif(MINGW)
        target_link_options(${target} PRIVATE -nodefaultlibs -Wl,--no-insert-timestamp)
    endif()
endfunction()
nova_simulation(nova_headless main.cpp)
nova_simulation(nova_headless_tests tests.cpp)
if(EMSCRIPTEN)
    target_link_options(nova_headless_tests PRIVATE -sSTACK_OVERFLOW_CHECK=2)
endif()
