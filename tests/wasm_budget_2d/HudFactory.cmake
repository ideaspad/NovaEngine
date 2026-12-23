# Both standalone targets load only kHudRml and kHudRcss via SetMemoryFile.
# The .nvprog host binds world state and score events, never markup or UI loaders.
# Pin the entire application and script surface, not just the current document.
if(PROJECT_IS_TOP_LEVEL AND PROJECT_NAME STREQUAL "NovaWasmBudget2D"
   AND CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_CURRENT_LIST_DIR)
    include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/NovaStaticRml.cmake")
    file(GLOB reviewed_inputs CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_LIST_DIR}/*.cpp" "${CMAKE_CURRENT_LIST_DIR}/*.hpp"
        "${CMAKE_CURRENT_LIST_DIR}/*.das" "${CMAKE_CURRENT_LIST_DIR}/CMakeLists.txt")
    nova_static_rml_factory(CLOSED_EXECUTABLE
        SOURCE "${CMAKE_CURRENT_LIST_DIR}/budget_app.cpp"
        RML kHudRml RCSS kHudRcss STYLESHEET hud.rcss
        PIN 88b7e972ba1a7d4a2434a63c7889c5b0ee30ff101115e447b4af1e00ee8fd699
        INPUTS ${reviewed_inputs})
endif()
