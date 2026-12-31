# RFFX-03 only. Inject into a second, non-installable NovaDirect configuration.
# Keep the shipping target intact. The independent SDK build never includes this file.
if(NOT CMAKE_PROJECT_NAME STREQUAL "NovaDirect" OR NOT CMAKE_SKIP_INSTALL_RULES OR
   NOT CMAKE_BUILD_TYPE STREQUAL "Release" OR NOT EXISTS "${RFFX_NATIVE}/clock.cpp")
    message(FATAL_ERROR "RFFX requires its isolated Release build, disabled installation and a clock source")
endif()

string(APPEND CMAKE_CXX_COMPILE_OBJECT " /sourceDependencies <OBJECT>.json")

function(rffx_add_timing_target)
    foreach(prop SOURCES INCLUDE_DIRECTORIES COMPILE_DEFINITIONS COMPILE_OPTIONS COMPILE_FEATURES LINK_LIBRARIES)
        get_target_property(${prop} nova_direct ${prop})
    endforeach()
    if(NOT "NOVA_SHIPPING=1" IN_LIST COMPILE_DEFINITIONS OR
       NOT "NOVA_RHI_ENABLE_TEST_HOOKS=0" IN_LIST COMPILE_DEFINITIONS OR
       "${COMPILE_DEFINITIONS}" MATCHES "NOVA_GRAPHICS_TESTS")
        message(FATAL_ERROR "Not the expected Direct shipping profile")
    endif()

    # Reuse the same shader rule, translation units, headers and compiler flags.
    # This target alone enables the existing timestamp path and private reader.
    list(REMOVE_ITEM COMPILE_DEFINITIONS "NOVA_SHIPPING=1")
    add_library(nova_direct_timed STATIC EXCLUDE_FROM_ALL ${SOURCES} "${RFFX_NATIVE}/clock.cpp")
    foreach(prop CXX_EXTENSIONS UNITY_BUILD DISABLE_PRECOMPILE_HEADERS POSITION_INDEPENDENT_CODE)
        get_target_property(value nova_direct ${prop})
        set_property(TARGET nova_direct_timed PROPERTY ${prop} "${value}")
    endforeach()
    target_compile_features(nova_direct_timed PRIVATE ${COMPILE_FEATURES})
    target_compile_options(nova_direct_timed PRIVATE ${COMPILE_OPTIONS})
    target_compile_definitions(nova_direct_timed PRIVATE ${COMPILE_DEFINITIONS} NOVA_SHIPPING=0 NOVA_FX_TIMED=1)
    target_include_directories(nova_direct_timed PRIVATE ${INCLUDE_DIRECTORIES} "${RFFX_NATIVE}")
    target_link_libraries(nova_direct_timed PRIVATE ${LINK_LIBRARIES})
endfunction()

cmake_language(DEFER CALL rffx_add_timing_target)
