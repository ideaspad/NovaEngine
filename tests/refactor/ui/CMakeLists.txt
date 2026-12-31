cmake_minimum_required(VERSION 3.23)
project(NovaUiConsumer LANGUAGES C CXX)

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
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
find_package(NovaUiLayout 1.0.0 EXACT REQUIRED CONFIG COMPONENTS Layout ${UI_REQUIRE})
if(UI_SECOND_PREFIX)
    set(NovaUiLayout_DIR "${UI_SECOND_PREFIX}/lib/cmake/NovaUiLayout")
    find_package(NovaUiLayout 1.0.0 EXACT REQUIRED CONFIG)
endif()
foreach(component IN ITEMS TextWin32 Binding)
    if((UI_${component} AND NOT TARGET Nova::Ui${component}) OR
            (NOT UI_${component} AND TARGET Nova::Ui${component}))
        message(FATAL_ERROR "Unexpected installed targets: ${component}")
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

# Compile the same files against deliberately wrong components. Each negative
# must reach the linker and fail with the expected unresolved symbol.
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/layout.cpp" [=[
#include <nova/ui_layout.hpp>

int main() {
    nova::ui::layout::Service service;
    return service.Focused() == nova::ui::layout::kNone ? 0 : 1;
}
]=])
add_executable(check_layout "${CMAKE_CURRENT_BINARY_DIR}/layout.cpp")
target_link_libraries(check_layout PRIVATE Nova::UiLayout)
if(UI_Binding)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/bridge.c" [=[
#include <nova/ui_layout.h>

int main(void) {
    NovaUiLayout* layout = 0;
    if (nova_ui_create(NOVA_UI_ABI, sizeof(NovaUiRequest), sizeof(NovaUiNode), sizeof(NovaUiRow), &layout) !=
            NOVA_UI_OK || !layout) {
        return 1;
    }
    NovaUiLayout* unchanged = layout;
    if (nova_ui_create(NOVA_UI_ABI + 1, sizeof(NovaUiRequest), sizeof(NovaUiNode), sizeof(NovaUiRow), &unchanged) !=
            NOVA_UI_INCOMPATIBLE_ABI || unchanged != layout) {
        return 2;
    }
    return nova_ui_destroy(layout) == NOVA_UI_OK ? 0 : 3;
}
]=])
    add_executable(check_bridge "${CMAKE_CURRENT_BINARY_DIR}/bridge.c")
    target_link_libraries(check_bridge PRIVATE Nova::UiBinding)
    add_custom_command(TARGET check_bridge POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:Nova::UiBinding>"
                "$<TARGET_FILE_DIR:check_bridge>" VERBATIM)
    add_executable(bad_layout EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/layout.cpp")
    target_link_libraries(bad_layout PRIVATE Nova::UiBinding)
    add_executable(bad_bridge EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/bridge.c")
    target_link_libraries(bad_bridge PRIVATE Nova::UiLayout)
endif()
if(UI_TextWin32)
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/measure.cpp" [=[
#include <nova/ui_win32_text.hpp>

int main() {
    namespace ui = nova::ui::layout;
    const ui::TextRequest request{{"领取", 6}, {"Segoe UI", 8}, {"zh-CN", 5}, 20.0f, 100.0f, 400, false};
    ui::TextMetrics metrics{};
    const ui::Status result = ui::MeasureDirectWrite(nullptr, request, metrics);
    return result == ui::Status::Ok && metrics.width > 0 && metrics.height > 0 ? 0 : 1;
}
]=])
    add_executable(check_measure "${CMAKE_CURRENT_BINARY_DIR}/measure.cpp")
    target_link_libraries(check_measure PRIVATE Nova::UiTextWin32)
    add_executable(bad_measure EXCLUDE_FROM_ALL "${CMAKE_CURRENT_BINARY_DIR}/measure.cpp")
    target_link_libraries(bad_measure PRIVATE Nova::UiLayout)
endif()
if(UI_CASES)
    add_executable(ui_cases main.cpp)
    target_link_libraries(ui_cases PRIVATE Nova::UiLayout)
    add_executable(ui_text text.cpp)
    target_link_libraries(ui_text PRIVATE Nova::UiTextWin32)
endif()
