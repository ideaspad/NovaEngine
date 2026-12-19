# Standalone CMake fragment for P01 Presentation Common Protocol (header-only, zero STL).
# Can be included by standalone out-of-tree test drivers (P01, P04, P05, P07, P12, P21)
# and later integrated into the root build by P23 without modifying root CMakeLists.txt.

if(NOT TARGET nova_presentation_contract)
    add_library(nova_presentation_contract INTERFACE)
    target_include_directories(nova_presentation_contract INTERFACE
        "${CMAKE_CURRENT_LIST_DIR}"
        "${CMAKE_CURRENT_LIST_DIR}/.."
    )
    target_compile_features(nova_presentation_contract INTERFACE cxx_std_20)
endif()
