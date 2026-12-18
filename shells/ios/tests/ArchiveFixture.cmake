# Loaded only by the unsigned archive integration test. The iOS shell, backend,
# runtime and application target are built by the normal engine CMake project.
add_library(nova_native_package STATIC "${CMAKE_CURRENT_LIST_DIR}/package_stub.cpp")
target_include_directories(nova_native_package PUBLIC "${CMAKE_CURRENT_LIST_DIR}/../../../templates/native")
target_compile_features(nova_native_package PRIVATE cxx_std_20)
target_compile_options(nova_native_package PRIVATE -fno-exceptions -fno-rtti)
target_link_libraries(nova_native_package PUBLIC nova_runtime_2d)
