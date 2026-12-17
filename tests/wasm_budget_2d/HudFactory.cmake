# This executable loads one embedded RML/RCSS pair. The upstream factory
# eagerly constructs every control, decorator, filter and font effect, which
# roots their vtables even under LTO. Specialize only its registration list
# in this build tree. Keep the upstream license, DOM, bindings, events, basic
# elements (including generic buttons), layout and rendering unchanged.
function(nova_budget_hud_factory)
    get_target_property(core rmlui_core SOURCE_DIR)
    set(factory "${core}/Factory.cpp")
    set(app "${CMAKE_CURRENT_SOURCE_DIR}/budget_app.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${factory}" "${app}")
    file(READ "${factory}" source)
    file(READ "${app}" contents)
    string(SHA256 factory_hash "${source}")
    string(FIND "${contents}" "inline constexpr char kHudRml" begin)
    string(FIND "${contents}" "[[nodiscard]] Error MakeErr" end)
    if(begin GREATER_EQUAL 0 AND end GREATER begin)
        math(EXPR length "${end} - ${begin}")
        string(SUBSTRING "${contents}" ${begin} ${length} hud)
        string(SHA256 hud_hash "${hud}")
    endif()
    # Never apply the subset to a different document or a new upstream layout.
    if(NOT factory_hash STREQUAL "58f3eb37ba01daf8d44efdc588997b7990424e2370547bbba69a4bfe3e972e34"
       OR NOT hud_hash STREQUAL "eaaab5d837696b32f6b40fe64b25a20e74b47e139cfdeebc94965d191a9c0154")
        message(WARNING "Budget HUD or RmlUi factory changed. Keeping the full upstream registry.")
        return()
    endif()

    # Remove the unused instancer members, their registrations and the three
    # matching XML handlers together. All data views and controllers remain.
    foreach(marker IN ITEMS "// Control elements" "// Control element instancers"
                            "// XML node handlers for control elements")
        string(FIND "${source}" "${marker}" begin)
        string(SUBSTRING "${source}" 0 ${begin} prefix)
        string(SUBSTRING "${source}" ${begin} -1 tail)
        if(marker MATCHES "XML")
            string(FIND "${tail}" "}" end)
        else()
            string(FIND "${tail}" "// Data binding views" end)
        endif()
        string(SUBSTRING "${tail}" ${end} -1 suffix)
        set(source "${prefix}${suffix}")
    endforeach()

    set(generated "${CMAKE_CURRENT_BINARY_DIR}/hud/Factory.cpp")
    file(CONFIGURE OUTPUT "${generated}" CONTENT "${source}" @ONLY)
    set_source_files_properties("${factory}" TARGET_DIRECTORY rmlui_core PROPERTIES HEADER_FILE_ONLY TRUE)
    set_source_files_properties("${generated}" TARGET_DIRECTORY rmlui_core PROPERTIES INCLUDE_DIRECTORIES "${core}")
    target_sources(rmlui_core PRIVATE "${generated}")
    message(STATUS "Using the fixed HUD registry for the two budget tiers")
endfunction()

nova_budget_hud_factory()
