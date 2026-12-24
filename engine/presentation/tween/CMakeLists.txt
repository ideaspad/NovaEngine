# Native STL-free Presentation Tween Engine (P10 / V03).
# Links ONLY nova_foundation (zero GPU/window/UI/scene/PAL/STL container dependencies).
# Designed to be included either from root CMakeLists.txt or from standalone out-of-tree test drivers.

if(NOT TARGET nova_presentation_tween)
    add_library(nova_presentation_tween STATIC
        ${CMAKE_CURRENT_LIST_DIR}/tween_easing.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tween_plan.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tween_sequence.cpp
        ${CMAKE_CURRENT_LIST_DIR}/tween_engine.cpp
    )
    target_include_directories(nova_presentation_tween PUBLIC
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_presentation_tween PUBLIC nova_foundation)

    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_presentation_tween)
    else()
        target_compile_features(nova_presentation_tween PRIVATE cxx_std_20)
        set_target_properties(nova_presentation_tween PROPERTIES CXX_EXTENSIONS OFF)
        if(MSVC)
            target_compile_options(nova_presentation_tween PRIVATE /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus)
        else()
            target_compile_options(nova_presentation_tween PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
        endif()
    endif()

    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_presentation_tween PRIVATE -ffp-contract=off)
    endif()
endif()

option(NOVA_BUILD_TWEEN_TESTS "Build standalone nova_presentation_tween_tests" OFF)
if(NOVA_BUILD_TWEEN_TESTS AND NOT TARGET nova_presentation_tween_tests)
    add_executable(nova_presentation_tween_tests
        ${CMAKE_CURRENT_LIST_DIR}/tests/test_tween_sequences.cpp
    )
    target_include_directories(nova_presentation_tween_tests PRIVATE
        ${CMAKE_CURRENT_LIST_DIR}
    )
    target_link_libraries(nova_presentation_tween_tests PRIVATE nova_presentation_tween nova_foundation)
    if(COMMAND nova_apply_own_target_options)
        nova_apply_own_target_options(nova_presentation_tween_tests)
    else()
        target_compile_features(nova_presentation_tween_tests PRIVATE cxx_std_20)
        set_target_properties(nova_presentation_tween_tests PROPERTIES CXX_EXTENSIONS OFF)
        if(MSVC)
            target_compile_options(nova_presentation_tween_tests PRIVATE /W4 /WX /permissive- /utf-8 /GR- /EHs-c- /fp:precise /Zc:__cplusplus)
        else()
            target_compile_options(nova_presentation_tween_tests PRIVATE -O2 -Wall -Wextra -Werror -fno-exceptions -fno-rtti)
        endif()
    endif()
    if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
        target_compile_options(nova_presentation_tween_tests PRIVATE -ffp-contract=off)
    endif()
    set_target_properties(nova_presentation_tween_tests PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()
