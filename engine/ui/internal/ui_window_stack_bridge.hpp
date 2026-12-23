#pragma once

// Strictly PRIVATE internal bridge between rmlui_bridge.cpp and ui_window_stack.cpp.
// Never exposed on PUBLIC include paths; never included by public headers (ADR-0012).

#include <RmlUi/Core.h>

#include "text/string.hpp"
#include "ui_system.hpp"

namespace nova::ui {

struct UiWindowStackBridge {
    [[nodiscard]] static AllocatorContext GetAllocator(const UiSystem& ui) noexcept;
    [[nodiscard]] static Rml::Context* GetRmlContext(UiSystem& ui, UiContextHandle context) noexcept;
    [[nodiscard]] static const Rml::Context* GetRmlContextConst(const UiSystem& ui, UiContextHandle context) noexcept;
    [[nodiscard]] static const String* ReadVirtualFile(UiSystem& ui, UiContextHandle context, StringView path,
                                                       bool* outFailed = nullptr) noexcept;
    [[nodiscard]] static Result<void> ValidateRmlStylesheets(UiSystem& ui, UiContextHandle context,
                                                             StringView rmlUtf8, StringView sourceName) noexcept;
    [[nodiscard]] static bool ValidateRcssSyntax(StringView rcss) noexcept;
    [[nodiscard]] static uint64_t GetSystemErrorCount(const UiSystem& ui) noexcept;
    static void RecordMalformedStyleRejection(UiSystem& ui, UiContextHandle context) noexcept;
    static void RecordFileLoadFailure(UiSystem& ui, UiContextHandle context) noexcept;
    static void RecordModalBlockedClick(UiSystem& ui, UiContextHandle context) noexcept;
    static void RecordHiddenClickRejection(UiSystem& ui, UiContextHandle context) noexcept;
    static void PublishDocumentLayouts(UiSystem& ui, UiContextHandle context, Rml::ElementDocument* document) noexcept;
    static void SyncContextState(UiSystem& ui, UiContextHandle context, Rml::ElementDocument* topDocument,
                                 bool modalBarrierActive, StringView modalBackdropId, Rml::Element* focusedElement,
                                 bool markDirty, bool enableInput) noexcept;
    static void NotifyDocumentClosing(UiSystem& ui, UiContextHandle context,
                                      const Rml::ElementDocument* doc) noexcept;
    static void SuppressHeldKeysOnBarrierChange(UiSystem& ui, UiContextHandle context) noexcept;
    static void InterruptHostTextInput(UiSystem& ui, UiContextHandle context) noexcept;
    [[nodiscard]] static bool DispatchFocusedKey(UiSystem& ui, UiContextHandle context, uint32_t keyCode,
                                                 bool pressed, uint32_t modifiers) noexcept;
    [[nodiscard]] static bool ProcessKeyCapture(UiSystem& ui, UiContextHandle context, uint32_t keyCode, bool pressed,
                                                bool modalBarrierActive) noexcept;
    static void SetNextSourceSequence(UiSystem& ui, UiContextHandle context, uint64_t sequence) noexcept;
    [[nodiscard]] static bool GetContextViewport(const UiSystem& ui, UiContextHandle context, int32_t& outWidth,
                                                 int32_t& outHeight, float& outDpr, uint64_t& outLayoutVersion) noexcept;
    static void FlushContextUpdate(UiSystem& ui, UiContextHandle context) noexcept;
    [[nodiscard]] static UiElementHandle RegisterElementHandle(UiSystem& ui, UiContextHandle context,
                                                               Rml::Element* element) noexcept;
    [[nodiscard]] static bool IsElementVisibleChain(Rml::Element* element) noexcept;
    [[nodiscard]] static UiRectI ReadElementBorderRect(Rml::Element* element) noexcept;
    static void ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept;
};

} // namespace nova::ui
