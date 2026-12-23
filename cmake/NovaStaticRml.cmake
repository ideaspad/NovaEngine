# Only a dedicated, closed executable graph can specialize the shared RmlUi target.
# Pin the immutable document, styles, all document loaders and script entry points
# in source control. Never opt project or runtime-provided UI into this path.
# Review all script and dynamic markup capabilities before changing a pin.
function(nova_static_rml_factory)
    cmake_parse_arguments(PARSE_ARGV 0 hud "CLOSED_EXECUTABLE"
        "SOURCE;RML;RCSS;STYLESHEET;PIN" "INPUTS;KEEP")
    if(NOT PROJECT_IS_TOP_LEVEL OR NOT hud_CLOSED_EXECUTABLE OR hud_UNPARSED_ARGUMENTS
       OR hud_KEYWORDS_MISSING_VALUES OR NOT TARGET rmlui_core)
        return()
    endif()
    get_target_property(core rmlui_core SOURCE_DIR)
    set(factory "${core}/Factory.cpp")
    set(tool "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/static_rml.py")
    set(generated "${CMAKE_CURRENT_BINARY_DIR}/hud/Factory.cpp")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${factory}" "${tool}" ${hud_INPUTS})
    find_package(Python3 3.11 COMPONENTS Interpreter QUIET)
    if(NOT Python3_Interpreter_FOUND)
        return()
    endif()
    execute_process(COMMAND "${Python3_EXECUTABLE}" -B "${tool}"
        --factory "${factory}" --source "${hud_SOURCE}" --output "${generated}"
        --rml "${hud_RML}" --rcss "${hud_RCSS}" --stylesheet "${hud_STYLESHEET}"
        --pin "${hud_PIN}" --inputs ${hud_INPUTS} --keep ${hud_KEEP}
        RESULT_VARIABLE result OUTPUT_VARIABLE reason OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result STREQUAL "0")
        message(STATUS "Keeping the full RmlUi registry. ${reason}")
        return()
    endif()
    set_source_files_properties("${factory}" TARGET_DIRECTORY rmlui_core PROPERTIES HEADER_FILE_ONLY TRUE)
    set_source_files_properties("${generated}" TARGET_DIRECTORY rmlui_core PROPERTIES INCLUDE_DIRECTORIES "${core}")
    target_sources(rmlui_core PRIVATE "${generated}")
    message(STATUS "Using the reviewed static HUD registry")
endfunction()
