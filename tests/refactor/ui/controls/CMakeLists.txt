cmake_minimum_required(VERSION 3.23)
project(NovaControlsConsumer LANGUAGES C CXX)

set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
set(CMAKE_UNITY_BUILD OFF)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
find_package(NovaUiLayout 1.0.0 EXACT REQUIRED CONFIG COMPONENTS Controls ${UI_REQUIRE})
foreach(component IN ITEMS Binding ImeWin32 TextWin32)
    if((UI_${component} AND NOT TARGET Nova::Ui${component}) OR
            (NOT UI_${component} AND TARGET Nova::Ui${component}))
        message(FATAL_ERROR "Unexpected optional component: ${component}")
    endif()
endforeach()

if(MSVC)
    string(REPLACE "/EHsc" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/inputs")
    add_compile_options(/W4 /WX /utf-8 /sourceDependencies "${CMAKE_CURRENT_BINARY_DIR}/inputs"
        "$<$<COMPILE_LANGUAGE:CXX>:/GR-;/EHs-c-;/permissive->")
    add_compile_definitions(_HAS_EXCEPTIONS=0)
    add_link_options("/MAP:${CMAKE_CURRENT_BINARY_DIR}/$<TARGET_PROPERTY:NAME>.map")
endif()

file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/controls.cpp" [=[
#include <nova/ui_controls.hpp>

int main() {
    namespace ui = nova::ui::layout;
    ui::Service service;
    ui::Controls controls{service};
    return controls.Keyboard().requested ? 1 : 0;
}
]=])
add_executable(check_controls "${CMAKE_CURRENT_BINARY_DIR}/controls.cpp")
target_link_libraries(check_controls PRIVATE Nova::UiControls)
add_executable(bad_controls EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/controls.cpp")
target_link_libraries(bad_controls PRIVATE Nova::UiLayout)
if(UI_CASES)
    add_executable(ui_controls_cases main.cpp)
    target_link_libraries(ui_controls_cases PRIVATE Nova::UiControls)
endif()
if(UI_ImeWin32)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ime.cpp" [=[
#include <nova/ui_win32_ime.hpp>

int main() {
    namespace ui = nova::ui::layout;
    return ui::PositionWin32Ime(nullptr, ui::KeyboardState{}) == ui::Status::InvalidArgument ? 0 : 1;
}
]=])
    add_executable(check_ime "${CMAKE_CURRENT_BINARY_DIR}/ime.cpp")
    target_link_libraries(check_ime PRIVATE Nova::UiImeWin32)
    add_executable(bad_ime EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/ime.cpp")
    target_link_libraries(bad_ime PRIVATE Nova::UiControls)
    add_executable(ui_windows windows.cpp)
    target_link_libraries(ui_windows PRIVATE Nova::UiImeWin32 imm32 user32)
endif()
if(UI_Binding)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/check.c" [=[
#include <nova/ui_controls.h>

int main(void) {
    NovaUiLayout* layout = 0;
    if (nova_ui_create(NOVA_UI_ABI, sizeof(NovaUiRequest), sizeof(NovaUiNode), sizeof(NovaUiRow), &layout)
            != NOVA_UI_OK) {
        return 1;
    }
    NovaUiControlState state = {0};
    const uint32_t status = nova_ui_controls_read(layout, NOVA_UI_CONTROLS_ABI, NOVA_UI_NONE, &state,
                                                 sizeof(state), 0, 0, 0, 0);
    return nova_ui_destroy(layout) == NOVA_UI_OK && status == NOVA_UI_OK && !state.requested ? 0 : 2;
}
]=])
    add_executable(check_controls_c "${CMAKE_CURRENT_BINARY_DIR}/check.c")
    target_link_libraries(check_controls_c PRIVATE Nova::UiBinding)
    add_custom_command(TARGET check_controls_c POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Nova::UiBinding>"
                "$<TARGET_FILE_DIR:check_controls_c>" VERBATIM)
    if(UI_BRIDGE_CASES)
        add_executable(ui_controls_bridge bridge.c)
        target_link_libraries(ui_controls_bridge PRIVATE Nova::UiBinding)
        add_dependencies(ui_controls_bridge check_controls_c)
    endif()
    if(UI_LEGACY_IMPLIB)
        add_executable(bad_controls_c EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/check.c")
        target_include_directories(bad_controls_c PRIVATE "${NovaUiLayout_INCLUDE_DIR}")
        target_link_libraries(bad_controls_c PRIVATE "${UI_LEGACY_IMPLIB}")
    endif()
endif()
