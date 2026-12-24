#include "ui_window_stack.hpp"

#include <math.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <utility>

#include "../internal/ui_window_stack_bridge.hpp"
#include "sequence/array.hpp"
#include "sequence/fixed_array.hpp"
#include "text/string.hpp"

namespace nova::ui {

namespace {

constexpr uint32_t kMaxScrollEntriesPerWindow = 8u;
constexpr uint32_t kMaxTrackedPointers = 8u;
constexpr uint32_t kMaxRequiredHitTargets = 8u;
constexpr uint32_t kMaxInvalidationQueue = 8u;
constexpr uint32_t kMaxActionQueue = 64u;
constexpr uint32_t kMaxStepDedup = 64u;
constexpr uint32_t kMaxStackObservers = 8u;
constexpr uint32_t kMaxRenderingStackDepth = 8u;

UiWindowStack* g_renderingStacks[kMaxRenderingStackDepth]{};
uint32_t g_renderingStackDepth = 0u;

struct StackObserverEntry {
    void* userData = nullptr;
    UiWindowStackObserverFn fn = nullptr;
};

[[nodiscard]] Error MakeStackError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("UI.WindowStack"), StringView(message), position};
}

// Guards against std::string(nullptr, 0) UB when converting empty/null StringView to Rml::String.
[[nodiscard]] Rml::String MakeRmlString(StringView sv) noexcept {
    if (sv.Data() == nullptr || sv.Size() == 0u) {
        return Rml::String();
    }
    return Rml::String(sv.Data(), sv.Size());
}

[[nodiscard]] uint32_t BumpGen(uint32_t gen) noexcept {
    const uint32_t next = gen + 1u;
    return next == 0u ? 1u : next;
}

[[nodiscard]] uint64_t EncodeWindowTargetId(uint32_t stackGen, uint32_t slotIdx, uint32_t windowGen) noexcept {
    // Non-zero 64-bit UI target ID compatible with C14 InputRouter (0 = game surface).
    const uint64_t high = (static_cast<uint64_t>(stackGen & 0xFFFFu) << 48u) |
                          (static_cast<uint64_t>((slotIdx + 1u) & 0xFFFFu) << 32u);
    const uint64_t low = static_cast<uint64_t>(windowGen == 0u ? 1u : windowGen);
    return high | low;
}

[[nodiscard]] UiBridgeTextureInvalidationReason MapBridgeInvalidationReason(
    UiTextureInvalidationReason reason) noexcept {
    switch (reason) {
        case UiTextureInvalidationReason::LocaleChanged:
        case UiTextureInvalidationReason::ThemeChanged:
            return UiBridgeTextureInvalidationReason::LocaleChanged;
        case UiTextureInvalidationReason::FontChanged:
            return UiBridgeTextureInvalidationReason::FontChanged;
        case UiTextureInvalidationReason::WindowClosed:
        case UiTextureInvalidationReason::StackCleared:
        case UiTextureInvalidationReason::StackShutdown:
        default:
            return UiBridgeTextureInvalidationReason::DocumentClosed;
    }
}

[[nodiscard]] const char* ModalityAttrValue(UiInputModality modality) noexcept {
    switch (modality) {
        case UiInputModality::Gamepad:
            return "gamepad";
        case UiInputModality::Touch:
            return "touch";
        case UiInputModality::KeyboardMouse:
        default:
            return "kbm";
    }
}

[[nodiscard]] bool IsInteractiveTag(const Rml::String& tag) noexcept {
    return tag == "button" || tag == "input" || tag == "select" || tag == "textarea" || tag == "a";
}

[[nodiscard]] bool IsElementVisibleAndInteractiveChain(Rml::Element* element) noexcept {
    if (element == nullptr || !UiWindowStackBridge::IsElementVisibleChain(element)) {
        return false;
    }
    Rml::Element* cur = element;
    while (cur != nullptr) {
        const auto& cv = cur->GetComputedValues();
        if (cv.opacity() <= 0.0f) {
            return false;
        }
        cur = cur->GetParentNode();
    }
    if (element->GetComputedValues().pointer_events() == Rml::Style::PointerEvents::None) {
        return false;
    }
    return true;
}

[[nodiscard]] bool IsPointClippedByAncestorsOrViewport(Rml::Element* element, int32_t x, int32_t y, int32_t vpW,
                                                       int32_t vpH) noexcept {
    if (element == nullptr) {
        return true;
    }
    if (vpW > 0 && vpH > 0) {
        if (x < 0 || y < 0 || x >= vpW || y >= vpH) {
            return true;
        }
    }
    Rml::Rectanglei rmlClip{};
    if (Rml::ElementUtilities::GetClippingRegion(element, rmlClip)) {
        if (!rmlClip.Contains(Rml::Vector2i(x, y))) {
            return true;
        }
    }
    Rml::Element* cur = element->GetParentNode();
    while (cur != nullptr) {
        const auto& cv = cur->GetComputedValues();
        const bool clipX = cv.overflow_x() != Rml::Style::Overflow::Visible;
        const bool clipY = cv.overflow_y() != Rml::Style::Overflow::Visible;
        if (clipX || clipY) {
            const Rml::Vector2f padPos = cur->GetAbsoluteOffset(Rml::BoxArea::Padding);
            const Rml::Vector2f padSize = cur->GetBox().GetSize(Rml::BoxArea::Padding);
            if (padSize.x > 0.0f && padSize.y > 0.0f) {
                const float fx = static_cast<float>(x);
                const float fy = static_cast<float>(y);
                if (clipX && (fx < padPos.x || fx >= padPos.x + padSize.x)) {
                    return true;
                }
                if (clipY && (fy < padPos.y || fy >= padPos.y + padSize.y)) {
                    return true;
                }
            }
        }
        cur = cur->GetParentNode();
    }
    return false;
}

[[nodiscard]] bool IsElementFocusable(Rml::Element* element) noexcept {
    if (element == nullptr) {
        return false;
    }
    if (!UiWindowStackBridge::IsElementVisibleChain(element)) {
        return false;
    }
    if (element->HasAttribute("disabled")) {
        return false;
    }
    if (element->GetComputedValues().focus() == Rml::Style::Focus::None) {
        return false;
    }
    return true;
}

[[nodiscard]] bool IsElementDescendantOrSelf(const Rml::Element* ancestor, const Rml::Element* node) noexcept {
    if (ancestor == nullptr || node == nullptr) {
        return false;
    }
    const Rml::Element* cur = node;
    while (cur != nullptr) {
        if (cur == ancestor) {
            return true;
        }
        cur = cur->GetParentNode();
    }
    return false;
}

[[nodiscard]] bool IsElementInDocumentFast(const Rml::ElementDocument* doc, const Rml::Element* target) noexcept {
    if (doc == nullptr || target == nullptr) {
        return false;
    }
    if (target == doc) {
        return true;
    }
    if (target->GetOwnerDocument() != doc) {
        return false;
    }
    return IsElementDescendantOrSelf(doc, target);
}

enum class FocusCandidateKind : uint8_t {
    None = 0,
    Saved = 1,
    Default = 2,
    FirstFocusable = 3,
    WindowRoot = 4,
};

struct FocusResolution {
    Rml::Element* element = nullptr;
    FocusCandidateKind kind = FocusCandidateKind::None;
};

[[nodiscard]] Rml::Element* FindFirstFocusableDescendant(Rml::ElementDocument* doc, AllocatorContext allocator,
                                                         uint64_t& fullTreeScanCounter) noexcept {
    if (doc == nullptr) {
        return nullptr;
    }
    ++fullTreeScanCounter;
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(64u)) {
        return nullptr;
    }
    Rml::Element* firstInteractive = nullptr;
    (void)stack.TryPushBack(doc);
    while (!stack.IsEmpty()) {
        Rml::Element* cur = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (cur == nullptr) {
            continue;
        }
        if (cur != doc) {
            const Rml::String& tag = cur->GetTagName();
            if (tag == "#text") {
                continue;
            }
            if (IsElementFocusable(cur)) {
                if (cur->HasAttribute("autofocus")) {
                    return cur;
                }
                const bool interactive =
                    IsInteractiveTag(tag) || cur->HasAttribute("data-event-click") || cur->HasAttribute("tabindex");
                if (interactive && firstInteractive == nullptr) {
                    firstInteractive = cur;
                }
            }
        }
        const int childCount = cur->GetNumChildren(false);
        for (int i = childCount - 1; i >= 0; --i) {
            Rml::Element* child = cur->GetChild(i);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 32u)) {
                        break;
                    }
                }
                (void)stack.TryPushBack(child);
            }
        }
    }
    return firstInteractive;
}

[[nodiscard]] Rml::Element* FindElementByIdSafe(Rml::ElementDocument* doc, StringView id) noexcept {
    if (doc == nullptr || id.IsEmpty()) {
        return nullptr;
    }
    return doc->GetElementById(MakeRmlString(id));
}

void AssignElementId(const Rml::Element* el, UiFixedText<64>& outId) noexcept {
    outId.Clear();
    if (el == nullptr) {
        return;
    }
    const Rml::String& id = el->GetId();
    if (!id.empty()) {
        outId.Assign(StringView(id.c_str(), id.size()));
    }
}

void AssignNearestElementId(const Rml::Element* el, UiFixedText<64>& outId) noexcept {
    outId.Clear();
    const Rml::Element* cur = el;
    while (cur != nullptr) {
        const Rml::String& id = cur->GetId();
        if (!id.empty()) {
            outId.Assign(StringView(id.c_str(), id.size()));
            return;
        }
        cur = cur->GetParentNode();
    }
}

void FormatZIndex(int32_t value, char (&buf)[16]) noexcept {
    (void)snprintf(buf, sizeof(buf), "%d", static_cast<int>(value));
}

[[nodiscard]] bool IsValidUtf8NoNul(StringView s) noexcept {
    const char* p = s.Data();
    const size_t n = s.Size();
    if (n == 0u) {
        return true;
    }
    if (p == nullptr) {
        return false;
    }
    size_t i = 0u;
    while (i < n) {
        const uint8_t b0 = static_cast<uint8_t>(p[i]);
        if (b0 == 0x00u) {
            return false;
        }
        if (b0 <= 0x7Fu) {
            ++i;
            continue;
        }
        if (b0 >= 0xC2u && b0 <= 0xDFu) {
            if (i + 1u >= n) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(p[i + 1u]);
            if ((b1 & 0xC0u) != 0x80u) {
                return false;
            }
            i += 2u;
            continue;
        }
        if (b0 >= 0xE0u && b0 <= 0xEFu) {
            if (i + 2u >= n) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(p[i + 1u]);
            const uint8_t b2 = static_cast<uint8_t>(p[i + 2u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u) {
                return false;
            }
            if (b0 == 0xE0u && b1 < 0xA0u) {
                return false;
            }
            if (b0 == 0xEDu && b1 >= 0xA0u) {
                return false;
            }
            i += 3u;
            continue;
        }
        if (b0 >= 0xF0u && b0 <= 0xF4u) {
            if (i + 3u >= n) {
                return false;
            }
            const uint8_t b1 = static_cast<uint8_t>(p[i + 1u]);
            const uint8_t b2 = static_cast<uint8_t>(p[i + 2u]);
            const uint8_t b3 = static_cast<uint8_t>(p[i + 3u]);
            if ((b1 & 0xC0u) != 0x80u || (b2 & 0xC0u) != 0x80u || (b3 & 0xC0u) != 0x80u) {
                return false;
            }
            if (b0 == 0xF0u && b1 < 0x90u) {
                return false;
            }
            if (b0 == 0xF4u && b1 > 0x8Fu) {
                return false;
            }
            i += 4u;
            continue;
        }
        return false;
    }
    return true;
}

[[nodiscard]] bool AppendToArena(Array<char>& arena, StringView src, size_t& outOffset, size_t& outLen) noexcept {
    outOffset = arena.Size();
    outLen = src.Size();
    if (outLen == 0u) {
        return true;
    }
    if (src.Data() == nullptr) {
        return false;
    }
    const size_t needed = outOffset + outLen;
    if (needed < outOffset) {
        return false;
    }
    if (needed > arena.Capacity()) {
        size_t nextCap = arena.Capacity() == 0u ? 128u : arena.Capacity() * 2u;
        while (nextCap < needed) {
            if (nextCap > (static_cast<size_t>(-1) / 2u)) {
                nextCap = needed;
                break;
            }
            nextCap *= 2u;
        }
        if (!arena.Reserve(nextCap)) {
            return false;
        }
    }
    for (size_t i = 0u; i < outLen; ++i) {
        (void)arena.TryPushBack(src.Data()[i]);
    }
    return true;
}

// Injection-free plain text assignment: removes all existing child nodes and inserts a literal
// Rml::ElementText node via CreateTextNode without running the RML/XML parser.
void SetElementPlainText(Rml::ElementDocument* doc, Rml::Element* el, StringView utf8Text) noexcept {
    if (el == nullptr) {
        return;
    }
    if (el->GetTagName() == "#text") {
        if (Rml::ElementText* textEl = rmlui_dynamic_cast<Rml::ElementText*>(el); textEl != nullptr) {
            textEl->SetText(MakeRmlString(utf8Text));
        }
        return;
    }
    while (el->GetNumChildren(true) > 0) {
        Rml::Element* child = el->GetChild(el->GetNumChildren(true) - 1);
        if (child == nullptr) {
            break;
        }
        Rml::ElementPtr removed = el->RemoveChild(child);
        removed.reset();
    }
    if (utf8Text.Data() != nullptr && utf8Text.Size() > 0u && doc != nullptr) {
        Rml::ElementPtr textNode = doc->CreateTextNode(MakeRmlString(utf8Text));
        if (textNode) {
            (void)el->AppendChild(std::move(textNode));
        }
    }
}

[[nodiscard]] bool ReadElementLocaleKey(const Rml::Element* el, UiFixedText<128>& outKey) noexcept {
    outKey.Clear();
    if (el == nullptr) {
        return false;
    }
    static constexpr const char* kAttrNames[3] = {"data-l10n", "data-loc-key", "data-i18n"};
    for (uint32_t i = 0u; i < 3u; ++i) {
        if (el->HasAttribute(kAttrNames[i])) {
            const Rml::String val = el->GetAttribute<Rml::String>(kAttrNames[i], Rml::String());
            if (!val.empty()) {
                outKey.Assign(StringView(val.c_str(), val.size()));
                return true;
            }
        }
    }
    return false;
}

// Safely unpacks Rml::Variant into UiActionArg without misaligned 8-byte GetReference<double/int64_t>
// in locked RmlUi 6.1 Variant.inl on 32-bit wasm32.
void DecodeRmlVariantArg(const Rml::Variant& v, UiActionArg& outArg) noexcept {
    outArg = UiActionArg{};
    switch (v.GetType()) {
        case Rml::Variant::BOOL:
            outArg.type = UiActionArgType::Bool;
            outArg.boolValue = v.Get<bool>();
            break;
        case Rml::Variant::BYTE:
        case Rml::Variant::CHAR:
        case Rml::Variant::INT:
            outArg.type = UiActionArgType::Int64;
            outArg.intValue = static_cast<int64_t>(v.Get<int>());
            break;
        case Rml::Variant::UINT:
            outArg.type = UiActionArgType::Int64;
            outArg.intValue = static_cast<int64_t>(v.Get<unsigned int>());
            break;
        case Rml::Variant::INT64:
        case Rml::Variant::UINT64: {
            const Rml::String s = v.Get<Rml::String>();
            char* endPtr = nullptr;
            const long long parsed = strtoll(s.c_str(), &endPtr, 10);
            outArg.type = UiActionArgType::Int64;
            outArg.intValue = static_cast<int64_t>(parsed);
            break;
        }
        case Rml::Variant::FLOAT: {
            const double dv = static_cast<double>(v.Get<float>());
            if (!isfinite(dv)) {
                break;
            }
            const double rounded = floor(dv);
            if (dv == rounded && dv >= -9007199254740992.0 && dv <= 9007199254740992.0) {
                outArg.type = UiActionArgType::Int64;
                outArg.intValue = static_cast<int64_t>(dv);
                outArg.floatValue = dv;
            } else {
                outArg.type = UiActionArgType::Float64;
                outArg.floatValue = dv;
            }
            break;
        }
        case Rml::Variant::DOUBLE: {
            const Rml::String s = v.Get<Rml::String>();
            char* endPtr = nullptr;
            const double dv = strtod(s.c_str(), &endPtr);
            if (!isfinite(dv)) {
                break;
            }
            const double rounded = floor(dv);
            if (dv == rounded && dv >= -9007199254740992.0 && dv <= 9007199254740992.0) {
                outArg.type = UiActionArgType::Int64;
                outArg.intValue = static_cast<int64_t>(dv);
                outArg.floatValue = dv;
            } else {
                outArg.type = UiActionArgType::Float64;
                outArg.floatValue = dv;
            }
            break;
        }
        case Rml::Variant::STRING: {
            const Rml::String s = v.Get<Rml::String>();
            outArg.type = UiActionArgType::Text;
            outArg.textValue.Assign(StringView(s.c_str(), s.size()));
            break;
        }
        default:
            break;
    }
}

Rml::Element* NextWindowNode(Rml::Element* root, Rml::Element* node) noexcept {
    if (node->GetNumChildren(false) != 0) return node->GetChild(0);
    while (node != root && node->GetNextSibling() == nullptr) node = node->GetParentNode();
    return node == root ? nullptr : node->GetNextSibling();
}

// Only visible text of explicitly required hit targets is mandatory.
// Measure via RmlUi's computed face, direction and scale. Empty/icon-only
// targets and elements without a configured text face do not request glyphs.
[[nodiscard]] bool RequiredLabelAvailable(Rml::Element* root, const DynamicGlyphAtlas& atlas) noexcept {
    const uint64_t before = atlas.Stats().placeholderFallbackCount;
    for (Rml::Element* node = root; node != nullptr; node = NextWindowNode(root, node)) {
        if (auto* text = rmlui_dynamic_cast<Rml::ElementText*>(node)) {
            if (!text->GetText().empty() && text->GetFontFaceHandle() &&
                UiWindowStackBridge::IsElementVisibleChain(text)) {
                (void)Rml::ElementUtilities::GetStringWidth(text, text->GetText());
                if (atlas.Stats().placeholderFallbackCount != before) return false;
            }
        }
    }
    return true;
}

// Verifies an element in a live or isolated candidate document with full IsHitTarget semantics:
// visible ancestor chain, opacity > 0, pointer-events != none, non-empty border rect,
// unclipped center inside viewport & ancestor overflow clips, and actual GetElementAtPoint hit.
[[nodiscard]] bool VerifyElementHitTargetInDoc(Rml::Context* rmlCtx, Rml::ElementDocument* doc, Rml::Element* el,
                                               int32_t vpW, int32_t vpH, const DynamicGlyphAtlas* atlas = nullptr,
                                               bool* missingLabel = nullptr) noexcept {
    if (rmlCtx == nullptr || doc == nullptr || el == nullptr) {
        return false;
    }
    const bool wasDocVisible = doc->IsVisible();
    if (!wasDocVisible) {
        doc->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Visible));
        doc->UpdateDocument();
    }

    bool ok = false;
    if (IsElementVisibleAndInteractiveChain(el)) {
        const UiRectI r = UiWindowStackBridge::ReadElementBorderRect(el);
        if (!r.IsEmpty()) {
            const int32_t cx = r.CenterX();
            const int32_t cy = r.CenterY();
            if (!IsPointClippedByAncestorsOrViewport(el, cx, cy, vpW, vpH)) {
                Rml::Element* hit =
                    rmlCtx->GetElementAtPoint(Rml::Vector2f(static_cast<float>(cx), static_cast<float>(cy)), nullptr, doc);
                if (hit != nullptr && IsElementDescendantOrSelf(el, hit)) {
                    ok = true;
                }
            }
        }
    }

    if (ok && atlas && missingLabel) *missingLabel = !RequiredLabelAvailable(el, *atlas);
    if (!wasDocVisible) {
        doc->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Hidden));
        doc->UpdateDocument();
    }
    return ok;
}

struct ScrollRecord {
    bool used = false;
    UiFixedText<64> elementId{};
    float scrollLeft = 0.0f;
    float scrollTop = 0.0f;
};

struct BackgroundPointerRecord {
    bool active = false;
    bool canceled = false;
    UiPointerId pointerId = 0u;
    uint64_t downInteractionGen = 0u;
    uint64_t downSurfaceVersion = 0u;
    uint64_t downWorldKey = 0u;
};

// Dynamically allocated ONLY while a slot is Preparing/Active/Closing; freed to nullptr on Idle
// so an empty UiWindowStack holds zero per-slot memory!
struct WindowSlot {
    UiWindowState state = UiWindowState::Idle;
    uint32_t generation = 1u;
    uint32_t documentGeneration = 1u;
    uint64_t requestSeq = 0u;
    uint64_t closeRequestSeq = 0u;
    uint64_t documentVersion = 0u;
    uint64_t targetId = 0u;

    UiFixedText<64> windowId{};
    UiWindowMode mode = UiWindowMode::Overlay;
    UiSceneTransitionPolicy sceneTransitionPolicy = UiSceneTransitionPolicy::CloseOnSceneChange;
    UiInterruptionPolicy interruptionPolicy = UiInterruptionPolicy::PreserveState;
    uint64_t sceneEpoch = 0u;
    bool isHudLayer = false;
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
    bool visible = false;
    bool hiddenBySceneTransition = false;
    bool pausedByInterruption = false;
    bool acceptingActions = false;
    bool subscriptionsActive = false;

    // Queued reopen link when created while an older instance with same windowId is Closing.
    bool waitingForOldClose = false;
    bool autoActivateOnOldClose = false;
    bool payloadReady = false;
    uint32_t waitCloseSlot = 0u;
    uint32_t waitCloseGen = 0u;

    bool isInlineRml = false;
    UiFixedText<128> rmlPath{};
    String inlineRml;
    bool hasCustomStyle = false;
    bool isInlineStyle = false;
    UiFixedText<128> stylePath{};
    String inlineStyle;

    UiFixedText<64> defaultFocusElementId{};
    UiFixedText<64> backdropElementId{};
    UiFixedText<64> savedFocusElementId{};
    bool savedFocusWasRoot = false;

    FixedArray<UiFixedText<64>, kMaxRequiredHitTargets> requiredHitIds{};
    uint32_t requiredHitCount = 0u;

    float savedScrollLeft = 0.0f;
    float savedScrollTop = 0.0f;
    FixedArray<ScrollRecord, kMaxScrollEntriesPerWindow> trackedScrolls{};

    Rml::ElementDocument* document = nullptr;
    Rml::ElementDocument* candidateDocument = nullptr;
    Rml::SharedPtr<Rml::StyleSheetContainer> candidateSheet{};

    explicit WindowSlot(AllocatorContext alloc) noexcept : inlineRml(alloc), inlineStyle(alloc) {}
};

// Dynamically allocated ONLY during an active BeginLocaleRefresh transaction; freed immediately on commit/rollback.
struct StagedRefreshSlot {
    bool active = false;
    uint32_t slotIndex = 0u;
    uint32_t expectedWindowGen = 0u;
    uint32_t expectedDocGen = 0u;
    uint64_t expectedDocVersion = 0u;
    bool replaceDocument = false;
    bool replaceStyle = false;
    bool newIsInlineRml = false;
    UiFixedText<128> newRmlPath{};
    String newInlineRml;
    bool newIsInlineStyle = false;
    UiFixedText<128> newStylePath{};
    String newInlineStyle;
    FixedArray<UiFixedText<64>, kMaxRequiredHitTargets> requiredHitIds{};
    uint32_t requiredHitCount = 0u;
    Rml::ElementDocument* candidateDoc = nullptr;
    Rml::SharedPtr<Rml::StyleSheetContainer> candidateSheet{};

    explicit StagedRefreshSlot(AllocatorContext alloc) noexcept : newInlineRml(alloc), newInlineStyle(alloc) {}
};

struct DynamicField {
    UiFixedText<64> name{};
    UiFieldType kind = UiFieldType::Int32;
    bool declaredOnly = false;
    int32_t intValue = 0;
    float floatValue = 0.0f;
    bool boolValue = false;
    String textValue;
    bool hasLocaleKey = false;
    UiFixedText<128> localeKey{};

    explicit DynamicField(AllocatorContext alloc) noexcept : textValue(alloc) {}
};

struct DynamicAction {
    UiFixedText<64> actionName{};
    uint32_t actionId = 0u;
    UiWindowStackImpl* owner = nullptr;
};

struct DynamicModel {
    UiFixedText<64> name{};
    Rml::DataModelConstructor constructor{};
    Rml::DataModelHandle handle{};
    Array<DynamicField*> fields;
    Array<DynamicAction*> actions;

    explicit DynamicModel(AllocatorContext alloc) noexcept : fields(alloc), actions(alloc) {}
};

struct StepDedupKey {
    uint64_t targetTick = 0u;
    UiFixedText<64> windowId{};
    UiFixedText<64> actionName{};
    UiFixedText<64> sourceElementId{};
};

struct PendingElementLocaleUpdate {
    Rml::ElementDocument* doc = nullptr;
    Rml::Element* element = nullptr;
    size_t textOffset = 0u;
    size_t textLen = 0u;
    bool isCandidateDoc = false;
};

struct PendingFieldLocaleUpdate {
    DynamicModel* model = nullptr;
    DynamicField* field = nullptr;
    size_t textOffset = 0u;
    size_t textLen = 0u;
};

// ---- Theme, Toast, Tab, and Modal Confirm Guard Internal Types (lazily allocated) ----

constexpr uint32_t kMaxRegisteredThemes = 32u;
constexpr uint32_t kMaxTokensPerTheme = 128u;
constexpr uint32_t kMaxToastVisibleLimit = 8u;
constexpr uint32_t kMaxToastQueueLimit = 64u;
constexpr uint32_t kMaxTabsPerGroup = 16u;
constexpr uint32_t kMaxTabGroups = 32u;
constexpr uint32_t kMaxConfirmGuards = 8u;

[[nodiscard]] bool IsValidThemeTokenName(StringView name) noexcept {
    if (name.IsEmpty() || name.Size() >= 64u) {
        return false;
    }
    for (size_t i = 0u; i < name.Size(); ++i) {
        const char c = name.Data()[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                        c == '_' || c == '-';
        if (!ok) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsValidThemeToken(const UiThemeToken& token) noexcept {
    if (!IsValidThemeTokenName(token.name.View())) {
        return false;
    }
    switch (token.kind) {
        case UiThemeTokenKind::Color:
            return true;
        case UiThemeTokenKind::SpacingPx:
            return isfinite(token.floatValue) && token.floatValue >= 0.0f && token.floatValue <= 4096.0f;
        case UiThemeTokenKind::FontScale:
            return isfinite(token.floatValue) && token.floatValue >= 0.25f && token.floatValue <= 8.0f;
    }
    return false;
}

void FormatThemeColorHex(UiThemeColor c, char (&buf)[16]) noexcept {
    (void)snprintf(buf, sizeof(buf), "#%02x%02x%02x%02x", static_cast<unsigned>(c.r), static_cast<unsigned>(c.g),
                   static_cast<unsigned>(c.b), static_cast<unsigned>(c.a));
}

void FormatThemePx(float px, char (&buf)[32]) noexcept {
    const float rounded = roundf(px);
    if (fabsf(px - rounded) < 0.001f) {
        (void)snprintf(buf, sizeof(buf), "%dpx", static_cast<int>(rounded));
    } else {
        (void)snprintf(buf, sizeof(buf), "%.2fpx", static_cast<double>(px));
    }
}

void SetElementVisiblePreservingDisplay(Rml::ElementDocument* doc, Rml::Element* el, bool visible) noexcept {
    if (doc == nullptr || el == nullptr) {
        return;
    }
    if (!visible) {
        if (el->GetComputedValues().display() != Rml::Style::Display::None && !el->HasAttribute("__nova_prev_display")) {
            if (const Rml::Property* localDisp = el->GetLocalProperty(Rml::PropertyId::Display); localDisp != nullptr) {
                const Rml::String prev = localDisp->ToString();
                if (!prev.empty() && prev != "none") {
                    el->SetAttribute("__nova_prev_display", prev);
                }
            }
        }
        el->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
        doc->UpdateDocument();
    } else {
        if (el->HasAttribute("__nova_prev_display")) {
            const Rml::String prev = el->GetAttribute<Rml::String>("__nova_prev_display", Rml::String());
            el->RemoveAttribute("__nova_prev_display");
            if (!prev.empty() && prev != "none") {
                el->SetProperty("display", prev);
            } else {
                el->RemoveProperty(Rml::PropertyId::Display);
            }
        } else {
            el->RemoveProperty(Rml::PropertyId::Display);
        }
        doc->UpdateDocument();
        if (el->GetComputedValues().display() == Rml::Style::Display::None) {
            el->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::Block));
            doc->UpdateDocument();
        }
    }
}

[[nodiscard]] Rml::Element* FindFirstFocusableInSubtree(Rml::Element* root, AllocatorContext allocator,
                                                        uint64_t& scanCounter) noexcept {
    if (root == nullptr) {
        return nullptr;
    }
    ++scanCounter;
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(32u)) {
        return nullptr;
    }
    Rml::Element* firstInteractive = nullptr;
    (void)stack.TryPushBack(root);
    while (!stack.IsEmpty()) {
        Rml::Element* cur = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (cur == nullptr) {
            continue;
        }
        if (cur != root) {
            const Rml::String& tag = cur->GetTagName();
            if (tag == "#text") {
                continue;
            }
            if (IsElementFocusable(cur)) {
                if (cur->HasAttribute("autofocus")) {
                    return cur;
                }
                const bool interactive =
                    IsInteractiveTag(tag) || cur->HasAttribute("data-event-click") || cur->HasAttribute("tabindex");
                if (interactive && firstInteractive == nullptr) {
                    firstInteractive = cur;
                }
            }
        }
        const int childCount = cur->GetNumChildren(false);
        for (int i = childCount - 1; i >= 0; --i) {
            Rml::Element* child = cur->GetChild(i);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 16u)) {
                        break;
                    }
                }
                (void)stack.TryPushBack(child);
            }
        }
    }
    return firstInteractive;
}

struct ThemeEntry {
    UiFixedText<64> themeId{};
    Array<UiThemeToken> tokens;
    bool applyStylesheet = false;
    bool isInlineStylesheet = false;
    bool verifyCriticalHitTargets = true;
    UiFixedText<128> stylesheetPath{};
    String inlineStylesheet;

    explicit ThemeEntry(AllocatorContext alloc) noexcept : tokens(alloc), inlineStylesheet(alloc) {}

    [[nodiscard]] const UiThemeToken* FindToken(StringView name) const noexcept {
        for (size_t i = 0u; i < tokens.Size(); ++i) {
            if (tokens.Data()[i].name.Equals(name)) {
                return &tokens.Data()[i];
            }
        }
        return nullptr;
    }
};

struct ThemeRuntime {
    AllocatorContext allocator{};
    Array<ThemeEntry*> themes;
    int32_t activeThemeIndex = -1;
    uint64_t themeGeneration = 0u;

    bool hasPendingSwitch = false;
    bool pendingInvalidated = false;
    int32_t stagedThemeIndex = -1;
    uint64_t stagedSurfaceVersion = 0u;
    uint64_t stagedWorldKey = 0u;
    uint64_t stagedStackMutationEpoch = 0u;
    uint64_t stagedThemeGeneration = 0u;
    Rml::SharedPtr<Rml::StyleSheetContainer> stagedSheet{};
    Rml::SharedPtr<Rml::StyleSheetContainer> activeSheet{};

    explicit ThemeRuntime(AllocatorContext alloc) noexcept : allocator(alloc), themes(alloc) {}

    ~ThemeRuntime() {
        stagedSheet.reset();
        activeSheet.reset();
        for (size_t i = 0u; i < themes.Size(); ++i) {
            ThemeEntry* entry = themes.Data()[i];
            if (entry != nullptr) {
                entry->~ThemeEntry();
                allocator.DeallocateRaw(entry, sizeof(ThemeEntry), alignof(ThemeEntry));
            }
        }
    }

    [[nodiscard]] int32_t FindThemeIndex(StringView themeId) const noexcept {
        for (size_t i = 0u; i < themes.Size(); ++i) {
            if (themes.Data()[i]->themeId.Equals(themeId)) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }
};

struct ToastItemInternal {
    UiToastEntry entry{};
    uint64_t enqueueSeq = 0u;
};

struct ToastRuntime {
    UiToastConfig config{};
    uint64_t nextToastId = 1u;
    uint64_t nextEnqueueSeq = 1u;
    Array<ToastItemInternal> visible;
    Array<ToastItemInternal> queued;
    UiToastStats stats{};

    explicit ToastRuntime(AllocatorContext alloc) noexcept : visible(alloc), queued(alloc) {}
};

struct TabEntryInternal {
    UiFixedText<64> tabId{};
    UiFixedText<64> triggerElementId{};
    UiFixedText<64> panelElementId{};
    UiFixedText<64> defaultFocusElementId{};
    UiFixedText<64> savedFocusElementId{};
    bool enabled = true;
};

struct TabGroupInternal {
    UiFixedText<64> windowId{};
    UiFixedText<64> groupId{};
    Array<TabEntryInternal> tabs;
    uint32_t activeTabIndex = 0u;
    bool wrapNavigation = true;

    explicit TabGroupInternal(AllocatorContext alloc) noexcept : tabs(alloc) {}
};

struct TabRuntime {
    AllocatorContext allocator{};
    Array<TabGroupInternal*> groups;

    explicit TabRuntime(AllocatorContext alloc) noexcept : allocator(alloc), groups(alloc) {}

    ~TabRuntime() {
        for (size_t i = 0u; i < groups.Size(); ++i) {
            TabGroupInternal* g = groups.Data()[i];
            if (g != nullptr) {
                g->~TabGroupInternal();
                allocator.DeallocateRaw(g, sizeof(TabGroupInternal), alignof(TabGroupInternal));
            }
        }
    }
};

enum class ConfirmClickAction : uint8_t {
    NotGuarded = 0,
    Block = 1,
    AllowPassThrough = 2,
    ConfirmedAutoClose = 3,
    CanceledAutoClose = 4,
};

struct ConfirmGuardEntry {
    UiWindowHandle handle{};
    UiFixedText<64> windowId{};
    UiFixedText<64> confirmElementId{};
    UiFixedText<64> cancelElementId{};
    uint64_t requestTag = 0u;
    float remainingArmSeconds = 0.0f;
    bool allowCancelBeforeArmed = true;
    bool allowBackToCancel = true;
    bool allowBackdropToCancel = false;
    bool autoCloseOnDecision = true;
    UiConfirmDialogResult result{};
};

struct ConfirmGuardRuntime {
    Array<ConfirmGuardEntry> activeGuards;
    UiConfirmDialogResult lastResult{};

    explicit ConfirmGuardRuntime(AllocatorContext alloc) noexcept : activeGuards(alloc) {}
};

[[nodiscard]] bool ValidateThemeTokensAgainstDocument(Rml::ElementDocument* doc, const ThemeEntry& theme,
                                                      AllocatorContext allocator,
                                                      ErrorCode& outErrCode) noexcept {
    outErrCode = ErrorCode::Ok;
    if (doc == nullptr) {
        return true;
    }
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(32u)) {
        outErrCode = ErrorCode::OutOfMemory;
        return false;
    }
    (void)stack.TryPushBack(doc);
    while (!stack.IsEmpty()) {
        Rml::Element* el = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (el == nullptr) {
            continue;
        }
        struct AttrCheck {
            const char* attr;
            UiThemeTokenKind expectedKind;
        };
        static constexpr AttrCheck kChecks[5] = {
            {"data-theme-color", UiThemeTokenKind::Color},
            {"data-theme-bg", UiThemeTokenKind::Color},
            {"data-theme-padding", UiThemeTokenKind::SpacingPx},
            {"data-theme-margin-top", UiThemeTokenKind::SpacingPx},
            {"data-theme-font-scale", UiThemeTokenKind::FontScale},
        };
        for (uint32_t k = 0u; k < 5u; ++k) {
            if (!el->HasAttribute(kChecks[k].attr)) {
                continue;
            }
            const Rml::String tokName = el->GetAttribute<Rml::String>(kChecks[k].attr, Rml::String());
            const StringView sv(tokName.c_str(), tokName.size());
            const UiThemeToken* tok = theme.FindToken(sv);
            if (tok == nullptr) {
                outErrCode = ErrorCode::NotFound;
                return false;
            }
            if (tok->kind != kChecks[k].expectedKind) {
                outErrCode = ErrorCode::IncompatibleContent;
                return false;
            }
        }
        const int childCount = el->GetNumChildren(false);
        for (int c = childCount - 1; c >= 0; --c) {
            Rml::Element* child = el->GetChild(c);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 16u)) {
                        outErrCode = ErrorCode::OutOfMemory;
                        return false;
                    }
                }
                (void)stack.TryPushBack(child);
            }
        }
    }
    return true;
}

void ApplyThemeTokensToDocument(Rml::ElementDocument* doc, const ThemeEntry& theme,
                                AllocatorContext allocator) noexcept {
    if (doc == nullptr) {
        return;
    }
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(32u)) {
        return;
    }
    (void)stack.TryPushBack(doc);
    while (!stack.IsEmpty()) {
        Rml::Element* el = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (el == nullptr) {
            continue;
        }
        if (el->HasAttribute("data-theme-color")) {
            const Rml::String tokName = el->GetAttribute<Rml::String>("data-theme-color", Rml::String());
            if (const UiThemeToken* tok = theme.FindToken(StringView(tokName.c_str(), tokName.size()));
                tok != nullptr && tok->kind == UiThemeTokenKind::Color) {
                char hexBuf[16]{};
                FormatThemeColorHex(tok->color, hexBuf);
                el->SetProperty("color", Rml::String(hexBuf));
            }
        }
        if (el->HasAttribute("data-theme-bg")) {
            const Rml::String tokName = el->GetAttribute<Rml::String>("data-theme-bg", Rml::String());
            if (const UiThemeToken* tok = theme.FindToken(StringView(tokName.c_str(), tokName.size()));
                tok != nullptr && tok->kind == UiThemeTokenKind::Color) {
                char hexBuf[16]{};
                FormatThemeColorHex(tok->color, hexBuf);
                el->SetProperty("background-color", Rml::String(hexBuf));
            }
        }
        if (el->HasAttribute("data-theme-padding")) {
            const Rml::String tokName = el->GetAttribute<Rml::String>("data-theme-padding", Rml::String());
            if (const UiThemeToken* tok = theme.FindToken(StringView(tokName.c_str(), tokName.size()));
                tok != nullptr && tok->kind == UiThemeTokenKind::SpacingPx) {
                char pxBuf[32]{};
                FormatThemePx(tok->floatValue, pxBuf);
                el->SetProperty("padding", Rml::String(pxBuf));
            }
        }
        if (el->HasAttribute("data-theme-margin-top")) {
            const Rml::String tokName = el->GetAttribute<Rml::String>("data-theme-margin-top", Rml::String());
            if (const UiThemeToken* tok = theme.FindToken(StringView(tokName.c_str(), tokName.size()));
                tok != nullptr && tok->kind == UiThemeTokenKind::SpacingPx) {
                char pxBuf[32]{};
                FormatThemePx(tok->floatValue, pxBuf);
                el->SetProperty("margin-top", Rml::String(pxBuf));
            }
        }
        if (el->HasAttribute("data-theme-font-scale")) {
            const Rml::String tokName = el->GetAttribute<Rml::String>("data-theme-font-scale", Rml::String());
            if (const UiThemeToken* tok = theme.FindToken(StringView(tokName.c_str(), tokName.size()));
                tok != nullptr && tok->kind == UiThemeTokenKind::FontScale) {
                float basePx = 20.0f;
                if (el->HasAttribute("data-base-font-px")) {
                    const Rml::String baseStr = el->GetAttribute<Rml::String>("data-base-font-px", Rml::String());
                    char* endPtr = nullptr;
                    const float parsed = strtof(baseStr.c_str(), &endPtr);
                    if (endPtr != baseStr.c_str() && isfinite(parsed) && parsed > 0.0f) {
                        basePx = parsed;
                    }
                }
                char pxBuf[32]{};
                FormatThemePx(basePx * tok->floatValue, pxBuf);
                el->SetProperty("font-size", Rml::String(pxBuf));
            }
        }
        const int childCount = el->GetNumChildren(false);
        for (int c = childCount - 1; c >= 0; --c) {
            Rml::Element* child = el->GetChild(c);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 16u)) {
                        break;
                    }
                }
                (void)stack.TryPushBack(child);
            }
        }
    }
}

} // namespace

struct UiWindowStackImpl {
    AllocatorContext allocator{};
    UiSystem* ui = nullptr;
    UiContextHandle context{};
    UiWindowStackCallbacks callbacks{};
    UiLocaleResolver localeResolver{};
    bool initialized = false;
    uint32_t stackGeneration = 1u;
    uint64_t interactionGeneration = 1u;
    uint64_t surfaceVersion = 1u;
    uint64_t worldKey = 1u;
    uint64_t dispatchWorldKey = 1u;
    uint64_t dispatchTargetTick = 0u;
    uint64_t dispatchEntityRef = 0u;
    uint64_t nextActionSequence = 1u;
    uint64_t stackMutationEpoch = 1u;
    uint64_t nextRequestSeq = 0u;
    uint64_t nextCloseRequestSeq = 0u;
    uint64_t nextDocumentVersion = 0u;
    uint64_t textureInvalidationEpoch = 0u;
    bool deferBeginHitValidation = false;
    bool suppressCommitTextureInvalidation = false;

    // Cross-scene transition & OS/system interruption state.
    uint64_t currentSceneEpoch = 0u;
    uint64_t pendingSceneEpoch = 0u;
    bool inSceneTransition = false;
    UiFixedText<64> preTransitionFocusedWindowId{};
    uint32_t interruptionDepth = 0u;
    UiInterruptionReason lastInterruptionReason = UiInterruptionReason::AppBackground;
    UiFixedText<64> preInterruptionFocusedWindowId{};

    [[nodiscard]] uint64_t EffectiveSceneEpoch() const noexcept {
        return inSceneTransition ? pendingSceneEpoch : currentSceneEpoch;
    }

    // On-demand slot pointers (nullptr when Idle -> zero per-slot memory on empty stack!).
    // Slot & document generations stay persistent across frees so stale handles are always caught.
    FixedArray<WindowSlot*, UiWindowStack::kMaxWindowStackDepth> slotPtrs{};
    FixedArray<uint32_t, UiWindowStack::kMaxWindowStackDepth> slotGenerations{};
    FixedArray<uint32_t, UiWindowStack::kMaxWindowStackDepth> slotDocGenerations{};
    FixedArray<uint32_t, UiWindowStack::kMaxWindowStackDepth> order{};
    uint32_t count = 0u;

    // Cached modal/exclusive indices: recomputed ONLY when visible layers or window modes change!
    int32_t cachedModalBarrierIndex = -1;
    int32_t cachedExclusiveBaseIndex = 0;

    // Bounded pending reopen queue (indices into slotPtrs[] that are Preparing & waitingForOldClose).
    FixedArray<uint32_t, UiWindowStack::kMaxPendingRequests> pendingReopenSlots{};
    uint32_t pendingReopenCount = 0u;

    UiFixedText<64> focusedWindowId{};
    UiFixedText<64> focusedElementId{};
    bool focusedOnRoot = false;

    // The host key identifiers translated to RmlUi fit in one byte. Only the
    // focus that received Down may receive Up or an explicit auto-repeat.
    enum class KeyPress : uint8_t { Idle, Passed, Consumed, Canceled };
    FixedArray<KeyPress, 256u> keyPresses{};

    void CancelFocusedKeys() noexcept {
        for (auto& key : keyPresses) {
            if (key != KeyPress::Idle) key = KeyPress::Canceled;
        }
    }

    // Single-active-pointer primary press capture state.
    bool captureActive = false;
    bool captureCanceled = false;
    // Gamepad UI confirm/cancel single-shot hold debounce state (CORE-46 / GAP-46-01).
    bool gamepadConfirmHeld = false;
    bool gamepadCancelHeld = false;
    bool captureIsBackdrop = false;
    bool captureClickEligible = false;
    UiPointerId capturedPointerId = 0u;
    UiPointerId canceledPointerId = 0u;
    uint32_t capturedSlotIndex = 0u;
    uint32_t capturedWindowGen = 0u;
    uint32_t capturedDocGen = 0u;
    uint64_t capturedDocVersion = 0u;
    uint64_t capturedInteractionGen = 0u;
    uint64_t capturedSurfaceVersion = 0u;
    uint64_t capturedWorldKey = 0u;
    uint64_t capturedTargetId = 0u;
    UiFixedText<64> capturedWindowId{};
    UiFixedText<64> capturedElementId{};
    Rml::Element* capturedElementPtr = nullptr;

    // Tracks non-captured primary pointers pressed on empty background (to reject stale Up after modal pops!).
    FixedArray<BackgroundPointerRecord, kMaxTrackedPointers> bgPointers{};

    // Active locale metadata & on-demand staged checked transaction state (0 bytes when idle).
    UiFixedText<64> activeLocaleTag{};
    uint64_t activeLocaleGeneration = 0u;
    bool hasPendingRefresh = false;
    bool stagedInvalidated = false;
    bool stagedValidated = false;
    bool stagedVerifyHitTargets = true;
    uint64_t stagedSurfaceVersion = 0u;
    uint64_t stagedWorldKey = 0u;
    uint64_t stagedStackMutationEpoch = 0u;
    uint64_t stagedInteractionGen = 0u;
    UiFixedText<64> stagedLocaleTag{};
    uint64_t stagedLocaleGeneration = 0u;
    UiImeState stagedImeState{};
    StagedRefreshSlot* stagedSlots = nullptr;
    uint32_t stagedCapacity = 0u;
    uint32_t stagedCount = 0u;

    // Bounded external-texture invalidation event ring (zero heap allocations during close/pop!).
    FixedArray<UiTextureInvalidationEvent, kMaxInvalidationQueue> invalidationQueue{};
    uint32_t invalidationCount = 0u;

    // On-demand dynamic UiDataModel & UiActionEvent queues (0 bytes when unused!).
    Array<DynamicModel*> dynamicModels;
    Array<UiActionEvent> actionQueue;
    Array<StepDedupKey> stepDedup;

    // On-demand lazy pointers for theme registry, toasts, tabs, and modal confirm guard (0 bytes when unused!).
    ThemeRuntime* themeRuntime = nullptr;
    ToastRuntime* toastRuntime = nullptr;
    TabRuntime* tabRuntime = nullptr;
    ConfirmGuardRuntime* confirmRuntime = nullptr;

    // Lightweight non-owning observers (e.g. UiPresentationBridge for <nova-view> modal isolation).
    UiWindowStack* ownerStack = nullptr;
    FixedArray<StackObserverEntry, kMaxStackObservers> stackObservers{};
    uint32_t stackObserverCount = 0u;
    bool renderNovaViewActive = false;
    uint32_t renderNovaViewOrderCursor = 0u;
    uint32_t renderNovaViewElemCursor = 0u;

    UiWindowStackStats stats{};

    void NotifyStackObservers(UiWindowStackObserverEvent event, UiWindowHandle affectedWindow = {}) noexcept {
        if (stackObserverCount == 0u || ownerStack == nullptr) {
            return;
        }
        FixedArray<StackObserverEntry, kMaxStackObservers> snapshot{};
        const uint32_t n = stackObserverCount;
        for (uint32_t i = 0u; i < n; ++i) {
            snapshot[i] = stackObservers[i];
        }
        if (event == UiWindowStackObserverEvent::StackShutdown) {
            stackObserverCount = 0u;
        }
        for (uint32_t i = 0u; i < n; ++i) {
            if (snapshot[i].fn != nullptr) {
                snapshot[i].fn(snapshot[i].userData, ownerStack, event, affectedWindow);
            }
        }
    }

    explicit UiWindowStackImpl(AllocatorContext alloc) noexcept
        : allocator(alloc), dynamicModels(alloc), actionQueue(alloc), stepDedup(alloc) {
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            slotPtrs[i] = nullptr;
            slotGenerations[i] = 1u;
            slotDocGenerations[i] = 1u;
        }
    }

    [[nodiscard]] WindowSlot* AllocateWindowSlot(uint32_t slotIdx) noexcept {
        if (slotIdx >= UiWindowStack::kMaxWindowStackDepth || slotPtrs[slotIdx] != nullptr) {
            return nullptr;
        }
        void* mem = allocator.AllocateRaw(sizeof(WindowSlot), alignof(WindowSlot));
        if (mem == nullptr) {
            return nullptr;
        }
        WindowSlot* ws = ::new (mem) WindowSlot(allocator);
        ws->generation = slotGenerations[slotIdx];
        ws->documentGeneration = slotDocGenerations[slotIdx];
        slotPtrs[slotIdx] = ws;
        return ws;
    }

    [[nodiscard]] bool AllocateStagedSlots(uint32_t needed) noexcept {
        FreeStagedSlots();
        if (needed == 0u) {
            return true;
        }
        void* mem = allocator.AllocateRaw(sizeof(StagedRefreshSlot) * static_cast<size_t>(needed),
                                          alignof(StagedRefreshSlot));
        if (mem == nullptr) {
            return false;
        }
        stagedSlots = static_cast<StagedRefreshSlot*>(mem);
        stagedCapacity = needed;
        for (uint32_t i = 0u; i < needed; ++i) {
            ::new (&stagedSlots[i]) StagedRefreshSlot(allocator);
        }
        return true;
    }

    void FreeStagedSlots() noexcept {
        if (stagedSlots == nullptr) {
            stagedCapacity = 0u;
            stagedCount = 0u;
            return;
        }
        for (uint32_t i = 0u; i < stagedCapacity; ++i) {
            stagedSlots[i].~StagedRefreshSlot();
        }
        allocator.DeallocateRaw(stagedSlots, sizeof(StagedRefreshSlot) * static_cast<size_t>(stagedCapacity),
                                alignof(StagedRefreshSlot));
        stagedSlots = nullptr;
        stagedCapacity = 0u;
        stagedCount = 0u;
    }

    [[nodiscard]] Rml::Context* ResolveLiveRmlContext() noexcept {
        if (!initialized || ui == nullptr || !ui->IsInitialized() || !ui->IsContextAlive(context)) {
            return nullptr;
        }
        return UiWindowStackBridge::GetRmlContext(*ui, context);
    }

    [[nodiscard]] const Rml::Context* ResolveLiveRmlContextConst() const noexcept {
        if (!initialized || ui == nullptr || !ui->IsInitialized() || !ui->IsContextAlive(context)) {
            return nullptr;
        }
        return UiWindowStackBridge::GetRmlContextConst(*ui, context);
    }

    void EmitTextureInvalidation(UiTextureInvalidationReason reason, UiWindowHandle handle,
                                 StringView windowId) noexcept {
        ++textureInvalidationEpoch;
        ++stats.textureInvalidationCount;

        UiTextureInvalidationEvent ev{};
        ev.reason = reason;
        ev.invalidationEpoch = textureInvalidationEpoch;
        ev.localeGeneration = activeLocaleGeneration;
        ev.surfaceVersion = surfaceVersion;
        ev.worldKey = worldKey;
        ev.windowHandle = handle;
        ev.windowId.Assign(windowId);
        ev.context = context;

        if (invalidationCount < kMaxInvalidationQueue) {
            invalidationQueue[invalidationCount++] = ev;
        } else {
            for (uint32_t i = 0u; i + 1u < kMaxInvalidationQueue; ++i) {
                invalidationQueue[i] = invalidationQueue[i + 1u];
            }
            invalidationQueue[kMaxInvalidationQueue - 1u] = ev;
        }

        if (callbacks.onExternalTextureInvalidated != nullptr) {
            callbacks.onExternalTextureInvalidated(callbacks.userData, ev);
        }
        if (ui != nullptr && ui->IsInitialized()) {
            ui->NotifyExternalTextureInvalidation(rhi::TextureHandle{}, MapBridgeInvalidationReason(reason));
        }
    }

    void UpdateResourcePeaks() noexcept {
        uint32_t activeDocs = 0u;
        uint32_t activeSubs = 0u;
        uint32_t pendingReqs = 0u;
        uint32_t inFlightCand = 0u;
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            const WindowSlot* ws = slotPtrs[i];
            if (ws == nullptr) {
                continue;
            }
            if (ws->state == UiWindowState::Active || ws->state == UiWindowState::Closing) {
                if (ws->document != nullptr) {
                    ++activeDocs;
                }
            }
            if (ws->state == UiWindowState::Active && ws->subscriptionsActive) {
                ++activeSubs;
            }
            if (ws->state == UiWindowState::Preparing || ws->state == UiWindowState::Closing) {
                ++pendingReqs;
            }
            if (ws->state == UiWindowState::Preparing && ws->candidateDocument != nullptr) {
                ++inFlightCand;
            }
        }
        if (hasPendingRefresh && !stagedInvalidated && stagedSlots != nullptr) {
            for (uint32_t i = 0; i < stagedCount; ++i) {
                if (stagedSlots[i].active && stagedSlots[i].candidateDoc != nullptr) {
                    ++inFlightCand;
                }
            }
        }
        stats.activeDocuments = activeDocs;
        if (activeDocs > stats.peakActiveDocuments) {
            stats.peakActiveDocuments = activeDocs;
        }
        stats.activeSubscriptions = activeSubs;
        if (activeSubs > stats.peakActiveSubscriptions) {
            stats.peakActiveSubscriptions = activeSubs;
        }
        stats.pendingRequests = pendingReqs;
        if (pendingReqs > stats.peakPendingRequests) {
            stats.peakPendingRequests = pendingReqs;
        }
        stats.inFlightCandidateDocs = inFlightCand;
        if (inFlightCand > stats.peakInFlightCandidateDocs) {
            stats.peakInFlightCandidateDocs = inFlightCand;
        }
    }

    void RecomputeBarrierCache() noexcept {
        const int32_t oldBarrier = cachedModalBarrierIndex;
        int32_t newBarrier = -1;
        int32_t newExclusive = 0;
        for (int32_t i = static_cast<int32_t>(count) - 1; i >= 0; --i) {
            const WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(i)]];
            if (ws == nullptr || (ws->state != UiWindowState::Active && ws->state != UiWindowState::Closing) ||
                ws->hiddenBySceneTransition) {
                continue;
            }
            if (newBarrier < 0 && (ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive)) {
                newBarrier = i;
            }
            if (ws->mode == UiWindowMode::Exclusive) {
                newExclusive = i;
                break;
            }
        }
        cachedModalBarrierIndex = newBarrier;
        cachedExclusiveBaseIndex = newExclusive;
        ++stats.barrierRecomputeCount;
        if (oldBarrier != newBarrier) {
            if (callbacks.onModalBarrierChanged != nullptr) {
                callbacks.onModalBarrierChanged(callbacks.userData, newBarrier >= 0, newBarrier);
            }
            NotifyStackObservers(UiWindowStackObserverEvent::ModalBarrierChanged);
        }
    }

    [[nodiscard]] bool HasOtherHudSlot(StringView ignoreWindowId = StringView()) const noexcept {
        for (uint32_t i = 0u; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            const WindowSlot* ws = slotPtrs[i];
            if (ws == nullptr || !ws->isHudLayer) {
                continue;
            }
            if (!ignoreWindowId.IsEmpty() && ws->state == UiWindowState::Closing &&
                ws->windowId.Equals(ignoreWindowId)) {
                continue;
            }
            return true;
        }
        return false;
    }

    [[nodiscard]] bool HasActiveHudSlot() const noexcept {
        return count > 0u && slotPtrs[order[0u]] != nullptr && slotPtrs[order[0u]]->isHudLayer;
    }

    [[nodiscard]] int32_t FindOrderIndexById(StringView windowId) const noexcept {
        if (windowId.IsEmpty()) {
            return -1;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const WindowSlot* ws = slotPtrs[order[i]];
            if (ws != nullptr && (ws->state == UiWindowState::Active || ws->state == UiWindowState::Closing) &&
                ws->windowId.Equals(windowId)) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    [[nodiscard]] int32_t FindOrderIndexByDocument(const Rml::ElementDocument* doc) const noexcept {
        if (doc == nullptr) {
            return -1;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const WindowSlot* ws = slotPtrs[order[i]];
            if (ws != nullptr && ws->document == doc) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    [[nodiscard]] int32_t FindPreparingSlotById(StringView windowId) const noexcept {
        if (windowId.IsEmpty()) {
            return -1;
        }
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            const WindowSlot* ws = slotPtrs[i];
            if (ws != nullptr && ws->state == UiWindowState::Preparing && ws->windowId.Equals(windowId)) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    [[nodiscard]] int32_t FindOrderIndexByHandle(UiWindowHandle handle) const noexcept {
        if (!handle.IsValid() || handle.stackGeneration != stackGeneration ||
            handle.slot > UiWindowStack::kMaxWindowStackDepth) {
            return -1;
        }
        const uint32_t slotIdx = handle.slot - 1u;
        const WindowSlot* ws = slotPtrs[slotIdx];
        if (ws == nullptr || (ws->state != UiWindowState::Active && ws->state != UiWindowState::Closing) ||
            ws->generation != handle.generation) {
            return -1;
        }
        for (uint32_t i = 0; i < count; ++i) {
            if (order[i] == slotIdx) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    [[nodiscard]] int32_t FindPreparingSlotByHandle(UiWindowHandle handle) const noexcept {
        if (!handle.IsValid() || handle.stackGeneration != stackGeneration ||
            handle.slot > UiWindowStack::kMaxWindowStackDepth) {
            return -1;
        }
        const uint32_t slotIdx = handle.slot - 1u;
        const WindowSlot* ws = slotPtrs[slotIdx];
        if (ws != nullptr && ws->state == UiWindowState::Preparing && ws->generation == handle.generation) {
            return static_cast<int32_t>(slotIdx);
        }
        return -1;
    }

    [[nodiscard]] uint32_t FindFreeSlot() const noexcept {
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            if (slotPtrs[i] == nullptr) {
                return i;
            }
        }
        return UiWindowStack::kMaxWindowStackDepth;
    }

    void RemovePendingReopenEntry(uint32_t slotIdx) noexcept {
        for (uint32_t i = 0; i < pendingReopenCount; ++i) {
            if (pendingReopenSlots[i] == slotIdx) {
                for (uint32_t j = i; j + 1u < pendingReopenCount; ++j) {
                    pendingReopenSlots[j] = pendingReopenSlots[j + 1u];
                }
                --pendingReopenCount;
                return;
            }
        }
    }

    void CloseDocumentSafe(Rml::Context* rmlCtx, Rml::ElementDocument* doc, bool unfocus = false) noexcept {
        if (doc == nullptr) {
            return;
        }
        if (ui != nullptr && ui->IsInitialized()) {
            UiWindowStackBridge::NotifyDocumentClosing(*ui, context, doc);
        }
        if (rmlCtx != nullptr) {
            if (unfocus) {
                rmlCtx->UnfocusDocument(doc);
            }
            doc->Close();
        }
    }

    void ClearWindowSlotToIdle(uint32_t slotIdx, Rml::Context* rmlCtx) noexcept {
        if (slotIdx >= UiWindowStack::kMaxWindowStackDepth) {
            return;
        }
        WindowSlot* ws = slotPtrs[slotIdx];
        if (ws == nullptr) {
            return;
        }
        if (ws->candidateDocument != nullptr) {
            CloseDocumentSafe(rmlCtx, ws->candidateDocument, true);
            ws->candidateDocument = nullptr;
        }
        ws->candidateSheet.reset();
        if (ws->document != nullptr) {
            CloseDocumentSafe(rmlCtx, ws->document, true);
            ws->document = nullptr;
        }
        slotGenerations[slotIdx] = BumpGen(ws->generation);
        slotDocGenerations[slotIdx] = BumpGen(ws->documentGeneration);
        slotPtrs[slotIdx] = nullptr;
        ws->~WindowSlot();
        allocator.DeallocateRaw(ws, sizeof(WindowSlot), alignof(WindowSlot));
    }

    void MarkBackgroundPointersCanceled() noexcept {
        for (uint32_t i = 0; i < kMaxTrackedPointers; ++i) {
            if (bgPointers[i].active) {
                bgPointers[i].canceled = true;
            }
        }
    }

    void RecordBackgroundPointerDown(UiPointerId pointerId) noexcept {
        uint32_t freeIdx = kMaxTrackedPointers;
        for (uint32_t i = 0; i < kMaxTrackedPointers; ++i) {
            if (bgPointers[i].active && bgPointers[i].pointerId == pointerId) {
                bgPointers[i].canceled = false;
                bgPointers[i].downInteractionGen = interactionGeneration;
                bgPointers[i].downSurfaceVersion = surfaceVersion;
                bgPointers[i].downWorldKey = worldKey;
                return;
            }
            if (!bgPointers[i].active && freeIdx == kMaxTrackedPointers) {
                freeIdx = i;
            }
        }
        if (freeIdx < kMaxTrackedPointers) {
            bgPointers[freeIdx].active = true;
            bgPointers[freeIdx].canceled = false;
            bgPointers[freeIdx].pointerId = pointerId;
            bgPointers[freeIdx].downInteractionGen = interactionGeneration;
            bgPointers[freeIdx].downSurfaceVersion = surfaceVersion;
            bgPointers[freeIdx].downWorldKey = worldKey;
        }
    }

    [[nodiscard]] bool ConsumeBackgroundPointerUp(UiPointerId pointerId, bool& outWasCanceled) noexcept {
        outWasCanceled = false;
        for (uint32_t i = 0; i < kMaxTrackedPointers; ++i) {
            if (bgPointers[i].active && bgPointers[i].pointerId == pointerId) {
                outWasCanceled = bgPointers[i].canceled ||
                                 bgPointers[i].downInteractionGen != interactionGeneration ||
                                 bgPointers[i].downSurfaceVersion != surfaceVersion ||
                                 bgPointers[i].downWorldKey != worldKey;
                bgPointers[i] = BackgroundPointerRecord{};
                return true;
            }
        }
        return false;
    }

    [[nodiscard]] Result<Rml::SharedPtr<Rml::StyleSheetContainer>> ParseStyleSheet(StringView pathOrContent,
                                                                                   bool isInline) noexcept {
        StringView cssView = pathOrContent;
        if (!isInline) {
            bool loadFailed = false;
            const String* fileCss = UiWindowStackBridge::ReadVirtualFile(*ui, context, pathOrContent, &loadFailed);
            if (loadFailed || fileCss == nullptr) {
                UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
                return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Failure(
                    MakeStackError(ErrorCode::IOError, "stylesheet file missing or failed to load", 1));
            }
            cssView = fileCss->View();
        }
        if (!UiWindowStackBridge::ValidateRcssSyntax(cssView)) {
            UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
            return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Failure(
                MakeStackError(ErrorCode::CompileFailed, "malformed RCSS syntax", 2));
        }
        const uint64_t errBefore = UiWindowStackBridge::GetSystemErrorCount(*ui);
        Rml::SharedPtr<Rml::StyleSheetContainer> sheet =
            Rml::Factory::InstanceStyleSheetString(MakeRmlString(cssView));
        if (!sheet || UiWindowStackBridge::GetSystemErrorCount(*ui) > errBefore) {
            UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
            return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Failure(
                MakeStackError(ErrorCode::CompileFailed, "RmlUi rejected RCSS stylesheet", 3));
        }
        return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Success(std::move(sheet));
    }

    [[nodiscard]] uint64_t FontFailures() const noexcept {
        const auto& counters = ui->GetAtlas()->Stats();
        return counters.hostRasterizeFailureCount + counters.atlasFullCount;
    }

    [[nodiscard]] Result<Rml::ElementDocument*> LoadCandidateDocument(Rml::Context* rmlCtx, StringView rmlPath,
                                                                      StringView rmlContent, bool isInlineRml) noexcept {
        StringView rmlView = rmlContent;
        StringView sourceUrl = rmlPath;
        if (!isInlineRml) {
            if (rmlPath.IsEmpty()) {
                return Result<Rml::ElementDocument*>::Failure(
                    MakeStackError(ErrorCode::InvalidArgument, "empty RML virtual path", 1));
            }
            bool loadFailed = false;
            const String* content = UiWindowStackBridge::ReadVirtualFile(*ui, context, rmlPath, &loadFailed);
            if (loadFailed || content == nullptr || content->IsEmpty()) {
                return Result<Rml::ElementDocument*>::Failure(
                    MakeStackError(ErrorCode::IOError, "RML document file missing or failed to open", 2));
            }
            rmlView = content->View();
            sourceUrl = rmlPath;
        } else {
            if (rmlContent.IsEmpty()) {
                return Result<Rml::ElementDocument*>::Failure(
                    MakeStackError(ErrorCode::InvalidArgument, "empty inline RML content", 3));
            }
            if (sourceUrl.IsEmpty()) {
                sourceUrl = StringView("window_memory.rml");
            }
        }

        const Result<void> cssValid = UiWindowStackBridge::ValidateRmlStylesheets(*ui, context, rmlView, sourceUrl);
        if (cssValid.IsErr()) {
            return Result<Rml::ElementDocument*>::Failure(cssValid.GetError());
        }

        Rml::Factory::ClearStyleSheetCache();
        const uint64_t errBefore = UiWindowStackBridge::GetSystemErrorCount(*ui);
        const uint64_t failuresBefore = FontFailures();
        Rml::ElementDocument* doc = rmlCtx->LoadDocumentFromMemory(MakeRmlString(rmlView), MakeRmlString(sourceUrl));
        if (doc == nullptr || UiWindowStackBridge::GetSystemErrorCount(*ui) > errBefore) {
            if (doc != nullptr) {
                CloseDocumentSafe(rmlCtx, doc, false);
            }
            UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
            return Result<Rml::ElementDocument*>::Failure(
                MakeStackError(ErrorCode::CompileFailed, "failed to load RML document cleanly", 4));
        }
        // Keep candidate strictly hidden until Preparing -> Active or locale commit.
        doc->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Hidden));
        doc->UpdateDocument();
        if (FontFailures() != failuresBefore) {
            CloseDocumentSafe(rmlCtx, doc, false);
            return Result<Rml::ElementDocument*>::Failure(
                MakeStackError(ErrorCode::InvalidState, "candidate font measurement failed"));
        }
        ++stats.documentRebuildCount;
        return Result<Rml::ElementDocument*>::Success(doc);
    }

    void ApplyBestEffortInitialLocalization(Rml::ElementDocument* doc) noexcept {
        if (doc == nullptr || localeResolver.resolveText == nullptr || activeLocaleTag.IsEmpty()) {
            return;
        }
        Array<Rml::Element*> stack(allocator);
        if (!stack.Reserve(32u)) {
            return;
        }
        bool anyChanged = false;
        (void)stack.TryPushBack(doc);
        while (!stack.IsEmpty()) {
            Rml::Element* cur = stack.Data()[stack.Size() - 1u];
            stack.PopBack();
            if (cur == nullptr) {
                continue;
            }
            UiFixedText<128> key{};
            if (ReadElementLocaleKey(cur, key)) {
                StringView resolved{};
                if (localeResolver.resolveText(localeResolver.userData, activeLocaleTag.View(), key.View(), resolved)) {
                    SetElementPlainText(doc, cur, resolved);
                    anyChanged = true;
                }
            }
            const int childCount = cur->GetNumChildren(false);
            for (int i = childCount - 1; i >= 0; --i) {
                Rml::Element* child = cur->GetChild(i);
                if (child != nullptr && child->GetTagName() != "#text") {
                    if (stack.Size() >= stack.Capacity()) {
                        if (!stack.Reserve(stack.Capacity() * 2u + 16u)) {
                            break;
                        }
                    }
                    (void)stack.TryPushBack(child);
                }
            }
        }
        if (anyChanged) {
            doc->UpdateDocument();
        }
    }

    void SaveScrollState(WindowSlot& ws) noexcept {
        if (ws.document == nullptr) {
            return;
        }
        ws.savedScrollLeft = ws.document->GetScrollLeft();
        ws.savedScrollTop = ws.document->GetScrollTop();
        for (uint32_t i = 0; i < kMaxScrollEntriesPerWindow; ++i) {
            if (!ws.trackedScrolls[i].used || ws.trackedScrolls[i].elementId.IsEmpty()) {
                continue;
            }
            Rml::Element* el = FindElementByIdSafe(ws.document, ws.trackedScrolls[i].elementId.View());
            if (el != nullptr) {
                ws.trackedScrolls[i].scrollLeft = el->GetScrollLeft();
                ws.trackedScrolls[i].scrollTop = el->GetScrollTop();
            }
        }
    }

    void RestoreScrollState(WindowSlot& ws) noexcept {
        if (ws.document == nullptr) {
            return;
        }
        if (ws.savedScrollLeft != 0.0f) {
            ws.document->SetScrollLeft(ws.savedScrollLeft);
        }
        if (ws.savedScrollTop != 0.0f) {
            ws.document->SetScrollTop(ws.savedScrollTop);
        }
        for (uint32_t i = 0; i < kMaxScrollEntriesPerWindow; ++i) {
            if (!ws.trackedScrolls[i].used || ws.trackedScrolls[i].elementId.IsEmpty()) {
                continue;
            }
            Rml::Element* el = FindElementByIdSafe(ws.document, ws.trackedScrolls[i].elementId.View());
            if (el != nullptr) {
                el->SetScrollLeft(ws.trackedScrolls[i].scrollLeft);
                el->SetScrollTop(ws.trackedScrolls[i].scrollTop);
            }
        }
    }

    void CancelActivePointerCapture(bool markCanceledFlag, bool bumpInteractionGen,
                                    bool notifyAllCaptures = false) noexcept {
        if (bumpInteractionGen) {
            ++interactionGeneration;
            MarkBackgroundPointersCanceled();
        }
        const bool wasActive = captureActive;
        const uint64_t prevTargetId = capturedTargetId;
        if (wasActive) {
            const UiPointerId prevPtrId = capturedPointerId;
            captureActive = false;
            captureIsBackdrop = false;
            captureClickEligible = false;
            capturedPointerId = 0u;
            capturedSlotIndex = 0u;
            capturedWindowGen = 0u;
            capturedDocGen = 0u;
            capturedDocVersion = 0u;
            capturedInteractionGen = 0u;
            capturedSurfaceVersion = 0u;
            capturedWorldKey = 0u;
            capturedTargetId = 0u;
            capturedWindowId.Clear();
            capturedElementId.Clear();
            capturedElementPtr = nullptr;
            if (markCanceledFlag) {
                captureCanceled = true;
                canceledPointerId = prevPtrId;
            }
            ++stats.pointerCaptureCancellations;
            if (Rml::Context* rmlCtx = ResolveLiveRmlContext(); rmlCtx != nullptr) {
                (void)rmlCtx->ProcessMouseLeave();
                (void)rmlCtx->ProcessMouseButtonUp(0, 0);
            }
            if (!notifyAllCaptures && callbacks.onCancelTarget != nullptr && prevTargetId != 0u) {
                callbacks.onCancelTarget(callbacks.userData, prevTargetId);
            }
        }
        if (notifyAllCaptures && callbacks.onCancelAllCaptures != nullptr) {
            callbacks.onCancelAllCaptures(callbacks.userData, true);
        }
    }

    void SaveCurrentWindowFocus(Rml::Context* rmlCtx, WindowSlot& ws) noexcept {
        if (rmlCtx == nullptr || ws.document == nullptr) {
            return;
        }
        SaveScrollState(ws);
        Rml::Element* rmlFocus = rmlCtx->GetFocusElement();
        if (rmlFocus != nullptr && rmlFocus->GetOwnerDocument() == ws.document) {
            if (rmlFocus == ws.document) {
                ws.savedFocusElementId.Clear();
                ws.savedFocusWasRoot = true;
            } else {
                AssignElementId(rmlFocus, ws.savedFocusElementId);
                ws.savedFocusWasRoot = false;
            }
        }
    }

    void SyncVisibilityAndZOrder() noexcept {
        const int32_t exclusiveBase = cachedExclusiveBaseIndex;
        const int32_t barrierIdx = cachedModalBarrierIndex;
        for (uint32_t i = 0; i < count; ++i) {
            WindowSlot* ws = slotPtrs[order[i]];
            if (ws == nullptr || (ws->state != UiWindowState::Active && ws->state != UiWindowState::Closing) ||
                ws->document == nullptr) {
                continue;
            }
            const bool shouldShow = (static_cast<int32_t>(i) >= exclusiveBase) && !ws->hiddenBySceneTransition;
            ws->visible = shouldShow;
            char zBuf[16]{};
            FormatZIndex(100 + static_cast<int32_t>(i) * 10, zBuf);
            ws->document->SetProperty("z-index", Rml::String(zBuf));
            if (shouldShow) {
                UiWindowStackBridge::PublishDocumentLayouts(*ui, context, ws->document);
                const bool rmlModal =
                    (barrierIdx >= 0 && static_cast<int32_t>(i) == barrierIdx && i + 1u == count);
                ws->document->Show(rmlModal ? Rml::ModalFlag::Modal : Rml::ModalFlag::None, Rml::FocusFlag::None);
                ws->document->PullToFront();
            } else {
                ws->document->Hide();
            }
        }
    }

    void SyncUiSystemContext(Rml::Context* rmlCtx, bool markDirty) noexcept {
        if (ui == nullptr || !ui->IsInitialized()) {
            return;
        }
        if (count == 0u) {
            keyPresses = {};
            focusedWindowId.Clear();
            focusedElementId.Clear();
            focusedOnRoot = false;
            UiWindowStackBridge::SyncContextState(*ui, context, nullptr, false, StringView(), nullptr, markDirty, false);
            return;
        }
        const WindowSlot* topVisibleWs = nullptr;
        for (int32_t i = static_cast<int32_t>(count) - 1; i >= 0; --i) {
            const WindowSlot* cand = slotPtrs[order[static_cast<uint32_t>(i)]];
            if (cand != nullptr && cand->visible && !cand->hiddenBySceneTransition && cand->document != nullptr) {
                topVisibleWs = cand;
                break;
            }
        }
        const WindowSlot* topWs = topVisibleWs != nullptr ? topVisibleWs : slotPtrs[order[count - 1u]];
        const int32_t barrierIdx = cachedModalBarrierIndex;
        StringView backdropId{};
        if (barrierIdx >= 0) {
            const WindowSlot* bws = slotPtrs[order[static_cast<uint32_t>(barrierIdx)]];
            if (bws != nullptr) {
                backdropId = bws->backdropElementId.View();
            }
        }
        Rml::Element* liveFocus = rmlCtx != nullptr ? rmlCtx->GetFocusElement() : nullptr;
        UiWindowStackBridge::SyncContextState(*ui, context, topWs != nullptr ? topWs->document : nullptr,
                                              barrierIdx >= 0, backdropId, liveFocus, markDirty,
                                              topVisibleWs != nullptr);
    }

    // A visual overlay may explicitly opt out of both pointer and keyboard
    // input. Its descendants must agree. A single active control, a modal
    // barrier or an exclusive document keeps the usual activation rules.
    [[nodiscard]] static bool IsPassiveOverlay(UiWindowMode mode, Rml::ElementDocument* doc) noexcept {
        if (mode != UiWindowMode::Overlay || !doc) return false;
        for (Rml::Element* el = doc; el; el = NextWindowNode(doc, el)) {
            const auto& style = el->GetComputedValues();
            if (style.focus() != Rml::Style::Focus::None ||
                style.pointer_events() != Rml::Style::PointerEvents::None) return false;
        }
        return true;
    }

    [[nodiscard]] FocusResolution ResolveFocusTarget(WindowSlot& ws, bool preferSaved) noexcept {
        FocusResolution res{};
        if (ws.document == nullptr || !ws.visible || ws.state != UiWindowState::Active ||
            ws.hiddenBySceneTransition || ws.pausedByInterruption ||
            IsPassiveOverlay(ws.mode, ws.document)) {
            return res;
        }
        if (preferSaved) {
            if (!ws.savedFocusElementId.IsEmpty()) {
                Rml::Element* savedEl = FindElementByIdSafe(ws.document, ws.savedFocusElementId.View());
                if (IsElementFocusable(savedEl)) {
                    res.element = savedEl;
                    res.kind = FocusCandidateKind::Saved;
                    return res;
                }
            } else if (ws.savedFocusWasRoot && IsElementFocusable(ws.document)) {
                res.element = ws.document;
                res.kind = FocusCandidateKind::Saved;
                return res;
            }
        }
        if (!ws.defaultFocusElementId.IsEmpty()) {
            Rml::Element* defEl = FindElementByIdSafe(ws.document, ws.defaultFocusElementId.View());
            if (IsElementFocusable(defEl)) {
                res.element = defEl;
                res.kind = preferSaved ? FocusCandidateKind::FirstFocusable : FocusCandidateKind::Default;
                return res;
            }
        }
        if (Rml::Element* firstEl = FindFirstFocusableDescendant(ws.document, allocator, stats.fullTreeScanCount);
            firstEl != nullptr) {
            res.element = firstEl;
            res.kind = FocusCandidateKind::FirstFocusable;
            return res;
        }
        res.element = ws.document;
        res.kind = FocusCandidateKind::WindowRoot;
        return res;
    }

    void ApplyFocusToWindow(Rml::Context* rmlCtx, WindowSlot& ws, Rml::Element* target, FocusCandidateKind kind,
                            bool countAsRestore) noexcept {
        if (rmlCtx == nullptr || ws.document == nullptr || target == nullptr) {
            return;
        }
        Rml::Element* prevFocus = rmlCtx->GetFocusElement();
        if (prevFocus != target || !focusedWindowId.Equals(ws.windowId.View())) CancelFocusedKeys();
        if (prevFocus != nullptr) {
            Rml::ElementDocument* prevDoc = prevFocus->GetOwnerDocument();
            if (prevDoc != nullptr && prevDoc != ws.document && prevDoc->IsModal()) {
                rmlCtx->UnfocusDocument(prevDoc);
            }
        }
        if (!target->Focus()) {
            ws.document->Focus();
            target = ws.document;
            kind = FocusCandidateKind::WindowRoot;
        }
        focusedWindowId = ws.windowId;
        if (target == ws.document) {
            focusedElementId.Clear();
            focusedOnRoot = true;
            ws.savedFocusElementId.Clear();
            ws.savedFocusWasRoot = true;
        } else {
            AssignElementId(target, focusedElementId);
            focusedOnRoot = false;
            ws.savedFocusElementId = focusedElementId;
            ws.savedFocusWasRoot = false;
        }
        ++stats.focusTransitions;
        if (countAsRestore) {
            if (kind == FocusCandidateKind::Saved) {
                ++stats.focusRestoredFromSaved;
            } else if (kind == FocusCandidateKind::FirstFocusable || kind == FocusCandidateKind::Default) {
                ++stats.focusFallbackToFirstFocusable;
            } else if (kind == FocusCandidateKind::WindowRoot) {
                ++stats.focusFallbackToRoot;
            }
        }
        for (uint32_t i = 0; i < count; ++i) {
            WindowSlot* cur = slotPtrs[order[i]];
            if (cur != nullptr && (cur->state == UiWindowState::Active || cur->state == UiWindowState::Closing) &&
                cur->visible && cur->document != nullptr) {
                cur->document->PullToFront();
            }
        }
    }

    void RestoreFocusToTopVisible(Rml::Context* rmlCtx, bool preferSaved) noexcept {
        if (rmlCtx == nullptr || count == 0u) {
            focusedWindowId.Clear();
            focusedElementId.Clear();
            focusedOnRoot = false;
            return;
        }
        const int32_t minIdx = cachedModalBarrierIndex >= 0 ? cachedModalBarrierIndex : 0;
        for (int32_t i = static_cast<int32_t>(count) - 1; i >= minIdx; --i) {
            WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(i)]];
            if (ws != nullptr && ws->state == UiWindowState::Active && ws->visible && ws->document != nullptr) {
                const FocusResolution res = ResolveFocusTarget(*ws, preferSaved);
                if (res.element != nullptr) {
                    ApplyFocusToWindow(rmlCtx, *ws, res.element, res.kind, preferSaved);
                    return;
                }
            }
        }
        focusedWindowId.Clear();
        focusedElementId.Clear();
        focusedOnRoot = false;
    }

    void RestoreFocusPreservingWindow(Rml::Context* rmlCtx, StringView preferredWindowId, bool preferSaved) noexcept {
        if (rmlCtx == nullptr || count == 0u) {
            focusedWindowId.Clear();
            focusedElementId.Clear();
            focusedOnRoot = false;
            return;
        }
        if (!preferredWindowId.IsEmpty()) {
            const int32_t prefIdx = FindOrderIndexById(preferredWindowId);
            if (prefIdx >= 0 && (cachedModalBarrierIndex < 0 || prefIdx >= cachedModalBarrierIndex)) {
                WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(prefIdx)]];
                if (ws != nullptr && ws->state == UiWindowState::Active && ws->visible && ws->document != nullptr) {
                    const FocusResolution res = ResolveFocusTarget(*ws, preferSaved);
                    if (res.element != nullptr) {
                        ApplyFocusToWindow(rmlCtx, *ws, res.element, res.kind, preferSaved);
                        return;
                    }
                }
            }
        }
        RestoreFocusToTopVisible(rmlCtx, preferSaved);
    }

    struct HitTestOutcome {
        int32_t orderIndex = -1;
        Rml::Element* element = nullptr;
        bool blockedByModal = false;
        bool hitBackdrop = false;
        bool clippedOut = false;
        uint64_t targetId = 0u;
    };

    [[nodiscard]] HitTestOutcome HitTestAllowed(Rml::Context* rmlCtx, int32_t x, int32_t y,
                                                 bool checkBackdrop = false) noexcept {
        HitTestOutcome out{};
        if (rmlCtx == nullptr || count == 0u) {
            return out;
        }
        int32_t vpW = 0;
        int32_t vpH = 0;
        float dpr = 1.0f;
        uint64_t layoutVer = 0u;
        (void)UiWindowStackBridge::GetContextViewport(*ui, context, vpW, vpH, dpr, layoutVer);

        const int32_t barrierIdx = cachedModalBarrierIndex;
        const int32_t minIdx = barrierIdx >= 0 ? barrierIdx : 0;

        for (int32_t i = static_cast<int32_t>(count) - 1; i >= minIdx; --i) {
            WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(i)]];
            if (ws == nullptr || (ws->state != UiWindowState::Active && ws->state != UiWindowState::Closing) ||
                ws->hiddenBySceneTransition || !ws->visible || ws->document == nullptr) {
                continue;
            }
            // Closing or interruption-paused windows stop accepting new actions while keeping their modal barrier!
            if (ws->state == UiWindowState::Closing || ws->pausedByInterruption || !ws->acceptingActions) {
                if (ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive) {
                    out.orderIndex = i;
                    out.element = nullptr;
                    out.blockedByModal = true;
                    out.hitBackdrop = false;
                    out.targetId = ws->targetId;
                    return out;
                }
                continue;
            }

            Rml::Element* hit =
                rmlCtx->GetElementAtPoint(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y)), nullptr,
                                          ws->document);
            if (hit != nullptr && !IsElementVisibleAndInteractiveChain(hit)) {
                UiWindowStackBridge::RecordHiddenClickRejection(*ui, context);
                hit = nullptr;
            }
            bool clippedOnThisLayer = false;
            if (hit != nullptr && hit != ws->document && IsPointClippedByAncestorsOrViewport(hit, x, y, vpW, vpH)) {
                ++stats.clippedHitRejections;
                out.clippedOut = true;
                clippedOnThisLayer = true;
                hit = nullptr;
            }
            bool isBackdrop =
                hit != nullptr && !ws->backdropElementId.IsEmpty() &&
                StringView(hit->GetId().c_str(), hit->GetId().size()) == ws->backdropElementId.View();
            // RmlUi can already have discarded the clipped control and returned its
            // backdrop. Check that subtree only on a potential modal dismissal.
            if (checkBackdrop && isBackdrop && ws->mode != UiWindowMode::Overlay && ws->closeOnBackdropClick) {
                Rml::Element* child = hit->GetFirstChild();
                while (child != nullptr) {
                    if (IsInteractiveTag(child->GetTagName()) && IsElementVisibleAndInteractiveChain(child) &&
                        child->IsPointWithinElement(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y))) &&
                        IsPointClippedByAncestorsOrViewport(child, x, y, vpW, vpH)) {
                        ++stats.clippedHitRejections;
                        out.clippedOut = true;
                        clippedOnThisLayer = true;
                        isBackdrop = false;
                        hit = nullptr;
                        break;
                    }
                    if (child->GetFirstChild() != nullptr) {
                        child = child->GetFirstChild();
                        continue;
                    }
                    while (child != hit && child->GetNextSibling() == nullptr) {
                        child = child->GetParentNode();
                    }
                    child = child == hit ? nullptr : child->GetNextSibling();
                }
            }

            if (ws->mode == UiWindowMode::Overlay) {
                if (hit != nullptr && hit != ws->document && !isBackdrop) {
                    out.orderIndex = i;
                    out.element = hit;
                    out.targetId = ws->targetId;
                    return out;
                }
                if (isBackdrop) {
                    out.orderIndex = i;
                    out.element = hit;
                    out.hitBackdrop = true;
                    out.targetId = ws->targetId;
                    return out;
                }
                continue;
            }

            // Modal or Exclusive barrier reached: NEVER search below this index!
            if (hit != nullptr && hit != ws->document && !isBackdrop) {
                out.orderIndex = i;
                out.element = hit;
                out.targetId = ws->targetId;
                return out;
            }
            out.orderIndex = i;
            out.element = isBackdrop ? hit : nullptr;
            out.blockedByModal = true;
            // A clipped child inside a modal MUST NOT falsely count as a backdrop close click!
            out.hitBackdrop = isBackdrop || (!clippedOnThisLayer && (hit == nullptr || hit == ws->document));
            out.targetId = ws->targetId;
            return out;
        }

        if (barrierIdx >= 0) {
            const WindowSlot* bws = slotPtrs[order[static_cast<uint32_t>(barrierIdx)]];
            out.orderIndex = barrierIdx;
            out.blockedByModal = true;
            out.hitBackdrop = !out.clippedOut;
            out.targetId = bws != nullptr ? bws->targetId : 0u;
        }
        return out;
    }

    // Invalidates a staged locale refresh when a control event (close / blur / surface / world change / activation)
    // arrives mid-preparation, per docs/ui.md §5.2.
    void InvalidatePendingLocaleRefresh(Rml::Context* rmlCtx) noexcept {
        if (!hasPendingRefresh || stagedInvalidated) {
            return;
        }
        if (stagedSlots != nullptr) {
            for (uint32_t i = 0; i < stagedCount; ++i) {
                if (stagedSlots[i].candidateDoc != nullptr) {
                    CloseDocumentSafe(rmlCtx, stagedSlots[i].candidateDoc, false);
                    stagedSlots[i].candidateDoc = nullptr;
                }
                stagedSlots[i].candidateSheet.reset();
                stagedSlots[i].newInlineRml.Release();
                stagedSlots[i].newInlineStyle.Release();
                stagedSlots[i].newRmlPath.Clear();
                stagedSlots[i].newStylePath.Clear();
                stagedSlots[i].requiredHitCount = 0u;
                stagedSlots[i].active = false;
            }
            FreeStagedSlots();
        }
        stagedInvalidated = true;
        stagedValidated = false;
        ++stats.localeMidCloseInvalidations;
        if (rmlCtx != nullptr) {
            UiWindowStackBridge::FlushContextUpdate(*ui, context);
        }
        UpdateResourcePeaks();
    }

    // Validates candidate hit targets for a document about to activate or commit.
    [[nodiscard]] Result<void> ValidateCandidateHitTargets(Rml::Context* rmlCtx, Rml::ElementDocument* doc,
                                                           const FixedArray<UiFixedText<64>, kMaxRequiredHitTargets>& reqIds,
                                                           uint32_t reqCount, StringView defaultFocusId,
                                                           bool verifyDefaultFocus, bool verifyLabels = false) noexcept {
        int32_t vpW = 0;
        int32_t vpH = 0;
        float dpr = 1.0f;
        uint64_t layoutVer = 0u;
        (void)UiWindowStackBridge::GetContextViewport(*ui, context, vpW, vpH, dpr, layoutVer);

        for (uint32_t k = 0; k < reqCount; ++k) {
            const StringView id = reqIds[k].View();
            if (id.IsEmpty()) {
                continue;
            }
            Rml::Element* el = FindElementByIdSafe(doc, id);
            bool missingLabel = false;
            if (el == nullptr || !VerifyElementHitTargetInDoc(rmlCtx, doc, el, vpW, vpH,
                                                              verifyLabels ? ui->GetAtlas() : nullptr, &missingLabel)) {
                ++stats.hiddenCandidateHitRejections;
                return Result<void>::Failure(MakeStackError(
                    ErrorCode::IncompatibleContent, "candidate required interactive element failed IsHitTarget", 10));
            }
            if (missingLabel) {
                return Result<void>::Failure(MakeStackError(
                    ErrorCode::IncompatibleContent, "required locale label glyph unavailable", k));
            }
        }

        if (verifyDefaultFocus && !defaultFocusId.IsEmpty()) {
            Rml::Element* defEl = FindElementByIdSafe(doc, defaultFocusId);
            if (defEl != nullptr && !VerifyElementHitTargetInDoc(rmlCtx, doc, defEl, vpW, vpH)) {
                ++stats.hiddenCandidateHitRejections;
                return Result<void>::Failure(MakeStackError(
                    ErrorCode::IncompatibleContent, "candidate default focus element hidden or not hit target", 11));
            }
        }
        return Result<void>::Success();
    }

    // Executes Preparing -> Active for a slot that is ready (not waiting on an older closing instance).
    [[nodiscard]] Result<UiWindowHandle> ActivatePreparingSlot(Rml::Context* rmlCtx, uint32_t slotIdx,
                                                               const UiWindowPreparedPayload* payload) noexcept {
        WindowSlot* ws = slotPtrs[slotIdx];
        if (ws == nullptr || ws->state != UiWindowState::Preparing) {
            return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::InvalidState, "slot is not Preparing", 1));
        }
        if (count >= UiWindowStack::kMaxWindowStackDepth) {
            ClearWindowSlotToIdle(slotIdx, rmlCtx);
            UpdateResourcePeaks();
            return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "window stack full", 12));
        }
        if (FindOrderIndexById(ws->windowId.View()) >= 0) {
            ClearWindowSlotToIdle(slotIdx, rmlCtx);
            UpdateResourcePeaks();
            return Result<UiWindowHandle>::Failure(
                MakeStackError(ErrorCode::AlreadyExists, "duplicate active windowId on complete", 13));
        }
        if (ws->isHudLayer && HasActiveHudSlot()) {
            ClearWindowSlotToIdle(slotIdx, rmlCtx);
            UpdateResourcePeaks();
            return Result<UiWindowHandle>::Failure(
                MakeStackError(ErrorCode::AlreadyExists, "Layer 0 HUD already active", 14));
        }

        // Apply optional payload overrides into slot before loading, invalidating any stale preloaded candidate.
        if (payload != nullptr) {
            if (payload->useOverrideRml) {
                String tmpRml(allocator);
                if (payload->isInlineRml && !tmpRml.TryAssign(payload->rmlContent)) {
                    ClearWindowSlotToIdle(slotIdx, rmlCtx);
                    UpdateResourcePeaks();
                    return Result<UiWindowHandle>::Failure(
                        MakeStackError(ErrorCode::OutOfMemory, "payload inline RML OOM", 2));
                }
                if (ws->candidateDocument != nullptr) {
                    CloseDocumentSafe(rmlCtx, ws->candidateDocument, true);
                    ws->candidateDocument = nullptr;
                }
                ws->isInlineRml = payload->isInlineRml;
                ws->rmlPath.Assign(payload->rmlPath);
                if (payload->isInlineRml) {
                    ws->inlineRml = std::move(tmpRml);
                } else {
                    ws->inlineRml.Release();
                }
            }
            if (payload->applyStyle) {
                String tmpStyle(allocator);
                if (payload->isInlineStyle && !tmpStyle.TryAssign(payload->stylePathOrContent)) {
                    ClearWindowSlotToIdle(slotIdx, rmlCtx);
                    UpdateResourcePeaks();
                    return Result<UiWindowHandle>::Failure(
                        MakeStackError(ErrorCode::OutOfMemory, "payload inline style OOM", 3));
                }
                ws->candidateSheet.reset();
                ws->hasCustomStyle = true;
                ws->isInlineStyle = payload->isInlineStyle;
                if (payload->isInlineStyle) {
                    ws->stylePath.Clear();
                    ws->inlineStyle = std::move(tmpStyle);
                } else {
                    ws->stylePath.Assign(payload->stylePathOrContent);
                    ws->inlineStyle.Release();
                }
            }
            if (!payload->requiredHitElementIds.IsEmpty()) {
                if (payload->requiredHitElementIds.Size() > kMaxRequiredHitTargets) {
                    ClearWindowSlotToIdle(slotIdx, rmlCtx);
                    UpdateResourcePeaks();
                    return Result<UiWindowHandle>::Failure(
                        MakeStackError(ErrorCode::OutOfCapacity, "too many requiredHitElementIds (max 8)", 15));
                }
                ws->requiredHitCount = 0u;
                for (size_t k = 0; k < payload->requiredHitElementIds.Size(); ++k) {
                    ws->requiredHitIds[ws->requiredHitCount++].Assign(payload->requiredHitElementIds[k]);
                }
            }
        }

        // Parse stylesheet if needed.
        Rml::SharedPtr<Rml::StyleSheetContainer> sheet = ws->candidateSheet;
        if (ws->hasCustomStyle && !sheet) {
            const StringView styleSrc = ws->isInlineStyle ? ws->inlineStyle.View() : ws->stylePath.View();
            Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes = ParseStyleSheet(styleSrc, ws->isInlineStyle);
            if (sRes.IsErr()) {
                ClearWindowSlotToIdle(slotIdx, rmlCtx);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(sRes.GetError());
            }
            sheet = std::move(sRes.Value());
        }

        // Load candidate document if not preloaded (or invalidated by payload->useOverrideRml).
        Rml::ElementDocument* doc = ws->candidateDocument;
        ws->candidateDocument = nullptr;
        ws->candidateSheet.reset();
        if (doc == nullptr) {
            Result<Rml::ElementDocument*> docRes =
                LoadCandidateDocument(rmlCtx, ws->rmlPath.View(), ws->inlineRml.View(), ws->isInlineRml);
            if (docRes.IsErr()) {
                ClearWindowSlotToIdle(slotIdx, rmlCtx);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(docRes.GetError());
            }
            doc = docRes.Value();
        }
        const uint64_t failuresBefore = FontFailures();
        if (sheet) {
            doc->SetStyleSheetContainer(sheet);
            doc->UpdateDocument();
        }

        // Apply active locale to data-l10n / data-loc-key / data-i18n elements if a resolver is installed.
        ApplyBestEffortInitialLocalization(doc);

        // Apply active theme tokens/stylesheet to newly activated windows when a theme is active.
        if (themeRuntime != nullptr && themeRuntime->activeThemeIndex >= 0 &&
            static_cast<size_t>(themeRuntime->activeThemeIndex) < themeRuntime->themes.Size()) {
            const ThemeEntry* activeTheme = themeRuntime->themes.Data()[themeRuntime->activeThemeIndex];
            if (!ws->hasCustomStyle && themeRuntime->activeSheet) {
                doc->SetStyleSheetContainer(themeRuntime->activeSheet);
            }
            ApplyThemeTokensToDocument(doc, *activeTheme, allocator);
            doc->UpdateDocument();
        }

        // Verify first layout & required hit targets before touching live stack!
        if (ws->requiredHitCount > 0u) {
            Result<void> hitCheck = ValidateCandidateHitTargets(rmlCtx, doc, ws->requiredHitIds, ws->requiredHitCount,
                                                                ws->defaultFocusElementId.View(), false);
            if (hitCheck.IsErr()) {
                CloseDocumentSafe(rmlCtx, doc, false);
                ClearWindowSlotToIdle(slotIdx, rmlCtx);
                UiWindowStackBridge::FlushContextUpdate(*ui, context);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(hitCheck.GetError());
            }
        }

        if (FontFailures() != failuresBefore) {
            CloseDocumentSafe(rmlCtx, doc, false);
            ClearWindowSlotToIdle(slotIdx, rmlCtx);
            UpdateResourcePeaks();
            return Result<UiWindowHandle>::Failure(
                MakeStackError(ErrorCode::InvalidState, "window font measurement failed"));
        }

        // Invalidate any pending locale refresh or theme switch before mutating the live stack!
        InvalidatePendingLocaleRefresh(rmlCtx);
        InvalidatePendingThemeSwitch();

        const bool insertAtBase = ws->isHudLayer && (count > 0u);
        const bool hideForScene =
            inSceneTransition && ws->sceneTransitionPolicy == UiSceneTransitionPolicy::HideAndRestoreOnScene &&
            ws->sceneEpoch < pendingSceneEpoch;
        const bool pauseForInterruption =
            interruptionDepth > 0u && ws->interruptionPolicy == UiInterruptionPolicy::PauseAndCancelCaptures;

        // A passive document can sit above the actual keyboard owner.
        const bool preemptsInput =
            !insertAtBase && !hideForScene && !pauseForInterruption && !IsPassiveOverlay(ws->mode, doc);
        if (preemptsInput && count > 0u) {
            const auto focused = FindOrderIndexById(focusedWindowId.View());
            WindowSlot* prevTop = slotPtrs[order[focused >= 0 ? static_cast<uint32_t>(focused) : count - 1u]];
            if (prevTop != nullptr && prevTop->state == UiWindowState::Active) {
                SaveCurrentWindowFocus(rmlCtx, *prevTop);
            }
        }

        if (preemptsInput) {
            CancelActivePointerCapture(true, true);
        }

        const bool hadBarrier = cachedModalBarrierIndex >= 0;

        ws->document = doc;
        if (ws->document != nullptr) {
            ws->document->SetAttribute("__nova_window_id", MakeRmlString(ws->windowId.View()));
        }
        ws->documentGeneration = BumpGen(ws->documentGeneration);
        slotDocGenerations[slotIdx] = ws->documentGeneration;
        ws->state = UiWindowState::Active;
        ws->hiddenBySceneTransition = hideForScene;
        ws->pausedByInterruption = pauseForInterruption;
        ws->visible = !hideForScene;
        ws->acceptingActions = !hideForScene && !pauseForInterruption;
        ws->subscriptionsActive = true;
        ws->waitingForOldClose = false;
        ws->autoActivateOnOldClose = false;
        ws->payloadReady = false;
        ws->savedFocusElementId.Clear();
        ws->savedFocusWasRoot = false;
        if (hideForScene) {
            ++stats.sceneHiddenWindowCount;
        }
        if (pauseForInterruption) {
            ++stats.interruptionPausedWindowCount;
        }

        if (insertAtBase) {
            for (uint32_t k = count; k > 0u; --k) {
                order[k] = order[k - 1u];
            }
            order[0u] = slotIdx;
            ++count;
        } else {
            order[count++] = slotIdx;
        }
        ++stackMutationEpoch;
        ++stats.pushCount;
        ++stats.prepareCompletedCount;

        RecomputeBarrierCache();
        const bool hasBarrierNow = cachedModalBarrierIndex >= 0;
        if (hasBarrierNow && (!hadBarrier || ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive)) {
            UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*ui, context);
        }

        SyncVisibilityAndZOrder();
        if (preemptsInput) {
            const FocusResolution focusRes = ResolveFocusTarget(*ws, false);
            if (focusRes.element != nullptr) {
                ApplyFocusToWindow(rmlCtx, *ws, focusRes.element, focusRes.kind, false);
            }
        }
        SyncUiSystemContext(rmlCtx, true);
        UpdateResourcePeaks();

        return Result<UiWindowHandle>::Success(UiWindowHandle{slotIdx + 1u, ws->generation, stackGeneration});
    }

    // Active -> Closing transition: revokes capture/subscriptions/actions, preserves modal barrier!
    [[nodiscard]] UiWindowCloseTicket TransitionActiveToClosing(Rml::Context* /*rmlCtx*/, uint32_t orderIdx) noexcept {
        const uint32_t slotIdx = order[orderIdx];
        WindowSlot& ws = *slotPtrs[slotIdx];
        if (ws.state == UiWindowState::Closing) {
            ++stats.duplicateCloseConsumed;
            UiWindowCloseTicket existing{};
            existing.handle = UiWindowHandle{slotIdx + 1u, ws.generation, stackGeneration};
            existing.closeRequestSeq = ws.closeRequestSeq;
            existing.documentVersion = ws.documentVersion;
            existing.windowId = ws.windowId;
            existing.sceneEpoch = ws.sceneEpoch;
            return existing;
        }

        ws.state = UiWindowState::Closing;
        ws.acceptingActions = false;
        ws.subscriptionsActive = false;
        ws.closeRequestSeq = ++nextCloseRequestSeq;
        ++stats.closeStartedCount;

        const bool wasCaptureOnSlot = captureActive && capturedSlotIndex == slotIdx;
        if (wasCaptureOnSlot || ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive) {
            CancelActivePointerCapture(true, true);
        } else {
            if (!IsPassiveOverlay(ws.mode, ws.document)) {
                ++interactionGeneration;
                MarkBackgroundPointersCanceled();
            }
            if (callbacks.onCancelTarget != nullptr && ws.targetId != 0u) {
                callbacks.onCancelTarget(callbacks.userData, ws.targetId);
            }
        }

        // Preserve original modal barrier while Closing (cachedModalBarrierIndex unchanged!).
        UpdateResourcePeaks();

        UiWindowCloseTicket ticket{};
        ticket.handle = UiWindowHandle{slotIdx + 1u, ws.generation, stackGeneration};
        ticket.closeRequestSeq = ws.closeRequestSeq;
        ticket.documentVersion = ws.documentVersion;
        ticket.windowId = ws.windowId;
        ticket.sceneEpoch = ws.sceneEpoch;
        NotifyStackObservers(UiWindowStackObserverEvent::WindowClosed, ticket.handle);
        return ticket;
    }

    // Closing -> Idle transition: exactly-once cleanup, focus restoration / middle-layer chain repair,
    // external-texture invalidation emission, and queued same-ID reopen promotion!
    void FinishClosingAtOrderIndex(Rml::Context* rmlCtx, uint32_t orderIdx, bool flushUpdate) noexcept {
        const uint32_t slotIdx = order[orderIdx];
        WindowSlot& ws = *slotPtrs[slotIdx];
        const bool wasTop = (orderIdx + 1u == count);
        const bool passive = IsPassiveOverlay(ws.mode, ws.document);
        const bool wasBarrier = (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive);
        const bool closedHadFocus = focusedWindowId.Equals(ws.windowId.View());
        const uint32_t closedGen = ws.generation;
        const UiWindowHandle closedHandle{slotIdx + 1u, closedGen, stackGeneration};
        const UiFixedText<64> closedWinId = ws.windowId;

        if (captureActive && capturedSlotIndex == slotIdx) {
            CancelActivePointerCapture(true, true);
        } else if (!passive) {
            ++interactionGeneration;
            MarkBackgroundPointersCanceled();
        }

        ClearWindowSlotToIdle(slotIdx, rmlCtx);

        for (uint32_t i = orderIdx; i + 1u < count; ++i) {
            order[i] = order[i + 1u];
        }
        --count;
        ++stackMutationEpoch;
        ++stats.closeCompletedCount;

        RecomputeBarrierCache();

        if (wasBarrier && rmlCtx != nullptr) {
            UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*ui, context);
        }

        if (flushUpdate && rmlCtx != nullptr) {
            UiWindowStackBridge::FlushContextUpdate(*ui, context);
        }

        SyncVisibilityAndZOrder();
        if ((wasTop && !passive) || closedHadFocus) {
            RestoreFocusToTopVisible(rmlCtx, true);
        } else if (count > 0u) {
            // Middle-layer close: repair focus restoration chain ONLY; NEVER steal topmost focus!
            const int32_t topActiveIdx = FindOrderIndexById(focusedWindowId.View());
            if (topActiveIdx < 0) {
                RestoreFocusToTopVisible(rmlCtx, true);
            }
        }
        SyncUiSystemContext(rmlCtx, true);
        UpdateResourcePeaks();

        // Notify Runtime2D / GPU cache to retire any external texture views tied to the closed window.
        EmitTextureInvalidation(UiTextureInvalidationReason::WindowClosed, closedHandle, closedWinId.View());
        NotifyStackObservers(UiWindowStackObserverEvent::WindowClosed, closedHandle);
        RemoveTabGroupsForWindow(closedWinId.View());
        FinalizeConfirmGuardIfPending(closedWinId.View(), UiConfirmOutcome::ClosedExternally);
        InvalidatePendingThemeSwitch();

        // Check pending same-ID reopen queue for any Preparing window waiting on this closed instance!
        for (uint32_t i = 0; i < pendingReopenCount; ++i) {
            const uint32_t queuedSlotIdx = pendingReopenSlots[i];
            WindowSlot* qws = slotPtrs[queuedSlotIdx];
            if (qws != nullptr && qws->state == UiWindowState::Preparing && qws->waitingForOldClose &&
                ((qws->waitCloseSlot == slotIdx && qws->waitCloseGen == closedGen) ||
                 qws->windowId.Equals(closedWinId.View()))) {
                RemovePendingReopenEntry(queuedSlotIdx);
                qws->waitingForOldClose = false;
                if (rmlCtx != nullptr && (qws->autoActivateOnOldClose || qws->payloadReady)) {
                    (void)ActivatePreparingSlot(rmlCtx, queuedSlotIdx, nullptr);
                }
                break;
            }
        }
    }

    void CloseWindowAtOrderIndex(Rml::Context* rmlCtx, uint32_t orderIdx, bool flushUpdate) noexcept {
        (void)TransitionActiveToClosing(rmlCtx, orderIdx);
        FinishClosingAtOrderIndex(rmlCtx, orderIdx, flushUpdate);
    }

    void CleanupStagedRefresh(Rml::Context* rmlCtx, bool flushUpdate) noexcept {
        if (stagedSlots != nullptr) {
            for (uint32_t i = 0; i < stagedCount; ++i) {
                if (stagedSlots[i].candidateDoc != nullptr) {
                    CloseDocumentSafe(rmlCtx, stagedSlots[i].candidateDoc, false);
                    stagedSlots[i].candidateDoc = nullptr;
                }
                stagedSlots[i].candidateSheet.reset();
                stagedSlots[i].newInlineRml.Release();
                stagedSlots[i].newInlineStyle.Release();
                stagedSlots[i].newRmlPath.Clear();
                stagedSlots[i].newStylePath.Clear();
                stagedSlots[i].requiredHitCount = 0u;
                stagedSlots[i].active = false;
            }
            FreeStagedSlots();
        }
        stagedCount = 0u;
        hasPendingRefresh = false;
        stagedInvalidated = false;
        stagedValidated = false;
        stagedLocaleTag.Clear();
        stagedLocaleGeneration = 0u;
        if (flushUpdate && rmlCtx != nullptr) {
            UiWindowStackBridge::FlushContextUpdate(*ui, context);
            SyncVisibilityAndZOrder();
            if (!focusedWindowId.IsEmpty()) {
                const int32_t fIdx = FindOrderIndexById(focusedWindowId.View());
                if (fIdx >= 0) {
                    WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(fIdx)]];
                    if (ws != nullptr && ws->document != nullptr) {
                        Rml::Element* curFocus =
                            focusedOnRoot ? static_cast<Rml::Element*>(ws->document)
                                          : FindElementByIdSafe(ws->document, focusedElementId.View());
                        if (curFocus != nullptr && rmlCtx->GetFocusElement() != curFocus) {
                            (void)curFocus->Focus();
                        }
                    }
                }
            }
            SyncUiSystemContext(rmlCtx, false);
        }
        UpdateResourcePeaks();
    }

    // ---- Generic Dynamic UiDataModel helpers ----

    [[nodiscard]] DynamicModel* FindDynamicModel(StringView modelName) noexcept {
        for (size_t i = 0u; i < dynamicModels.Size(); ++i) {
            if (dynamicModels.Data()[i]->name.Equals(modelName)) {
                return dynamicModels.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] const DynamicModel* FindDynamicModelConst(StringView modelName) const noexcept {
        for (size_t i = 0u; i < dynamicModels.Size(); ++i) {
            if (dynamicModels.Data()[i]->name.Equals(modelName)) {
                return dynamicModels.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] static DynamicField* FindDynamicField(DynamicModel& model, StringView fieldName) noexcept {
        for (size_t i = 0u; i < model.fields.Size(); ++i) {
            if (model.fields.Data()[i]->name.Equals(fieldName)) {
                return model.fields.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] static const DynamicField* FindDynamicFieldConst(const DynamicModel& model,
                                                                   StringView fieldName) noexcept {
        for (size_t i = 0u; i < model.fields.Size(); ++i) {
            if (model.fields.Data()[i]->name.Equals(fieldName)) {
                return model.fields.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] static DynamicAction* FindDynamicAction(DynamicModel& model, StringView actionName) noexcept {
        for (size_t i = 0u; i < model.actions.Size(); ++i) {
            if (model.actions.Data()[i]->actionName.Equals(actionName)) {
                return model.actions.Data()[i];
            }
        }
        return nullptr;
    }

    [[nodiscard]] Result<DynamicModel*> EnsureDynamicModelInternal(Rml::Context* rmlCtx,
                                                                   StringView modelName) noexcept {
        if (modelName.IsEmpty() || modelName.Size() >= 64u) {
            return Result<DynamicModel*>::Failure(
                MakeStackError(ErrorCode::InvalidArgument, "invalid data model name", 1));
        }
        if (DynamicModel* existing = FindDynamicModel(modelName); existing != nullptr) {
            return Result<DynamicModel*>::Success(existing);
        }
        if (dynamicModels.Size() >= dynamicModels.Capacity()) {
            const size_t nextCap = dynamicModels.Capacity() == 0u ? 4u : dynamicModels.Capacity() * 2u;
            if (!dynamicModels.Reserve(nextCap)) {
                return Result<DynamicModel*>::Failure(
                    MakeStackError(ErrorCode::OutOfMemory, "dynamicModels array OOM", 2));
            }
        }
        void* mem = allocator.AllocateRaw(sizeof(DynamicModel), alignof(DynamicModel));
        if (mem == nullptr) {
            return Result<DynamicModel*>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicModel alloc OOM", 3));
        }
        DynamicModel* model = ::new (mem) DynamicModel(allocator);
        model->name.Assign(modelName);
        Rml::DataModelConstructor ctor = rmlCtx->CreateDataModel(MakeRmlString(modelName));
        if (!ctor) {
            model->~DynamicModel();
            allocator.DeallocateRaw(model, sizeof(DynamicModel), alignof(DynamicModel));
            return Result<DynamicModel*>::Failure(
                MakeStackError(ErrorCode::AlreadyExists, "Rml CreateDataModel failed or name already in use", 4));
        }
        model->constructor = ctor;
        model->handle = ctor.GetModelHandle();
        (void)dynamicModels.TryPushBack(model);
        stats.dynamicModelCount = static_cast<uint32_t>(dynamicModels.Size());
        return Result<DynamicModel*>::Success(model);
    }

    void DispatchDynamicActionEvent(const DynamicAction& act, Rml::Event& event,
                                    const Rml::VariantList& args) noexcept {
        if (!initialized || ResolveLiveRmlContext() == nullptr) {
            ++stats.actionEventsDropped;
            return;
        }
        Rml::Element* target = event.GetTargetElement();
        Rml::ElementDocument* ownerDoc = target != nullptr ? target->GetOwnerDocument() : nullptr;
        const int32_t orderIdx = FindOrderIndexByDocument(ownerDoc);
        if (orderIdx < 0) {
            ++stats.actionEventsDropped;
            return;
        }
        const WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(orderIdx)]];
        if (ws == nullptr || ws->state != UiWindowState::Active || !ws->acceptingActions || !ws->visible ||
            (cachedModalBarrierIndex >= 0 && orderIdx < cachedModalBarrierIndex)) {
            ++stats.actionEventsDropped;
            return;
        }

        UiFixedText<64> srcId{};
        AssignNearestElementId(target, srcId);

        // Same-step deduplication per MODEL-02.
        for (size_t i = 0u; i < stepDedup.Size(); ++i) {
            const StepDedupKey& dk = stepDedup.Data()[i];
            if (dk.targetTick == dispatchTargetTick && dk.windowId.Equals(ws->windowId.View()) &&
                dk.actionName.Equals(act.actionName.View()) && dk.sourceElementId.Equals(srcId.View())) {
                ++stats.actionEventsDropped;
                return;
            }
        }
        if (stepDedup.Size() < kMaxStepDedup) {
            if (stepDedup.Size() >= stepDedup.Capacity()) {
                (void)stepDedup.Reserve(stepDedup.Capacity() == 0u ? 16u : stepDedup.Capacity() * 2u);
            }
            if (stepDedup.Size() < stepDedup.Capacity()) {
                StepDedupKey dk{};
                dk.targetTick = dispatchTargetTick;
                dk.windowId = ws->windowId;
                dk.actionName = act.actionName;
                dk.sourceElementId = srcId;
                (void)stepDedup.TryPushBack(dk);
            }
        }

        if (actionQueue.Size() >= kMaxActionQueue) {
            ++stats.actionEventsDropped;
            return;
        }
        if (actionQueue.Size() >= actionQueue.Capacity()) {
            const size_t nextCap = actionQueue.Capacity() == 0u ? 16u : actionQueue.Capacity() * 2u;
            if (!actionQueue.Reserve(nextCap > kMaxActionQueue ? kMaxActionQueue : nextCap)) {
                ++stats.actionEventsDropped;
                return;
            }
        }

        UiActionEvent ev{};
        ev.worldKey = dispatchWorldKey;
        ev.targetTick = dispatchTargetTick;
        ev.sourceSequence = nextActionSequence++;
        ev.actionId = act.actionId;
        ev.entityRef = dispatchEntityRef;
        ev.targetStage = UiDispatchStage::First;
        ev.windowId = ws->windowId;
        ev.actionName = act.actionName;
        ev.sourceElementId = srcId;
        if (!args.empty()) {
            DecodeRmlVariantArg(args[0], ev.arg);
        }

        (void)actionQueue.TryPushBack(ev);
        ++stats.actionEventsDispatched;
    }

    void DestroyAllDynamicModels(Rml::Context* rmlCtx) noexcept {
        for (size_t m = 0u; m < dynamicModels.Size(); ++m) {
            DynamicModel* model = dynamicModels.Data()[m];
            if (model == nullptr) {
                continue;
            }
            if (rmlCtx != nullptr) {
                (void)rmlCtx->RemoveDataModel(Rml::String(model->name.CStr(), model->name.length));
            }
            for (size_t f = 0u; f < model->fields.Size(); ++f) {
                DynamicField* fld = model->fields.Data()[f];
                if (fld != nullptr) {
                    fld->~DynamicField();
                    allocator.DeallocateRaw(fld, sizeof(DynamicField), alignof(DynamicField));
                }
            }
            for (size_t a = 0u; a < model->actions.Size(); ++a) {
                DynamicAction* act = model->actions.Data()[a];
                if (act != nullptr) {
                    act->~DynamicAction();
                    allocator.DeallocateRaw(act, sizeof(DynamicAction), alignof(DynamicAction));
                }
            }
            model->~DynamicModel();
            allocator.DeallocateRaw(model, sizeof(DynamicModel), alignof(DynamicModel));
        }
        dynamicModels.Reset();
        actionQueue.Reset();
        stepDedup.Reset();
        stats.dynamicModelCount = 0u;
        stats.dynamicModelFieldCount = 0u;
    }

    // ---- Lazy Theme / Toast / Tab / ConfirmGuard Runtime Helpers ----

    [[nodiscard]] ThemeRuntime* EnsureThemeRuntime() noexcept {
        if (themeRuntime != nullptr) {
            return themeRuntime;
        }
        void* mem = allocator.AllocateRaw(sizeof(ThemeRuntime), alignof(ThemeRuntime));
        if (mem == nullptr) {
            return nullptr;
        }
        themeRuntime = ::new (mem) ThemeRuntime(allocator);
        return themeRuntime;
    }

    void DestroyThemeRuntime() noexcept {
        if (themeRuntime == nullptr) {
            return;
        }
        themeRuntime->~ThemeRuntime();
        allocator.DeallocateRaw(themeRuntime, sizeof(ThemeRuntime), alignof(ThemeRuntime));
        themeRuntime = nullptr;
    }

    void InvalidatePendingThemeSwitch() noexcept {
        if (themeRuntime != nullptr && themeRuntime->hasPendingSwitch && !themeRuntime->pendingInvalidated) {
            themeRuntime->stagedSheet.reset();
            themeRuntime->pendingInvalidated = true;
        }
    }

    void SyncThemeDynamicModel(Rml::Context* rmlCtx, const ThemeEntry& theme) noexcept {
        DynamicModel* model = FindDynamicModel(StringView("theme"));
        if (model == nullptr || rmlCtx == nullptr) {
            return;
        }
        auto findTokenByModelField = [&theme](StringView fieldName) noexcept -> const UiThemeToken* {
            if (const UiThemeToken* exact = theme.FindToken(fieldName); exact != nullptr) {
                return exact;
            }
            for (size_t i = 0u; i < theme.tokens.Size(); ++i) {
                const UiThemeToken& cand = theme.tokens.Data()[i];
                if (cand.name.length != fieldName.Size()) {
                    continue;
                }
                bool match = true;
                for (size_t k = 0u; k < fieldName.Size(); ++k) {
                    const char tc = cand.name.data[k];
                    const char norm = (tc == '.' || tc == '-') ? '_' : tc;
                    if (norm != fieldName.Data()[k]) {
                        match = false;
                        break;
                    }
                }
                if (match) {
                    return &cand;
                }
            }
            return nullptr;
        };
        for (size_t f = 0u; f < model->fields.Size(); ++f) {
            DynamicField* fld = model->fields.Data()[f];
            if (fld == nullptr) {
                continue;
            }
            const UiThemeToken* tok = findTokenByModelField(fld->name.View());
            if (tok == nullptr) {
                continue;
            }
            if (tok->kind == UiThemeTokenKind::Color && fld->kind == UiFieldType::Text) {
                char hexBuf[16]{};
                FormatThemeColorHex(tok->color, hexBuf);
                const StringView sv(hexBuf, 9u);
                if (fld->textValue.View() != sv && fld->textValue.TryAssign(sv)) {
                    fld->declaredOnly = false;
                    model->handle.DirtyVariable(Rml::String(fld->name.CStr(), fld->name.length));
                    ++stats.dynamicModelDirtyNotifications;
                }
            } else if ((tok->kind == UiThemeTokenKind::SpacingPx || tok->kind == UiThemeTokenKind::FontScale) &&
                       fld->kind == UiFieldType::Float32) {
                if (fld->declaredOnly || fld->floatValue != tok->floatValue) {
                    fld->declaredOnly = false;
                    fld->floatValue = tok->floatValue;
                    model->handle.DirtyVariable(Rml::String(fld->name.CStr(), fld->name.length));
                    ++stats.dynamicModelDirtyNotifications;
                }
            }
        }
    }

    [[nodiscard]] ToastRuntime* EnsureToastRuntime() noexcept {
        if (toastRuntime != nullptr) {
            return toastRuntime;
        }
        void* mem = allocator.AllocateRaw(sizeof(ToastRuntime), alignof(ToastRuntime));
        if (mem == nullptr) {
            return nullptr;
        }
        toastRuntime = ::new (mem) ToastRuntime(allocator);
        return toastRuntime;
    }

    void DestroyToastRuntime() noexcept {
        if (toastRuntime == nullptr) {
            return;
        }
        toastRuntime->~ToastRuntime();
        allocator.DeallocateRaw(toastRuntime, sizeof(ToastRuntime), alignof(ToastRuntime));
        toastRuntime = nullptr;
    }

    static void SyncToastCounters(ToastRuntime& tr) noexcept {
        tr.stats.activeVisibleCount = static_cast<uint32_t>(tr.visible.Size());
        tr.stats.queuedCount = static_cast<uint32_t>(tr.queued.Size());
    }

    static void EraseToastAt(Array<ToastItemInternal>& arr, size_t idx) noexcept {
        if (idx >= arr.Size()) {
            return;
        }
        for (size_t i = idx; i + 1u < arr.Size(); ++i) {
            arr.Data()[i] = arr.Data()[i + 1u];
        }
        arr.PopBack();
    }

    static void InsertQueuedToastSorted(Array<ToastItemInternal>& queued, const ToastItemInternal& item) noexcept {
        size_t pos = queued.Size();
        for (size_t i = 0u; i < queued.Size(); ++i) {
            const ToastItemInternal& cur = queued.Data()[i];
            if (static_cast<uint8_t>(item.entry.priority) > static_cast<uint8_t>(cur.entry.priority) ||
                (item.entry.priority == cur.entry.priority && item.enqueueSeq < cur.enqueueSeq)) {
                pos = i;
                break;
            }
        }
        (void)queued.TryPushBack(item);
        for (size_t i = queued.Size() - 1u; i > pos; --i) {
            queued.Data()[i] = queued.Data()[i - 1u];
        }
        queued.Data()[pos] = item;
    }

    static void PromoteQueuedToasts(ToastRuntime& tr) noexcept {
        while (tr.visible.Size() < tr.config.maxVisible && !tr.queued.IsEmpty()) {
            if (tr.visible.Size() >= tr.visible.Capacity()) {
                if (!tr.visible.Reserve(tr.config.maxVisible)) {
                    break;
                }
            }
            ToastItemInternal next = tr.queued.Data()[0u];
            EraseToastAt(tr.queued, 0u);
            next.entry.visible = true;
            (void)tr.visible.TryPushBack(next);
        }
        SyncToastCounters(tr);
    }

    void TickToastsInternal(double deltaSeconds) noexcept {
        if (toastRuntime == nullptr || deltaSeconds <= 0.0) {
            return;
        }
        if (interruptionDepth > 0u) {
            return;
        }
        if (toastRuntime->config.pauseTimersDuringModal && cachedModalBarrierIndex >= 0) {
            return;
        }
        bool anyExpired = false;
        size_t i = 0u;
        while (i < toastRuntime->visible.Size()) {
            ToastItemInternal& t = toastRuntime->visible.Data()[i];
            const double rem = static_cast<double>(t.entry.remainingSeconds) - deltaSeconds;
            if (rem <= 0.0) {
                EraseToastAt(toastRuntime->visible, i);
                ++toastRuntime->stats.expiredCount;
                anyExpired = true;
            } else {
                t.entry.remainingSeconds = static_cast<float>(rem);
                ++i;
            }
        }
        if (anyExpired) {
            PromoteQueuedToasts(*toastRuntime);
        } else {
            SyncToastCounters(*toastRuntime);
        }
    }

    [[nodiscard]] TabRuntime* EnsureTabRuntime() noexcept {
        if (tabRuntime != nullptr) {
            return tabRuntime;
        }
        void* mem = allocator.AllocateRaw(sizeof(TabRuntime), alignof(TabRuntime));
        if (mem == nullptr) {
            return nullptr;
        }
        tabRuntime = ::new (mem) TabRuntime(allocator);
        return tabRuntime;
    }

    void DestroyTabRuntime() noexcept {
        if (tabRuntime == nullptr) {
            return;
        }
        tabRuntime->~TabRuntime();
        allocator.DeallocateRaw(tabRuntime, sizeof(TabRuntime), alignof(TabRuntime));
        tabRuntime = nullptr;
    }

    [[nodiscard]] TabGroupInternal* FindTabGroup(StringView windowId, StringView groupId) noexcept {
        if (tabRuntime == nullptr) {
            return nullptr;
        }
        for (size_t i = 0u; i < tabRuntime->groups.Size(); ++i) {
            TabGroupInternal* g = tabRuntime->groups.Data()[i];
            if (g != nullptr && g->windowId.Equals(windowId) && g->groupId.Equals(groupId)) {
                return g;
            }
        }
        return nullptr;
    }

    [[nodiscard]] const TabGroupInternal* FindTabGroupConst(StringView windowId, StringView groupId) const noexcept {
        if (tabRuntime == nullptr) {
            return nullptr;
        }
        for (size_t i = 0u; i < tabRuntime->groups.Size(); ++i) {
            const TabGroupInternal* g = tabRuntime->groups.Data()[i];
            if (g != nullptr && g->windowId.Equals(windowId) && g->groupId.Equals(groupId)) {
                return g;
            }
        }
        return nullptr;
    }

    void RemoveTabGroupsForWindow(StringView windowId) noexcept {
        if (tabRuntime == nullptr) {
            return;
        }
        size_t i = 0u;
        while (i < tabRuntime->groups.Size()) {
            TabGroupInternal* g = tabRuntime->groups.Data()[i];
            if (g != nullptr && g->windowId.Equals(windowId)) {
                g->~TabGroupInternal();
                allocator.DeallocateRaw(g, sizeof(TabGroupInternal), alignof(TabGroupInternal));
                for (size_t j = i; j + 1u < tabRuntime->groups.Size(); ++j) {
                    tabRuntime->groups.Data()[j] = tabRuntime->groups.Data()[j + 1u];
                }
                tabRuntime->groups.PopBack();
            } else {
                ++i;
            }
        }
    }

    [[nodiscard]] ConfirmGuardRuntime* EnsureConfirmRuntime() noexcept {
        if (confirmRuntime != nullptr) {
            return confirmRuntime;
        }
        void* mem = allocator.AllocateRaw(sizeof(ConfirmGuardRuntime), alignof(ConfirmGuardRuntime));
        if (mem == nullptr) {
            return nullptr;
        }
        confirmRuntime = ::new (mem) ConfirmGuardRuntime(allocator);
        return confirmRuntime;
    }

    void DestroyConfirmRuntime() noexcept {
        if (confirmRuntime == nullptr) {
            return;
        }
        confirmRuntime->~ConfirmGuardRuntime();
        allocator.DeallocateRaw(confirmRuntime, sizeof(ConfirmGuardRuntime), alignof(ConfirmGuardRuntime));
        confirmRuntime = nullptr;
    }

    [[nodiscard]] int32_t FindConfirmGuardIndex(StringView windowId) const noexcept {
        if (confirmRuntime == nullptr) {
            return -1;
        }
        for (size_t i = 0u; i < confirmRuntime->activeGuards.Size(); ++i) {
            if (confirmRuntime->activeGuards.Data()[i].windowId.Equals(windowId)) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    }

    void EraseConfirmGuardAt(size_t idx) noexcept {
        if (confirmRuntime == nullptr || idx >= confirmRuntime->activeGuards.Size()) {
            return;
        }
        for (size_t i = idx; i + 1u < confirmRuntime->activeGuards.Size(); ++i) {
            confirmRuntime->activeGuards.Data()[i] = confirmRuntime->activeGuards.Data()[i + 1u];
        }
        confirmRuntime->activeGuards.PopBack();
    }

    void TickConfirmGuardsInternal(double deltaSeconds) noexcept {
        if (confirmRuntime == nullptr || deltaSeconds <= 0.0) {
            return;
        }
        for (size_t i = 0u; i < confirmRuntime->activeGuards.Size(); ++i) {
            ConfirmGuardEntry& g = confirmRuntime->activeGuards.Data()[i];
            const int32_t orderIdx = FindOrderIndexByHandle(g.handle);
            if (orderIdx >= 0) {
                const WindowSlot* ws = slotPtrs[order[static_cast<uint32_t>(orderIdx)]];
                if (ws != nullptr && (ws->hiddenBySceneTransition || ws->pausedByInterruption)) {
                    continue;
                }
            }
            if (g.remainingArmSeconds > 0.0f) {
                const double rem = static_cast<double>(g.remainingArmSeconds) - deltaSeconds;
                g.remainingArmSeconds = rem > 0.0 ? static_cast<float>(rem) : 0.0f;
            }
        }
    }

    void RecordConfirmGuardOutcome(StringView windowId, UiConfirmOutcome outcome) noexcept {
        const int32_t idx = FindConfirmGuardIndex(windowId);
        if (idx < 0) {
            return;
        }
        ConfirmGuardEntry& g = confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)];
        if (g.result.outcome == UiConfirmOutcome::Pending) {
            g.result.outcome = outcome;
            confirmRuntime->lastResult = g.result;
        }
    }

    void FinalizeConfirmGuardIfPending(StringView windowId, UiConfirmOutcome fallbackOutcome) noexcept {
        const int32_t idx = FindConfirmGuardIndex(windowId);
        if (idx < 0) {
            return;
        }
        ConfirmGuardEntry& g = confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)];
        if (g.result.outcome == UiConfirmOutcome::Pending) {
            g.result.outcome = fallbackOutcome;
        }
        confirmRuntime->lastResult = g.result;
        EraseConfirmGuardAt(static_cast<size_t>(idx));
    }

    void NoteConfirmGuardBlockedRouting(StringView windowId) noexcept {
        const int32_t idx = FindConfirmGuardIndex(windowId);
        if (idx < 0) {
            return;
        }
        ConfirmGuardEntry& g = confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)];
        ++g.result.blockedRoutingAttempts;
        ++stats.confirmGuardBlockedCount;
    }

    [[nodiscard]] ConfirmClickAction EvaluateConfirmGuardClick(StringView windowId, StringView elementId) noexcept {
        const int32_t idx = FindConfirmGuardIndex(windowId);
        if (idx < 0) {
            return ConfirmClickAction::NotGuarded;
        }
        ConfirmGuardEntry& g = confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)];
        if (g.confirmElementId.Equals(elementId)) {
            if (g.remainingArmSeconds > 0.0f) {
                g.result.guardBlockedPrematureConfirm = true;
                ++g.result.blockedConfirmAttempts;
                ++stats.confirmGuardBlockedCount;
                return ConfirmClickAction::Block;
            }
            g.result.outcome = UiConfirmOutcome::Confirmed;
            confirmRuntime->lastResult = g.result;
            return g.autoCloseOnDecision ? ConfirmClickAction::ConfirmedAutoClose
                                         : ConfirmClickAction::AllowPassThrough;
        }
        if (g.cancelElementId.Equals(elementId)) {
            if (g.remainingArmSeconds > 0.0f && !g.allowCancelBeforeArmed) {
                ++g.result.blockedRoutingAttempts;
                ++stats.confirmGuardBlockedCount;
                return ConfirmClickAction::Block;
            }
            g.result.outcome = UiConfirmOutcome::Canceled;
            confirmRuntime->lastResult = g.result;
            return g.autoCloseOnDecision ? ConfirmClickAction::CanceledAutoClose
                                         : ConfirmClickAction::AllowPassThrough;
        }
        return ConfirmClickAction::AllowPassThrough;
    }
};

// ---- UiWindowStack public method implementations ----

UiWindowStack::~UiWindowStack() { Shutdown(); }

Result<void> UiWindowStack::Initialize(const UiWindowStackConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "valid allocator required", 1));
    }
    if (config.uiSystem == nullptr || !config.uiSystem->IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "initialized UiSystem required", 2));
    }
    if (!config.uiSystem->IsContextAlive(config.context)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "live UiContextHandle required", 3));
    }

    void* mem = config.allocator.AllocateRaw(sizeof(UiWindowStackImpl), alignof(UiWindowStackImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "UiWindowStackImpl allocation failed", 4));
    }
    UiWindowStackImpl* impl = ::new (mem) UiWindowStackImpl(config.allocator);
    impl->ownerStack = this;
    impl->ui = config.uiSystem;
    impl->context = config.context;
    impl->callbacks = config.callbacks;
    impl->localeResolver = config.localeResolver;
    impl->initialized = true;
    impl->activeLocaleTag.Assign(config.initialLocaleTag.IsEmpty() ? StringView("en-US") : config.initialLocaleTag);
    impl->activeLocaleGeneration = config.initialLocaleGeneration;
    impl->surfaceVersion = config.initialSurfaceVersion == 0u ? 1u : config.initialSurfaceVersion;
    impl->worldKey = config.initialWorldKey == 0u ? 1u : config.initialWorldKey;
    impl->dispatchWorldKey = impl->worldKey;
    m_impl = impl;
    return Result<void>::Success();
}

void UiWindowStack::Shutdown() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    UiWindowStackImpl* impl = m_impl;
    m_impl = nullptr;

    if (impl->initialized) {
        Rml::Context* rmlCtx = impl->ResolveLiveRmlContext();
        const bool hadLiveWindows = impl->count > 0u;
        if (impl->hasPendingRefresh) {
            impl->CleanupStagedRefresh(rmlCtx, rmlCtx != nullptr);
        }
        impl->CancelActivePointerCapture(false, true, true);
        for (uint32_t i = 0; i < kMaxWindowStackDepth; ++i) {
            if (impl->slotPtrs[i] != nullptr) {
                impl->ClearWindowSlotToIdle(i, rmlCtx);
            }
        }
        impl->count = 0u;
        impl->pendingReopenCount = 0u;
        impl->cachedModalBarrierIndex = -1;
        impl->cachedExclusiveBaseIndex = 0;
        impl->inSceneTransition = false;
        impl->pendingSceneEpoch = 0u;
        impl->preTransitionFocusedWindowId.Clear();
        impl->interruptionDepth = 0u;
        impl->preInterruptionFocusedWindowId.Clear();
        impl->DestroyConfirmRuntime();
        impl->DestroyTabRuntime();
        impl->DestroyToastRuntime();
        impl->DestroyThemeRuntime();
        impl->DestroyAllDynamicModels(rmlCtx);
        if (rmlCtx != nullptr) {
            UiWindowStackBridge::FlushContextUpdate(*impl->ui, impl->context);
            impl->SyncUiSystemContext(rmlCtx, true);
        }
        if (hadLiveWindows) {
            impl->EmitTextureInvalidation(UiTextureInvalidationReason::StackShutdown, UiWindowHandle{}, StringView());
        }
        impl->NotifyStackObservers(UiWindowStackObserverEvent::StackShutdown);
        impl->initialized = false;
    }

    const AllocatorContext alloc = impl->allocator;
    impl->~UiWindowStackImpl();
    alloc.DeallocateRaw(impl, sizeof(UiWindowStackImpl), alignof(UiWindowStackImpl));
}

bool UiWindowStack::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

void UiWindowStack::SetCallbacks(UiWindowStackCallbacks callbacks) noexcept {
    if (IsInitialized()) {
        m_impl->callbacks = callbacks;
    }
}

void UiWindowStack::SetLocaleResolver(UiLocaleResolver resolver) noexcept {
    if (IsInitialized()) {
        m_impl->localeResolver = resolver;
    }
}

UiContextHandle UiWindowStack::GetContext() const noexcept {
    return IsInitialized() ? m_impl->context : UiContextHandle{};
}

bool UiWindowStack::HasHudWindow() const noexcept { return IsInitialized() && m_impl->HasActiveHudSlot(); }

StringView UiWindowStack::GetHudWindowId() const noexcept {
    if (!IsInitialized() || !m_impl->HasActiveHudSlot()) {
        return StringView();
    }
    return m_impl->slotPtrs[m_impl->order[0u]]->windowId.View();
}

Result<void> UiWindowStack::Update(double advanceSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!isfinite(advanceSeconds) || advanceSeconds < 0.0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid advanceSeconds", 3));
    }
    if (m_impl->ResolveLiveRmlContext() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (m_impl->toastRuntime != nullptr && advanceSeconds > 0.0) {
        m_impl->TickToastsInternal(advanceSeconds);
    }
    if (m_impl->confirmRuntime != nullptr && advanceSeconds > 0.0) {
        m_impl->TickConfirmGuardsInternal(advanceSeconds);
    }
    return m_impl->ui->UpdateContext(m_impl->context, advanceSeconds);
}

Result<void> UiWindowStack::Render(render::Graphics2D* overrideGraphics2D) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->ResolveLiveRmlContext() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    struct ScopedRenderGuard {
        UiWindowStack* stack = nullptr;
        UiWindowStackImpl* impl = nullptr;
        bool pushed = false;
        bool prevActive = false;
        uint32_t prevOrder = 0u;
        uint32_t prevElem = 0u;
        ScopedRenderGuard(UiWindowStack* s, UiWindowStackImpl* im) noexcept : stack(s), impl(im) {
            if (g_renderingStackDepth < kMaxRenderingStackDepth) {
                g_renderingStacks[g_renderingStackDepth++] = s;
                pushed = true;
            }
            if (impl != nullptr) {
                prevActive = impl->renderNovaViewActive;
                prevOrder = impl->renderNovaViewOrderCursor;
                prevElem = impl->renderNovaViewElemCursor;
                impl->renderNovaViewActive = true;
                impl->renderNovaViewOrderCursor = 0u;
                impl->renderNovaViewElemCursor = 0u;
            }
        }
        ~ScopedRenderGuard() noexcept {
            if (impl != nullptr) {
                impl->renderNovaViewActive = prevActive;
                impl->renderNovaViewOrderCursor = prevOrder;
                impl->renderNovaViewElemCursor = prevElem;
            }
            if (pushed && g_renderingStackDepth > 0u) {
                --g_renderingStackDepth;
                g_renderingStacks[g_renderingStackDepth] = nullptr;
            }
        }
    };
    ScopedRenderGuard renderGuard(this, m_impl);
    return m_impl->ui->RenderContext(m_impl->context, overrideGraphics2D);
}

// ---- Generic dynamic UiDataModel & UiActionEvent implementations ----

Result<void> UiWindowStack::EnsureDataModel(StringView modelName) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetModelInt32(StringView modelName, StringView fieldName, int32_t value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid field name", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    DynamicModel* model = mRes.Value();
    DynamicField* field = UiWindowStackImpl::FindDynamicField(*model, fieldName);
    if (field != nullptr) {
        if (!field->declaredOnly && field->kind != UiFieldType::Int32) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
        }
        if (field->declaredOnly || field->intValue != value) {
            field->kind = UiFieldType::Int32;
            field->declaredOnly = false;
            field->intValue = value;
            model->handle.DirtyVariable(Rml::String(field->name.CStr(), field->name.length));
            ++m_impl->stats.dynamicModelDirtyNotifications;
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        return Result<void>::Success();
    }
    if (model->fields.Size() >= model->fields.Capacity()) {
        const size_t nextCap = model->fields.Capacity() == 0u ? 8u : model->fields.Capacity() * 2u;
        if (!model->fields.Reserve(nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model fields array OOM", 5));
        }
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(DynamicField), alignof(DynamicField));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicField alloc OOM", 6));
    }
    DynamicField* f = ::new (mem) DynamicField(m_impl->allocator);
    f->name.Assign(fieldName);
    f->kind = UiFieldType::Int32;
    f->intValue = value;
    const bool bound = model->constructor.BindFunc(
        MakeRmlString(fieldName),
        [f](Rml::Variant& out) { out = f->intValue; },
        [f](const Rml::Variant& in) { f->intValue = in.Get<int32_t>(); });
    if (!bound) {
        f->~DynamicField();
        m_impl->allocator.DeallocateRaw(f, sizeof(DynamicField), alignof(DynamicField));
        return Result<void>::Failure(MakeStackError(ErrorCode::InternalError, "Rml BindFunc Int32 failed", 7));
    }
    (void)model->fields.TryPushBack(f);
    ++m_impl->stats.dynamicModelFieldCount;
    model->handle.DirtyVariable(Rml::String(f->name.CStr(), f->name.length));
    ++m_impl->stats.dynamicModelDirtyNotifications;
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetModelFloat32(StringView modelName, StringView fieldName, float value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u || !isfinite(value)) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid field name or non-finite float", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    DynamicModel* model = mRes.Value();
    DynamicField* field = UiWindowStackImpl::FindDynamicField(*model, fieldName);
    if (field != nullptr) {
        if (!field->declaredOnly && field->kind != UiFieldType::Float32) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
        }
        if (field->declaredOnly || field->floatValue != value) {
            field->kind = UiFieldType::Float32;
            field->declaredOnly = false;
            field->floatValue = value;
            model->handle.DirtyVariable(Rml::String(field->name.CStr(), field->name.length));
            ++m_impl->stats.dynamicModelDirtyNotifications;
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        return Result<void>::Success();
    }
    if (model->fields.Size() >= model->fields.Capacity()) {
        const size_t nextCap = model->fields.Capacity() == 0u ? 8u : model->fields.Capacity() * 2u;
        if (!model->fields.Reserve(nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model fields array OOM", 5));
        }
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(DynamicField), alignof(DynamicField));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicField alloc OOM", 6));
    }
    DynamicField* f = ::new (mem) DynamicField(m_impl->allocator);
    f->name.Assign(fieldName);
    f->kind = UiFieldType::Float32;
    f->floatValue = value;
    const bool bound = model->constructor.BindFunc(
        MakeRmlString(fieldName),
        [f](Rml::Variant& out) { out = f->floatValue; },
        [f](const Rml::Variant& in) {
            const float v = in.Get<float>();
            if (isfinite(v)) {
                f->floatValue = v;
            }
        });
    if (!bound) {
        f->~DynamicField();
        m_impl->allocator.DeallocateRaw(f, sizeof(DynamicField), alignof(DynamicField));
        return Result<void>::Failure(MakeStackError(ErrorCode::InternalError, "Rml BindFunc Float32 failed", 7));
    }
    (void)model->fields.TryPushBack(f);
    ++m_impl->stats.dynamicModelFieldCount;
    model->handle.DirtyVariable(Rml::String(f->name.CStr(), f->name.length));
    ++m_impl->stats.dynamicModelDirtyNotifications;
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetModelBool(StringView modelName, StringView fieldName, bool value) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid field name", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    DynamicModel* model = mRes.Value();
    DynamicField* field = UiWindowStackImpl::FindDynamicField(*model, fieldName);
    if (field != nullptr) {
        if (!field->declaredOnly && field->kind != UiFieldType::Bool) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
        }
        if (field->declaredOnly || field->boolValue != value) {
            field->kind = UiFieldType::Bool;
            field->declaredOnly = false;
            field->boolValue = value;
            model->handle.DirtyVariable(Rml::String(field->name.CStr(), field->name.length));
            ++m_impl->stats.dynamicModelDirtyNotifications;
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        return Result<void>::Success();
    }
    if (model->fields.Size() >= model->fields.Capacity()) {
        const size_t nextCap = model->fields.Capacity() == 0u ? 8u : model->fields.Capacity() * 2u;
        if (!model->fields.Reserve(nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model fields array OOM", 5));
        }
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(DynamicField), alignof(DynamicField));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicField alloc OOM", 6));
    }
    DynamicField* f = ::new (mem) DynamicField(m_impl->allocator);
    f->name.Assign(fieldName);
    f->kind = UiFieldType::Bool;
    f->boolValue = value;
    const bool bound = model->constructor.BindFunc(
        MakeRmlString(fieldName),
        [f](Rml::Variant& out) { out = f->boolValue; },
        [f](const Rml::Variant& in) { f->boolValue = in.Get<bool>(); });
    if (!bound) {
        f->~DynamicField();
        m_impl->allocator.DeallocateRaw(f, sizeof(DynamicField), alignof(DynamicField));
        return Result<void>::Failure(MakeStackError(ErrorCode::InternalError, "Rml BindFunc Bool failed", 7));
    }
    (void)model->fields.TryPushBack(f);
    ++m_impl->stats.dynamicModelFieldCount;
    model->handle.DirtyVariable(Rml::String(f->name.CStr(), f->name.length));
    ++m_impl->stats.dynamicModelDirtyNotifications;
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::DeclareTemplateField(StringView modelName, StringView fieldName) noexcept {
    return BindTextOrDeclare(modelName, fieldName, {}, true);
}

Result<void> UiWindowStack::SetModelText(StringView modelName, StringView fieldName, StringView utf8Text) noexcept {
    return BindTextOrDeclare(modelName, fieldName, utf8Text, false);
}

Result<void> UiWindowStack::BindTextOrDeclare(StringView modelName, StringView fieldName, StringView utf8Text,
                                               bool declaration) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (fieldName.IsEmpty() || fieldName.Size() >= 64u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid field name", 2));
    }
    if (!IsValidUtf8NoNul(utf8Text)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid UTF-8 text", 10));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    DynamicModel* model = mRes.Value();
    DynamicField* field = UiWindowStackImpl::FindDynamicField(*model, fieldName);
    if (field != nullptr) {
        if (declaration) return {};
        if (field->kind != UiFieldType::Text) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
        }
        if (field->declaredOnly || field->textValue.View() != utf8Text) {
            if (!field->textValue.TryAssign(utf8Text)) {
                return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model text OOM", 5));
            }
            field->declaredOnly = false;
            model->handle.DirtyVariable(Rml::String(field->name.CStr(), field->name.length));
            ++m_impl->stats.dynamicModelDirtyNotifications;
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        return Result<void>::Success();
    }
    if (model->fields.Size() >= model->fields.Capacity()) {
        const size_t nextCap = model->fields.Capacity() == 0u ? 8u : model->fields.Capacity() * 2u;
        if (!model->fields.Reserve(nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model fields array OOM", 6));
        }
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(DynamicField), alignof(DynamicField));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicField alloc OOM", 7));
    }
    DynamicField* f = ::new (mem) DynamicField(m_impl->allocator);
    f->name.Assign(fieldName);
    f->kind = UiFieldType::Text;
    f->declaredOnly = declaration;
    if (!f->textValue.TryAssign(utf8Text)) {
        f->~DynamicField();
        m_impl->allocator.DeallocateRaw(f, sizeof(DynamicField), alignof(DynamicField));
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model text OOM", 8));
    }
    const bool bound = model->constructor.BindFunc(
        MakeRmlString(fieldName),
        [f](Rml::Variant& out) {
            switch (f->kind) {
                case UiFieldType::Int32: out = f->intValue; break;
                case UiFieldType::Float32: out = f->floatValue; break;
                case UiFieldType::Bool: out = f->boolValue; break;
                case UiFieldType::Text: out = MakeRmlString(f->textValue.View()); break;
            }
        },
        [f](const Rml::Variant& in) {
            if (f->declaredOnly) return;
            switch (f->kind) {
                case UiFieldType::Int32: f->intValue = in.Get<int32_t>(); return;
                case UiFieldType::Float32: {
                    const float value = in.Get<float>();
                    if (isfinite(value)) f->floatValue = value;
                    return;
                }
                case UiFieldType::Bool: f->boolValue = in.Get<bool>(); return;
                case UiFieldType::Text: break;
            }
            const Rml::String s = in.Get<Rml::String>();
            const StringView sv(s.c_str(), s.size());
            if (IsValidUtf8NoNul(sv)) {
                (void)f->textValue.TryAssign(sv);
            }
        });
    if (!bound) {
        f->~DynamicField();
        m_impl->allocator.DeallocateRaw(f, sizeof(DynamicField), alignof(DynamicField));
        return Result<void>::Failure(MakeStackError(ErrorCode::InternalError, "Rml BindFunc Text failed", 9));
    }
    (void)model->fields.TryPushBack(f);
    ++m_impl->stats.dynamicModelFieldCount;
    model->handle.DirtyVariable(Rml::String(f->name.CStr(), f->name.length));
    ++m_impl->stats.dynamicModelDirtyNotifications;
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::GetModelInt32(StringView modelName, StringView fieldName,
                                          int32_t& outValue) const noexcept {
    outValue = 0;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const DynamicModel* model = m_impl->FindDynamicModelConst(modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "data model not found", 2));
    }
    const DynamicField* f = UiWindowStackImpl::FindDynamicFieldConst(*model, fieldName);
    if (f == nullptr || f->declaredOnly) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "field not found", 3));
    }
    if (f->kind != UiFieldType::Int32) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
    }
    outValue = f->intValue;
    return Result<void>::Success();
}

Result<void> UiWindowStack::GetModelFloat32(StringView modelName, StringView fieldName,
                                            float& outValue) const noexcept {
    outValue = 0.0f;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const DynamicModel* model = m_impl->FindDynamicModelConst(modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "data model not found", 2));
    }
    const DynamicField* f = UiWindowStackImpl::FindDynamicFieldConst(*model, fieldName);
    if (f == nullptr || f->declaredOnly) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "field not found", 3));
    }
    if (f->kind != UiFieldType::Float32) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
    }
    outValue = f->floatValue;
    return Result<void>::Success();
}

Result<void> UiWindowStack::GetModelBool(StringView modelName, StringView fieldName, bool& outValue) const noexcept {
    outValue = false;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const DynamicModel* model = m_impl->FindDynamicModelConst(modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "data model not found", 2));
    }
    const DynamicField* f = UiWindowStackImpl::FindDynamicFieldConst(*model, fieldName);
    if (f == nullptr || f->declaredOnly) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "field not found", 3));
    }
    if (f->kind != UiFieldType::Bool) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
    }
    outValue = f->boolValue;
    return Result<void>::Success();
}

Result<void> UiWindowStack::GetModelText(StringView modelName, StringView fieldName,
                                         UiFixedText<256>& outText) const noexcept {
    outText.Clear();
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const DynamicModel* model = m_impl->FindDynamicModelConst(modelName);
    if (model == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "data model not found", 2));
    }
    const DynamicField* f = UiWindowStackImpl::FindDynamicFieldConst(*model, fieldName);
    if (f == nullptr || f->declaredOnly) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "field not found", 3));
    }
    if (f->kind != UiFieldType::Text) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "field type mismatch", 4));
    }
    outText.Assign(f->textValue.View());
    return Result<void>::Success();
}

Result<void> UiWindowStack::BindModelLocalizedText(StringView modelName, StringView fieldName,
                                                   StringView localeKey) noexcept {
    if (localeKey.IsEmpty() || localeKey.Size() >= 128u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid localeKey", 1));
    }
    StringView initialText = localeKey;
    if (IsInitialized() && m_impl->localeResolver.resolveText != nullptr && !m_impl->activeLocaleTag.IsEmpty()) {
        StringView resolved{};
        if (m_impl->localeResolver.resolveText(m_impl->localeResolver.userData, m_impl->activeLocaleTag.View(),
                                               localeKey, resolved)) {
            initialText = resolved;
        }
    }
    const Result<void> setRes = SetModelText(modelName, fieldName, initialText);
    if (setRes.IsErr()) {
        return setRes;
    }
    DynamicModel* model = m_impl->FindDynamicModel(modelName);
    DynamicField* field = model != nullptr ? UiWindowStackImpl::FindDynamicField(*model, fieldName) : nullptr;
    if (field != nullptr) {
        field->hasLocaleKey = true;
        field->localeKey.Assign(localeKey);
    }
    return Result<void>::Success();
}

Result<void> UiWindowStack::BindModelAction(StringView modelName, StringView actionName, uint32_t actionId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (actionName.IsEmpty() || actionName.Size() >= 64u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid action name", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    Result<DynamicModel*> mRes = m_impl->EnsureDynamicModelInternal(rmlCtx, modelName);
    if (mRes.IsErr()) {
        return Result<void>::Failure(mRes.GetError());
    }
    DynamicModel* model = mRes.Value();
    if (DynamicAction* existing = UiWindowStackImpl::FindDynamicAction(*model, actionName); existing != nullptr) {
        existing->actionId = actionId;
        return Result<void>::Success();
    }
    if (model->actions.Size() >= model->actions.Capacity()) {
        const size_t nextCap = model->actions.Capacity() == 0u ? 8u : model->actions.Capacity() * 2u;
        if (!model->actions.Reserve(nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "model actions array OOM", 4));
        }
    }
    void* mem = m_impl->allocator.AllocateRaw(sizeof(DynamicAction), alignof(DynamicAction));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DynamicAction alloc OOM", 5));
    }
    DynamicAction* act = ::new (mem) DynamicAction{};
    act->actionName.Assign(actionName);
    act->actionId = actionId;
    act->owner = m_impl;
    const bool bound = model->constructor.BindEventCallback(
        MakeRmlString(actionName),
        [act](Rml::DataModelHandle /*handle*/, Rml::Event& event, const Rml::VariantList& args) {
            if (act->owner != nullptr) {
                act->owner->DispatchDynamicActionEvent(*act, event, args);
            }
        });
    if (!bound) {
        act->~DynamicAction();
        m_impl->allocator.DeallocateRaw(act, sizeof(DynamicAction), alignof(DynamicAction));
        return Result<void>::Failure(MakeStackError(ErrorCode::InternalError, "Rml BindEventCallback failed", 6));
    }
    (void)model->actions.TryPushBack(act);
    return Result<void>::Success();
}

void UiWindowStack::SetDispatchContext(uint64_t worldKey, uint64_t targetTick, uint64_t entityRef) noexcept {
    if (!IsInitialized()) {
        return;
    }
    const bool targetSwitched = (worldKey != m_impl->dispatchWorldKey) || (entityRef != m_impl->dispatchEntityRef);
    m_impl->dispatchWorldKey = worldKey;
    m_impl->dispatchTargetTick = targetTick;
    m_impl->dispatchEntityRef = entityRef;
    if (targetSwitched) {
        m_impl->stats.actionEventsDropped += static_cast<uint64_t>(m_impl->actionQueue.Size());
        m_impl->actionQueue.Clear();
        m_impl->stepDedup.Clear();
    }
    if (m_impl->ui != nullptr && m_impl->ui->IsInitialized()) {
        (void)m_impl->ui->SetDispatchContext(m_impl->context, worldKey, targetTick, entityRef);
    }
}

void UiWindowStack::BeginStep(uint64_t targetTick) noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->dispatchTargetTick = targetTick;
    m_impl->stepDedup.Clear();
    if (m_impl->ui != nullptr && m_impl->ui->IsInitialized()) {
        (void)m_impl->ui->BeginStep(m_impl->context, targetTick);
    }
}

Span<const UiActionEvent> UiWindowStack::PendingActionEvents() const noexcept {
    if (!IsInitialized() || m_impl->actionQueue.IsEmpty()) {
        return Span<const UiActionEvent>{};
    }
    return Span<const UiActionEvent>(m_impl->actionQueue.Data(), m_impl->actionQueue.Size());
}

size_t UiWindowStack::DrainActionEvents(Span<UiActionEvent> outEvents) noexcept {
    if (!IsInitialized() || m_impl->actionQueue.IsEmpty() || outEvents.IsEmpty()) {
        return 0u;
    }
    const size_t n =
        m_impl->actionQueue.Size() < outEvents.Size() ? m_impl->actionQueue.Size() : outEvents.Size();
    for (size_t i = 0u; i < n; ++i) {
        outEvents.Data()[i] = m_impl->actionQueue.Data()[i];
    }
    const size_t rem = m_impl->actionQueue.Size() - n;
    for (size_t i = 0u; i < rem; ++i) {
        m_impl->actionQueue.Data()[i] = m_impl->actionQueue.Data()[i + n];
    }
    for (size_t i = 0u; i < n; ++i) {
        m_impl->actionQueue.PopBack();
    }
    return n;
}

// ---- External-texture invalidation hooks ----

void UiWindowStack::NotifyFontChanged() noexcept {
    if (!IsInitialized()) {
        return;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->CancelActivePointerCapture(true, true, true);
    if (rmlCtx != nullptr) {
        m_impl->SyncUiSystemContext(rmlCtx, true);
    }
    m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::FontChanged, UiWindowHandle{}, StringView());
}

uint64_t UiWindowStack::GetTextureInvalidationEpoch() const noexcept {
    return IsInitialized() ? m_impl->textureInvalidationEpoch : 0u;
}

Span<const UiTextureInvalidationEvent> UiWindowStack::PendingTextureInvalidations() const noexcept {
    if (!IsInitialized() || m_impl->invalidationCount == 0u) {
        return Span<const UiTextureInvalidationEvent>{};
    }
    return Span<const UiTextureInvalidationEvent>(m_impl->invalidationQueue.Data(), m_impl->invalidationCount);
}

size_t UiWindowStack::DrainTextureInvalidations(Span<UiTextureInvalidationEvent> outEvents) noexcept {
    if (!IsInitialized() || m_impl->invalidationCount == 0u || outEvents.IsEmpty()) {
        return 0u;
    }
    const size_t avail = static_cast<size_t>(m_impl->invalidationCount);
    const size_t n = avail < outEvents.Size() ? avail : outEvents.Size();
    for (size_t i = 0u; i < n; ++i) {
        outEvents.Data()[i] = m_impl->invalidationQueue[i];
    }
    const size_t rem = avail - n;
    for (size_t i = 0u; i < rem; ++i) {
        m_impl->invalidationQueue[i] = m_impl->invalidationQueue[i + n];
    }
    m_impl->invalidationCount = static_cast<uint32_t>(rem);
    return n;
}

// ---- Window stack lifecycle operations ----

Result<void> UiWindowStack::ValidateWindowCandidate(const UiWindowDesc& desc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    if (desc.windowId.IsEmpty() || desc.windowId.Size() >= 64u) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "windowId empty or exceeds 63 bytes", 4));
    }
    if (desc.requiredHitElementIds.Size() > kMaxRequiredHitTargets) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "requiredHitElementIds exceeds max 8", 14));
    }
    if (desc.isHudLayer && desc.mode != UiWindowMode::Overlay) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "Layer 0 HUD must use UiWindowMode::Overlay", 11));
    }
    if (static_cast<uint8_t>(desc.sceneTransitionPolicy) >
        static_cast<uint8_t>(UiSceneTransitionPolicy::HideAndRestoreOnScene)) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid sceneTransitionPolicy", 15));
    }
    if (static_cast<uint8_t>(desc.interruptionPolicy) >
        static_cast<uint8_t>(UiInterruptionPolicy::CloseOnInterruption)) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid interruptionPolicy", 16));
    }
    Rml::SharedPtr<Rml::StyleSheetContainer> preSheet{};
    if (desc.applyInitialStyle) {
        Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
            m_impl->ParseStyleSheet(desc.stylePathOrContent, desc.isInlineStyle);
        if (sRes.IsErr()) {
            return Result<void>::Failure(sRes.GetError());
        }
        preSheet = std::move(sRes.Value());
    }
    Result<Rml::ElementDocument*> dRes =
        m_impl->LoadCandidateDocument(rmlCtx, desc.rmlPath, desc.rmlContent, desc.isInlineRml);
    if (dRes.IsErr()) {
        return Result<void>::Failure(dRes.GetError());
    }
    Rml::ElementDocument* tmpDoc = dRes.Value();
    if (tmpDoc != nullptr) {
        if (preSheet) {
            const uint64_t failuresBefore = m_impl->FontFailures();
            tmpDoc->SetStyleSheetContainer(preSheet);
            tmpDoc->UpdateDocument();
            if (m_impl->FontFailures() != failuresBefore) {
                m_impl->CloseDocumentSafe(rmlCtx, tmpDoc, false);
                return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "preflight font measurement failed"));
            }
        }
        m_impl->CloseDocumentSafe(rmlCtx, tmpDoc, false);
    }
    return Result<void>::Success();
}

Result<UiWindowPrepareTicket> UiWindowStack::BeginPushWindow(const UiWindowDesc& desc, bool preloadCandidate,
                                                             bool allowActiveSameId) noexcept {
    if (!IsInitialized()) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->hasPendingRefresh && !m_impl->stagedInvalidated) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidState, "cannot push window while locale refresh is pending", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    if (desc.windowId.IsEmpty() || desc.windowId.Size() >= 64u) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "windowId empty or exceeds 63 bytes", 4));
    }
    if (desc.requiredHitElementIds.Size() > kMaxRequiredHitTargets) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "requiredHitElementIds exceeds max 8", 14));
    }
    if (desc.isHudLayer && desc.mode != UiWindowMode::Overlay) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "Layer 0 HUD must use UiWindowMode::Overlay", 11));
    }
    if (static_cast<uint8_t>(desc.sceneTransitionPolicy) >
        static_cast<uint8_t>(UiSceneTransitionPolicy::HideAndRestoreOnScene)) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid sceneTransitionPolicy", 15));
    }
    if (static_cast<uint8_t>(desc.interruptionPolicy) >
        static_cast<uint8_t>(UiInterruptionPolicy::CloseOnInterruption)) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid interruptionPolicy", 16));
    }
    if (m_impl->FindPreparingSlotById(desc.windowId) >= 0) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::AlreadyExists, "windowId already preparing", 5));
    }
    if (desc.isHudLayer && m_impl->HasOtherHudSlot(desc.windowId)) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::AlreadyExists, "Layer 0 HUD already exists", 12));
    }

    bool queuedBehindClosing = false;
    bool replacingActiveSameId = false;
    uint32_t waitCloseSlot = 0u;
    uint32_t waitCloseGen = 0u;
    const int32_t existingOrderIdx = m_impl->FindOrderIndexById(desc.windowId);
    if (existingOrderIdx >= 0) {
        const uint32_t existSlot = m_impl->order[static_cast<uint32_t>(existingOrderIdx)];
        const WindowSlot* ews = m_impl->slotPtrs[existSlot];
        if (ews != nullptr && ews->state == UiWindowState::Closing) {
            if (m_impl->pendingReopenCount >= kMaxPendingRequests) {
                return Result<UiWindowPrepareTicket>::Failure(
                    MakeStackError(ErrorCode::OutOfCapacity, "pending reopen queue exhausted", 6));
            }
            queuedBehindClosing = true;
            waitCloseSlot = existSlot;
            waitCloseGen = ews->generation;
        } else if (allowActiveSameId && ews != nullptr && ews->state == UiWindowState::Active) {
            replacingActiveSameId = true;
        } else {
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::AlreadyExists, "duplicate active windowId", 5));
        }
    }

    if (!replacingActiveSameId && m_impl->count >= kMaxWindowStackDepth) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "window stack full", 7));
    }
    const uint32_t freeSlot = m_impl->FindFreeSlot();
    if (freeSlot >= kMaxWindowStackDepth) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "no free window slot", 8));
    }

    WindowSlot* ws = m_impl->AllocateWindowSlot(freeSlot);
    if (ws == nullptr) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfMemory, "WindowSlot allocation failed", 13));
    }
    if (desc.isInlineRml) {
        if (!ws->inlineRml.TryAssign(desc.rmlContent)) {
            m_impl->ClearWindowSlotToIdle(freeSlot, rmlCtx);
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::OutOfMemory, "inline RML copy OOM", 9));
        }
    }
    if (desc.applyInitialStyle && desc.isInlineStyle) {
        if (!ws->inlineStyle.TryAssign(desc.stylePathOrContent)) {
            m_impl->ClearWindowSlotToIdle(freeSlot, rmlCtx);
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::OutOfMemory, "inline style copy OOM", 10));
        }
    }

    // Optional early preload of candidate stylesheet + hidden document (isolated from input & focus!).
    Rml::SharedPtr<Rml::StyleSheetContainer> preSheet{};
    Rml::ElementDocument* preDoc = nullptr;
    if (preloadCandidate) {
        if (desc.applyInitialStyle) {
            Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
                m_impl->ParseStyleSheet(desc.stylePathOrContent, desc.isInlineStyle);
            if (sRes.IsErr()) {
                m_impl->ClearWindowSlotToIdle(freeSlot, rmlCtx);
                return Result<UiWindowPrepareTicket>::Failure(sRes.GetError());
            }
            preSheet = std::move(sRes.Value());
        }
        Result<Rml::ElementDocument*> dRes =
            m_impl->LoadCandidateDocument(rmlCtx, desc.rmlPath, desc.rmlContent, desc.isInlineRml);
        if (dRes.IsErr()) {
            m_impl->ClearWindowSlotToIdle(freeSlot, rmlCtx);
            return Result<UiWindowPrepareTicket>::Failure(dRes.GetError());
        }
        preDoc = dRes.Value();
        if (preSheet) {
            const uint64_t failuresBefore = m_impl->FontFailures();
            preDoc->SetStyleSheetContainer(preSheet);
            preDoc->UpdateDocument();
            if (m_impl->FontFailures() != failuresBefore) {
                m_impl->CloseDocumentSafe(rmlCtx, preDoc, false);
                m_impl->ClearWindowSlotToIdle(freeSlot, rmlCtx);
                return Result<UiWindowPrepareTicket>::Failure(
                    MakeStackError(ErrorCode::InvalidState, "preload font measurement failed"));
            }
        }
    }

    ws->state = UiWindowState::Preparing;
    ws->requestSeq = ++m_impl->nextRequestSeq;
    ws->closeRequestSeq = 0u;
    ws->documentVersion = ++m_impl->nextDocumentVersion;
    ws->targetId = EncodeWindowTargetId(m_impl->stackGeneration, freeSlot, ws->generation);
    ws->windowId.Assign(desc.windowId);
    ws->mode = desc.mode;
    ws->sceneTransitionPolicy = desc.sceneTransitionPolicy;
    ws->interruptionPolicy = desc.interruptionPolicy;
    ws->sceneEpoch = m_impl->EffectiveSceneEpoch();
    ws->isHudLayer = desc.isHudLayer;
    ws->handleBackAction = desc.handleBackAction;
    ws->closeOnBackdropClick = desc.closeOnBackdropClick;
    ws->visible = false;
    ws->hiddenBySceneTransition = false;
    ws->pausedByInterruption = false;
    ws->acceptingActions = false;
    ws->subscriptionsActive = false;
    ws->waitingForOldClose = queuedBehindClosing;
    ws->autoActivateOnOldClose = false;
    ws->payloadReady = false;
    ws->waitCloseSlot = waitCloseSlot;
    ws->waitCloseGen = waitCloseGen;
    ws->isInlineRml = desc.isInlineRml;
    ws->rmlPath.Assign(desc.rmlPath);
    ws->hasCustomStyle = desc.applyInitialStyle;
    ws->isInlineStyle = desc.isInlineStyle;
    if (desc.applyInitialStyle && !desc.isInlineStyle) {
        ws->stylePath.Assign(desc.stylePathOrContent);
    } else {
        ws->stylePath.Clear();
    }
    ws->defaultFocusElementId.Assign(desc.defaultFocusElementId);
    ws->backdropElementId.Assign(desc.backdropElementId);
    ws->savedFocusElementId.Clear();
    ws->savedFocusWasRoot = false;
    ws->requiredHitCount = 0u;
    for (size_t k = 0; k < desc.requiredHitElementIds.Size(); ++k) {
        ws->requiredHitIds[ws->requiredHitCount++].Assign(desc.requiredHitElementIds[k]);
    }
    ws->document = nullptr;
    ws->candidateDocument = preDoc;
    ws->candidateSheet = std::move(preSheet);

    if (queuedBehindClosing) {
        m_impl->pendingReopenSlots[m_impl->pendingReopenCount++] = freeSlot;
        ++m_impl->stats.reopenQueuedCount;
    }
    ++m_impl->stats.prepareStartedCount;
    m_impl->UpdateResourcePeaks();

    UiWindowPrepareTicket ticket{};
    ticket.handle = UiWindowHandle{freeSlot + 1u, ws->generation, m_impl->stackGeneration};
    ticket.requestSeq = ws->requestSeq;
    ticket.documentVersion = ws->documentVersion;
    ticket.windowId = ws->windowId;
    ticket.sceneEpoch = ws->sceneEpoch;
    return Result<UiWindowPrepareTicket>::Success(ticket);
}

Result<UiWindowHandle> UiWindowStack::CompletePushWindow(UiWindowPrepareTicket ticket,
                                                         const UiWindowPreparedPayload* payload) noexcept {
    if (!IsInitialized()) {
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    // 4-tuple + sceneEpoch async callback verification:
    // stackGeneration, slot+windowGeneration, requestSeq, documentVersion, sceneEpoch.
    const uint64_t effectiveEpoch = m_impl->EffectiveSceneEpoch();
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::StaleLease, "stale prepare ticket (stack/slot)", 3));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    WindowSlot* ws = m_impl->slotPtrs[slotIdx];
    if (ws == nullptr || ws->state != UiWindowState::Preparing || ws->generation != ticket.handle.generation ||
        ws->requestSeq != ticket.requestSeq || ws->documentVersion != ticket.documentVersion ||
        ws->sceneEpoch != ticket.sceneEpoch ||
        (ws->sceneTransitionPolicy == UiSceneTransitionPolicy::CloseOnSceneChange &&
         ticket.sceneEpoch != effectiveEpoch)) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch || (ws != nullptr && ws->sceneEpoch != ticket.sceneEpoch)) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::StaleLease, "stale prepare ticket (gen/req/docVer/sceneEpoch)", 4));
    }

    if (ws->waitingForOldClose) {
        // Deferred activation leaves the slot Preparing, but its completion is still single-use.
        if (ws->payloadReady || ws->autoActivateOnOldClose) {
            ++m_impl->stats.staleAsyncCompletionsRejected;
            return MakeStackError(ErrorCode::StaleLease, "prepare completion already accepted", 8);
        }
        // Stage payload copies FIRST so OOM never leaves partial mutations, and invalidate stale preloaded candidate!
        if (payload != nullptr) {
            if (payload->requiredHitElementIds.Size() > kMaxRequiredHitTargets) {
                return Result<UiWindowHandle>::Failure(
                    MakeStackError(ErrorCode::OutOfCapacity, "deferred payload requiredHitElementIds exceeds max 8", 7));
            }
            String stagedRml(m_impl->allocator);
            String stagedStyle(m_impl->allocator);
            if (payload->useOverrideRml && payload->isInlineRml) {
                if (!stagedRml.TryAssign(payload->rmlContent)) {
                    return Result<UiWindowHandle>::Failure(
                        MakeStackError(ErrorCode::OutOfMemory, "deferred payload RML OOM", 5));
                }
            }
            if (payload->applyStyle && payload->isInlineStyle) {
                if (!stagedStyle.TryAssign(payload->stylePathOrContent)) {
                    return Result<UiWindowHandle>::Failure(
                        MakeStackError(ErrorCode::OutOfMemory, "deferred payload style OOM", 6));
                }
            }
            if (payload->useOverrideRml) {
                if (ws->candidateDocument != nullptr) {
                    m_impl->CloseDocumentSafe(rmlCtx, ws->candidateDocument, true);
                    ws->candidateDocument = nullptr;
                }
                ws->isInlineRml = payload->isInlineRml;
                ws->rmlPath.Assign(payload->rmlPath);
                if (payload->isInlineRml) {
                    ws->inlineRml = std::move(stagedRml);
                } else {
                    ws->inlineRml.Release();
                }
            }
            if (payload->applyStyle) {
                ws->candidateSheet.reset();
                ws->hasCustomStyle = true;
                ws->isInlineStyle = payload->isInlineStyle;
                if (payload->isInlineStyle) {
                    ws->stylePath.Clear();
                    ws->inlineStyle = std::move(stagedStyle);
                } else {
                    ws->stylePath.Assign(payload->stylePathOrContent);
                    ws->inlineStyle.Release();
                }
            }
            if (!payload->requiredHitElementIds.IsEmpty()) {
                ws->requiredHitCount = 0u;
                for (size_t k = 0; k < payload->requiredHitElementIds.Size(); ++k) {
                    ws->requiredHitIds[ws->requiredHitCount++].Assign(payload->requiredHitElementIds[k]);
                }
            }
        }
        ws->payloadReady = true;
        return Result<UiWindowHandle>::Success(ticket.handle);
    }

    return m_impl->ActivatePreparingSlot(rmlCtx, slotIdx, payload);
}

Result<void> UiWindowStack::CancelPreparingWindow(UiWindowPrepareTicket ticket) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const uint64_t effectiveEpoch = m_impl->EffectiveSceneEpoch();
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale prepare ticket", 2));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    WindowSlot* ws = m_impl->slotPtrs[slotIdx];
    if (ws == nullptr || ws->state != UiWindowState::Preparing || ws->generation != ticket.handle.generation ||
        ws->requestSeq != ticket.requestSeq || ws->documentVersion != ticket.documentVersion ||
        ws->sceneEpoch != ticket.sceneEpoch) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch || (ws != nullptr && ws->sceneEpoch != ticket.sceneEpoch)) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale prepare ticket", 3));
    }

    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->RemovePendingReopenEntry(slotIdx);
    m_impl->ClearWindowSlotToIdle(slotIdx, rmlCtx);
    ++m_impl->stats.prepareCanceledCount;
    if (rmlCtx != nullptr) {
        UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    }
    m_impl->UpdateResourcePeaks();
    return Result<void>::Success();
}

Result<void> UiWindowStack::FailPreparingWindow(UiWindowPrepareTicket ticket) noexcept {
    return CancelPreparingWindow(ticket);
}

Result<UiWindowHandle> UiWindowStack::PushWindow(const UiWindowDesc& desc) noexcept {
    // Synchronous path goes through the exact same Idle -> Preparing -> Active state machine!
    Result<UiWindowPrepareTicket> prepRes = BeginPushWindow(desc, false);
    if (prepRes.IsErr()) {
        return Result<UiWindowHandle>::Failure(prepRes.GetError());
    }
    const UiWindowPrepareTicket ticket = prepRes.Value();
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    WindowSlot* ws = m_impl->slotPtrs[slotIdx];
    if (ws != nullptr && ws->waitingForOldClose) {
        ws->autoActivateOnOldClose = true;
        return Result<UiWindowHandle>::Success(ticket.handle);
    }
    return CompletePushWindow(ticket, nullptr);
}

Result<UiWindowCloseTicket> UiWindowStack::BeginCloseWindow(StringView windowId) noexcept {
    if (!IsInitialized()) {
        return Result<UiWindowCloseTicket>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiWindowCloseTicket>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    // Control event arriving during locale candidate preparation invalidates candidate FIRST (docs/ui.md §5.2).
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);

    // If window is still Preparing, cancel candidate immediately without touching live stack.
    const int32_t prepSlot = m_impl->FindPreparingSlotById(windowId);
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0 && prepSlot >= 0) {
        const WindowSlot& pws = *m_impl->slotPtrs[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, pws.generation, m_impl->stackGeneration};
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
        pt.sceneEpoch = pws.sceneEpoch;
        (void)CancelPreparingWindow(pt);
        UiWindowCloseTicket doneTicket{};
        doneTicket.handle = pt.handle;
        doneTicket.closeRequestSeq = ++m_impl->nextCloseRequestSeq;
        doneTicket.documentVersion = pt.documentVersion;
        doneTicket.windowId = pt.windowId;
        doneTicket.sceneEpoch = pt.sceneEpoch;
        return Result<UiWindowCloseTicket>::Success(doneTicket);
    }
    if (orderIdx < 0) {
        return Result<UiWindowCloseTicket>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    return Result<UiWindowCloseTicket>::Success(
        m_impl->TransitionActiveToClosing(rmlCtx, static_cast<uint32_t>(orderIdx)));
}

Result<UiWindowCloseTicket> UiWindowStack::BeginCloseWindow(UiWindowHandle handle) noexcept {
    if (!IsInitialized()) {
        return Result<UiWindowCloseTicket>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiWindowCloseTicket>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);

    const int32_t prepSlot = m_impl->FindPreparingSlotByHandle(handle);
    if (prepSlot >= 0) {
        const WindowSlot& pws = *m_impl->slotPtrs[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = handle;
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
        pt.sceneEpoch = pws.sceneEpoch;
        (void)CancelPreparingWindow(pt);
        UiWindowCloseTicket doneTicket{};
        doneTicket.handle = handle;
        doneTicket.closeRequestSeq = ++m_impl->nextCloseRequestSeq;
        doneTicket.documentVersion = pt.documentVersion;
        doneTicket.windowId = pt.windowId;
        doneTicket.sceneEpoch = pt.sceneEpoch;
        return Result<UiWindowCloseTicket>::Success(doneTicket);
    }

    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(handle);
    if (orderIdx < 0) {
        return Result<UiWindowCloseTicket>::Failure(
            MakeStackError(ErrorCode::StaleLease, "window handle invalid or stale", 3));
    }
    return Result<UiWindowCloseTicket>::Success(
        m_impl->TransitionActiveToClosing(rmlCtx, static_cast<uint32_t>(orderIdx)));
}

Result<void> UiWindowStack::CompleteCloseWindow(UiWindowCloseTicket ticket, UiWindowCloseReason /*reason*/) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const uint64_t effectiveEpoch = m_impl->EffectiveSceneEpoch();
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleCloseCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale close ticket", 3));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    const WindowSlot* ws = m_impl->slotPtrs[slotIdx];
    if (ws == nullptr || ws->state != UiWindowState::Closing || ws->generation != ticket.handle.generation ||
        ws->closeRequestSeq != ticket.closeRequestSeq || ws->documentVersion != ticket.documentVersion ||
        ws->sceneEpoch != ticket.sceneEpoch ||
        (ws->sceneTransitionPolicy == UiSceneTransitionPolicy::CloseOnSceneChange &&
         ticket.sceneEpoch != effectiveEpoch)) {
        ++m_impl->stats.staleCloseCompletionsRejected;
        if (ticket.sceneEpoch != effectiveEpoch || (ws != nullptr && ws->sceneEpoch != ticket.sceneEpoch)) {
            ++m_impl->stats.sceneStaleTicketsRejected;
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale or duplicate close completion", 4));
    }

    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(ticket.handle);
    if (orderIdx < 0) {
        ++m_impl->stats.staleCloseCompletionsRejected;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "closing window not on stack", 5));
    }

    const bool isMiddle = (static_cast<uint32_t>(orderIdx) + 1u < m_impl->count);
    if (isMiddle) {
        ++m_impl->stats.closeMiddleCount;
    } else {
        ++m_impl->stats.popCount;
    }
    m_impl->FinishClosingAtOrderIndex(rmlCtx, static_cast<uint32_t>(orderIdx), true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::PopWindow() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    if (m_impl->count == 0u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "window stack is empty", 3));
    }
    ++m_impl->stats.popCount;
    m_impl->CloseWindowAtOrderIndex(rmlCtx, m_impl->count - 1u, true);
    return Result<void>::Success();
}

Result<uint32_t> UiWindowStack::PopTo(StringView windowId) noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<uint32_t>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);

    const int32_t targetIdx = m_impl->FindOrderIndexById(windowId);
    if (targetIdx < 0) {
        return Result<uint32_t>::Failure(MakeStackError(ErrorCode::NotFound, "PopTo target windowId not found", 3));
    }
    const uint32_t targetU = static_cast<uint32_t>(targetIdx);
    const WindowSlot* targetSlot = m_impl->slotPtrs[m_impl->order[targetU]];
    if (targetSlot == nullptr || targetSlot->state != UiWindowState::Active) {
        return Result<uint32_t>::Failure(
            MakeStackError(ErrorCode::InvalidState, "PopTo target window is closing", 4));
    }
    const uint32_t toPop = m_impl->count - 1u - targetU;
    if (toPop == 0u) {
        return Result<uint32_t>::Success(0u);
    }

    const uint64_t prevCaptureTarget = m_impl->captureActive ? m_impl->capturedTargetId : 0u;
    m_impl->CancelActivePointerCapture(true, true);
    bool crossedBarrier = false;

    FixedArray<UiWindowHandle, kMaxWindowStackDepth> closedHandles{};
    FixedArray<UiFixedText<64>, kMaxWindowStackDepth> closedIds{};
    uint32_t closedEventCount = 0u;

    for (uint32_t k = 0; k < toPop; ++k) {
        const uint32_t topOrderIdx = m_impl->count - 1u;
        const uint32_t slotIdx = m_impl->order[topOrderIdx];
        WindowSlot& ws = *m_impl->slotPtrs[slotIdx];
        const bool wasClosing = (ws.state == UiWindowState::Closing);
        const uint32_t closedGen = ws.generation;
        const uint64_t poppedTargetId = ws.targetId;
        const UiFixedText<64> poppedWinId = ws.windowId;
        const UiWindowHandle poppedHandle{slotIdx + 1u, closedGen, m_impl->stackGeneration};

        if (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive) {
            crossedBarrier = true;
        }
        if (!wasClosing) {
            ++m_impl->stats.closeStartedCount;
        }
        if (m_impl->callbacks.onCancelTarget != nullptr && poppedTargetId != 0u &&
            poppedTargetId != prevCaptureTarget) {
            m_impl->callbacks.onCancelTarget(m_impl->callbacks.userData, poppedTargetId);
        }

        // Cancel any orphaned queued reopen waiting on this popped window so no Preparing slot leaks!
        for (uint32_t r = 0u; r < m_impl->pendingReopenCount;) {
            const uint32_t qSlot = m_impl->pendingReopenSlots[r];
            WindowSlot* qws = m_impl->slotPtrs[qSlot];
            if (qws != nullptr && qws->state == UiWindowState::Preparing && qws->waitingForOldClose &&
                ((qws->waitCloseSlot == slotIdx && qws->waitCloseGen == closedGen) ||
                 qws->windowId.Equals(poppedWinId.View()))) {
                m_impl->RemovePendingReopenEntry(qSlot);
                m_impl->ClearWindowSlotToIdle(qSlot, rmlCtx);
                ++m_impl->stats.prepareCanceledCount;
                continue;
            }
            ++r;
        }

        m_impl->ClearWindowSlotToIdle(slotIdx, rmlCtx);
        m_impl->RemoveTabGroupsForWindow(poppedWinId.View());
        m_impl->FinalizeConfirmGuardIfPending(poppedWinId.View(), UiConfirmOutcome::ClosedExternally);
        --m_impl->count;
        ++m_impl->stats.popCount;
        ++m_impl->stats.closeCompletedCount;
        if (closedEventCount < kMaxWindowStackDepth) {
            closedHandles[closedEventCount] = poppedHandle;
            closedIds[closedEventCount] = poppedWinId;
            ++closedEventCount;
        }
    }
    ++m_impl->stackMutationEpoch;
    m_impl->RecomputeBarrierCache();

    if (crossedBarrier) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusToTopVisible(rmlCtx, true);
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();

    for (uint32_t e = 0u; e < closedEventCount; ++e) {
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::WindowClosed, closedHandles[e],
                                        closedIds[e].View());
    }
    return Result<uint32_t>::Success(toPop);
}

Result<void> UiWindowStack::CloseWindow(StringView windowId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);

    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        const int32_t prepSlot = m_impl->FindPreparingSlotById(windowId);
        if (prepSlot >= 0) {
            const WindowSlot& pws = *m_impl->slotPtrs[static_cast<uint32_t>(prepSlot)];
            UiWindowPrepareTicket pt{};
            pt.handle = UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, pws.generation, m_impl->stackGeneration};
            pt.requestSeq = pws.requestSeq;
            pt.documentVersion = pws.documentVersion;
            pt.windowId = pws.windowId;
            pt.sceneEpoch = pws.sceneEpoch;
            return CancelPreparingWindow(pt);
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    const bool isMiddle = (static_cast<uint32_t>(orderIdx) + 1u < m_impl->count);
    if (isMiddle) {
        ++m_impl->stats.closeMiddleCount;
    } else {
        ++m_impl->stats.popCount;
    }
    m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(orderIdx), true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::CloseWindow(UiWindowHandle handle) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);

    const int32_t prepSlot = m_impl->FindPreparingSlotByHandle(handle);
    if (prepSlot >= 0) {
        const WindowSlot& pws = *m_impl->slotPtrs[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = handle;
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
        pt.sceneEpoch = pws.sceneEpoch;
        return CancelPreparingWindow(pt);
    }

    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(handle);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "window handle invalid or stale", 3));
    }
    const bool isMiddle = (static_cast<uint32_t>(orderIdx) + 1u < m_impl->count);
    if (isMiddle) {
        ++m_impl->stats.closeMiddleCount;
    } else {
        ++m_impl->stats.popCount;
    }
    m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(orderIdx), true);
    return Result<void>::Success();
}

void UiWindowStack::ClearAll() noexcept {
    if (!IsInitialized()) {
        return;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (m_impl->hasPendingRefresh) {
        m_impl->CleanupStagedRefresh(rmlCtx, false);
    }
    m_impl->InvalidatePendingThemeSwitch();
    if (m_impl->tabRuntime != nullptr) {
        while (!m_impl->tabRuntime->groups.IsEmpty()) {
            TabGroupInternal* g = m_impl->tabRuntime->groups.Data()[m_impl->tabRuntime->groups.Size() - 1u];
            m_impl->tabRuntime->groups.PopBack();
            if (g != nullptr) {
                g->~TabGroupInternal();
                m_impl->allocator.DeallocateRaw(g, sizeof(TabGroupInternal), alignof(TabGroupInternal));
            }
        }
    }
    if (m_impl->confirmRuntime != nullptr) {
        while (!m_impl->confirmRuntime->activeGuards.IsEmpty()) {
            const UiFixedText<64> winId = m_impl->confirmRuntime->activeGuards.Data()[0u].windowId;
            m_impl->FinalizeConfirmGuardIfPending(winId.View(), UiConfirmOutcome::ClosedExternally);
        }
    }
    const bool hadLiveWindows = m_impl->count > 0u;
    const bool hadBarrier = m_impl->cachedModalBarrierIndex >= 0;
    const bool hadGamepadConfirm = m_impl->gamepadConfirmHeld;
    const bool hadGamepadCancel = m_impl->gamepadCancelHeld;
    m_impl->gamepadConfirmHeld = false;
    m_impl->gamepadCancelHeld = false;
    if (rmlCtx != nullptr && (hadGamepadConfirm || hadGamepadCancel)) {
        if (hadGamepadConfirm) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, false, 0u);
        }
        if (hadGamepadCancel) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, false, 0u);
        }
    }
    m_impl->CancelActivePointerCapture(true, true, true);

    for (uint32_t i = 0; i < kMaxWindowStackDepth; ++i) {
        if (m_impl->slotPtrs[i] != nullptr) {
            m_impl->ClearWindowSlotToIdle(i, rmlCtx);
        }
    }
    m_impl->count = 0u;
    m_impl->pendingReopenCount = 0u;
    m_impl->preTransitionFocusedWindowId.Clear();
    m_impl->preInterruptionFocusedWindowId.Clear();
    ++m_impl->stackMutationEpoch;
    ++m_impl->stats.clearAllCount;
    m_impl->RecomputeBarrierCache();

    if (hadBarrier && rmlCtx != nullptr) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }
    if (rmlCtx != nullptr) {
        UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
        m_impl->SyncUiSystemContext(rmlCtx, true);
    } else {
        m_impl->focusedWindowId.Clear();
        m_impl->focusedElementId.Clear();
        m_impl->focusedOnRoot = false;
    }
    m_impl->UpdateResourcePeaks();
    if (hadLiveWindows) {
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::StackCleared, UiWindowHandle{}, StringView());
    }
    m_impl->NotifyStackObservers(UiWindowStackObserverEvent::StackCleared);
}

Result<void> UiWindowStack::FocusWindowElement(StringView windowId, StringView elementId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    if (barrierIdx >= 0 && orderIdx < barrierIdx) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "cannot focus window blocked by active modal barrier", 4));
    }
    WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws == nullptr || ws->state != UiWindowState::Active || !ws->visible || ws->document == nullptr ||
        ws->hiddenBySceneTransition || ws->pausedByInterruption) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "window is hidden, paused, or closing", 5));
    }
    Rml::Element* target =
        elementId.IsEmpty() ? static_cast<Rml::Element*>(ws->document) : FindElementByIdSafe(ws->document, elementId);
    if (target == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "focus target element not found", 6));
    }
    if (!IsElementFocusable(target)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "target element is not focusable", 7));
    }
    m_impl->ApplyFocusToWindow(rmlCtx, *ws, target, FocusCandidateKind::Default, false);
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

StringView UiWindowStack::GetFocusedWindowId() const noexcept {
    return IsInitialized() ? m_impl->focusedWindowId.View() : StringView();
}

StringView UiWindowStack::GetFocusedElementId() const noexcept {
    return IsInitialized() ? m_impl->focusedElementId.View() : StringView();
}

bool UiWindowStack::IsFocusedOnWindowRoot() const noexcept { return IsInitialized() && m_impl->focusedOnRoot; }

Result<UiInputRouteResult> UiWindowStack::ProcessPointerMove(int32_t x, int32_t y, uint64_t sequence) noexcept {
    return ProcessPointerMove(0u, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerMove(UiPointerId pointerId, int32_t x, int32_t y,
                                                             uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiInputRouteResult res{};
    if (m_impl->count == 0u) {
        return Result<UiInputRouteResult>::Success(res);
    }

    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y);
    res.clippedOut = hit.clippedOut;
    res.hitTargetId = hit.targetId;

    // C14-01 drag-out contract: if the captured primary pointer leaves its target or viewport,
    // click eligibility is permanently revoked for the remainder of this gesture (moving back does not restore it).
    if (m_impl->captureActive && pointerId == m_impl->capturedPointerId && m_impl->captureClickEligible) {
        int32_t vpW = 0;
        int32_t vpH = 0;
        float dpr = 1.0f;
        uint64_t layoutVer = 0u;
        (void)UiWindowStackBridge::GetContextViewport(*m_impl->ui, m_impl->context, vpW, vpH, dpr, layoutVer);
        const bool outsideVp = (vpW > 0 && vpH > 0) && (x < 0 || y < 0 || x >= vpW || y >= vpH);
        bool stillOnTarget = false;
        if (!outsideVp && hit.orderIndex >= 0 &&
            m_impl->order[static_cast<uint32_t>(hit.orderIndex)] == m_impl->capturedSlotIndex) {
            if (m_impl->captureIsBackdrop) {
                stillOnTarget = hit.hitBackdrop;
            } else if (!hit.hitBackdrop && hit.element != nullptr) {
                UiFixedText<64> moveId{};
                AssignElementId(hit.element, moveId);
                if (!m_impl->capturedElementId.IsEmpty()) {
                    stillOnTarget = moveId.Equals(m_impl->capturedElementId.View());
                } else {
                    stillOnTarget = (hit.element == m_impl->capturedElementPtr);
                }
            }
        }
        if (!stillOnTarget) {
            m_impl->captureClickEligible = false;
        }
    }

    if (hit.blockedByModal) {
        (void)rmlCtx->ProcessMouseLeave();
        res.consumed = true;
        res.blockedByModal = true;
        res.hitBackdrop = hit.hitBackdrop;
        if (hit.orderIndex >= 0) {
            const WindowSlot* hws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]];
            if (hws != nullptr) {
                res.hitWindowId = hws->windowId;
            }
        }
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    if (hit.orderIndex >= 0 && hit.element != nullptr) {
        (void)rmlCtx->ProcessMouseMove(x, y, 0);
        res.consumed = true;
        res.hitBackdrop = hit.hitBackdrop;
        const WindowSlot* hws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]];
        if (hws != nullptr) {
            res.hitWindowId = hws->windowId;
        }
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    (void)rmlCtx->ProcessMouseLeave();
    return Result<UiInputRouteResult>::Success(res);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerDown(UiPointerId pointerId, int32_t x, int32_t y,
                                                             uint64_t sequence) noexcept {
    return ProcessPointerDown(pointerId, UiPointerButton::Primary, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerDown(UiPointerId pointerId, UiPointerButton button, int32_t x,
                                                             int32_t y, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiInputRouteResult res{};
    if (m_impl->count == 0u) {
        if (button == UiPointerButton::Primary) {
            m_impl->RecordBackgroundPointerDown(pointerId);
        }
        return Result<UiInputRouteResult>::Success(res);
    }

    const bool modalActive = m_impl->cachedModalBarrierIndex >= 0;

    // Secondary / middle buttons MUST NEVER start primary capture, break primary capture, or close backdrop!
    if (button != UiPointerButton::Primary) {
        const UiWindowStackImpl::HitTestOutcome secHit = m_impl->HitTestAllowed(rmlCtx, x, y);
        ++m_impl->stats.secondaryButtonIgnoredCount;
        res.secondaryButtonIgnored = true;
        res.clippedOut = secHit.clippedOut;
        res.blockedByModal = secHit.blockedByModal || modalActive;
        res.hitBackdrop = secHit.hitBackdrop;
        res.hitTargetId = secHit.targetId;
        res.consumed = res.blockedByModal || (secHit.orderIndex >= 0 && secHit.element != nullptr);
        if (secHit.orderIndex >= 0) {
            const WindowSlot* hws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(secHit.orderIndex)]];
            if (hws != nullptr) {
                res.hitWindowId = hws->windowId;
            }
        }
        AssignElementId(secHit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    // Single-capture anti-takeover (C14-01 / docs/ui.md §5.2):
    // During an active capture, a second pointer MUST NOT take over or cancel the first pointer's press!
    if (m_impl->captureActive) {
        if (pointerId != m_impl->capturedPointerId) {
            ++m_impl->stats.secondPointerTakeoverBlockedCount;
            res.secondPointerBlocked = true;
            res.consumed = true;
            res.blockedByModal = modalActive;
            res.captureStarted = false;
            res.hitWindowId = m_impl->capturedWindowId;
            res.hitElementId = m_impl->capturedElementId;
            res.hitTargetId = m_impl->capturedTargetId;
            return Result<UiInputRouteResult>::Success(res);
        }
        // Duplicate Down from the same pointer replaces its own stale capture cleanly.
        m_impl->CancelActivePointerCapture(false, true);
    }

    if (m_impl->captureCanceled && pointerId == m_impl->canceledPointerId) {
        m_impl->captureCanceled = false;
    }

    if (m_impl->ui->GetInputModalityState(m_impl->context).activeModality == UiInputModality::Gamepad) {
        (void)SetInputModality(UiInputModality::KeyboardMouse);
    }

    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y, true);
    res.clippedOut = hit.clippedOut;
    res.hitTargetId = hit.targetId;

    if (hit.blockedByModal) {
        ++m_impl->stats.modalBlockedPointers;
        UiWindowStackBridge::RecordModalBlockedClick(*m_impl->ui, m_impl->context);
        res.consumed = true;
        res.blockedByModal = true;
        res.hitBackdrop = hit.hitBackdrop;
        if (hit.orderIndex >= 0) {
            const uint32_t slotIdx = m_impl->order[static_cast<uint32_t>(hit.orderIndex)];
            const WindowSlot* ws = m_impl->slotPtrs[slotIdx];
            if (ws != nullptr) {
                res.hitWindowId = ws->windowId;
                if (hit.hitBackdrop && ws->state == UiWindowState::Active && ws->acceptingActions &&
                    ws->closeOnBackdropClick) {
                    m_impl->captureActive = true;
                    m_impl->captureIsBackdrop = true;
                    m_impl->captureClickEligible = true;
                    m_impl->capturedPointerId = pointerId;
                    m_impl->capturedSlotIndex = slotIdx;
                    m_impl->capturedWindowGen = ws->generation;
                    m_impl->capturedDocGen = ws->documentGeneration;
                    m_impl->capturedDocVersion = ws->documentVersion;
                    m_impl->capturedInteractionGen = m_impl->interactionGeneration;
                    m_impl->capturedSurfaceVersion = m_impl->surfaceVersion;
                    m_impl->capturedWorldKey = m_impl->worldKey;
                    m_impl->capturedTargetId = ws->targetId;
                    m_impl->capturedWindowId = ws->windowId;
                    m_impl->capturedElementId = ws->backdropElementId;
                    m_impl->capturedElementPtr = nullptr;
                    res.captureStarted = true;
                } else if (hit.hitBackdrop && ws->state == UiWindowState::Active && !ws->closeOnBackdropClick) {
                    m_impl->NoteConfirmGuardBlockedRouting(ws->windowId.View());
                }
            }
        }
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    if (hit.orderIndex < 0 || hit.element == nullptr) {
        m_impl->RecordBackgroundPointerDown(pointerId);
        return Result<UiInputRouteResult>::Success(res);
    }

    const uint32_t slotIdx = m_impl->order[static_cast<uint32_t>(hit.orderIndex)];
    WindowSlot& ws = *m_impl->slotPtrs[slotIdx];
    UiFixedText<64> hitId{};
    AssignElementId(hit.element, hitId);

    m_impl->captureActive = true;
    m_impl->captureIsBackdrop = hit.hitBackdrop;
    m_impl->captureClickEligible = true;
    m_impl->capturedPointerId = pointerId;
    m_impl->capturedSlotIndex = slotIdx;
    m_impl->capturedWindowGen = ws.generation;
    m_impl->capturedDocGen = ws.documentGeneration;
    m_impl->capturedDocVersion = ws.documentVersion;
    m_impl->capturedInteractionGen = m_impl->interactionGeneration;
    m_impl->capturedSurfaceVersion = m_impl->surfaceVersion;
    m_impl->capturedWorldKey = m_impl->worldKey;
    m_impl->capturedTargetId = ws.targetId;
    m_impl->capturedWindowId = ws.windowId;
    m_impl->capturedElementId = hitId;
    m_impl->capturedElementPtr = hit.element;

    if (!hit.hitBackdrop) {
        (void)rmlCtx->ProcessMouseMove(x, y, 0);
        if (rmlCtx->GetHoverElement() == hit.element) {
            (void)rmlCtx->ProcessMouseButtonDown(0, 0);
        } else {
            Rml::Dictionary params;
            params["button"] = 0;
            params["mouse_x"] = x;
            params["mouse_y"] = y;
            hit.element->DispatchEvent(Rml::EventId::Mousedown, params);
        }
        if (IsElementFocusable(hit.element)) {
            m_impl->ApplyFocusToWindow(rmlCtx, ws, hit.element, FocusCandidateKind::Default, false);
        }
        m_impl->SyncUiSystemContext(rmlCtx, true);
    }

    res.consumed = true;
    res.hitBackdrop = hit.hitBackdrop;
    res.captureStarted = true;
    res.hitWindowId = ws.windowId;
    res.hitElementId = hitId;
    return Result<UiInputRouteResult>::Success(res);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerUp(UiPointerId pointerId, int32_t x, int32_t y,
                                                           uint64_t sequence) noexcept {
    return ProcessPointerUp(pointerId, UiPointerButton::Primary, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerUp(UiPointerId pointerId, UiPointerButton button, int32_t x,
                                                           int32_t y, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiInputRouteResult res{};
    const bool modalActive = m_impl->cachedModalBarrierIndex >= 0;

    // Secondary / middle button Up MUST NEVER complete/break a primary capture or close a modal backdrop!
    if (button != UiPointerButton::Primary) {
        ++m_impl->stats.secondaryButtonIgnoredCount;
        res.secondaryButtonIgnored = true;
        res.consumed = modalActive;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    // If a capture is active on ANOTHER pointer, this second pointer's Up MUST NOT release or break it!
    if (m_impl->captureActive && pointerId != m_impl->capturedPointerId) {
        bool bgCanceled = false;
        (void)m_impl->ConsumeBackgroundPointerUp(pointerId, bgCanceled);
        ++m_impl->stats.secondPointerTakeoverBlockedCount;
        res.secondPointerBlocked = true;
        res.consumed = modalActive;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    if (m_impl->captureCanceled && (!m_impl->captureActive) && pointerId == m_impl->canceledPointerId) {
        m_impl->captureCanceled = false;
        m_impl->canceledPointerId = 0u;
        ++m_impl->stats.canceledPointerReleases;
        res.captureCanceled = true;
        res.consumed = modalActive;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    if (!m_impl->captureActive) {
        bool bgCanceled = false;
        if (m_impl->ConsumeBackgroundPointerUp(pointerId, bgCanceled) && bgCanceled) {
            ++m_impl->stats.canceledPointerReleases;
            res.captureCanceled = true;
        }
        res.consumed = modalActive;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    const bool wasBackdrop = m_impl->captureIsBackdrop;
    const bool wasClickEligible = m_impl->captureClickEligible;
    const uint32_t capSlot = m_impl->capturedSlotIndex;
    const uint32_t capGen = m_impl->capturedWindowGen;
    const uint32_t capDocGen = m_impl->capturedDocGen;
    const uint64_t capDocVer = m_impl->capturedDocVersion;
    const uint64_t capIntGen = m_impl->capturedInteractionGen;
    const uint64_t capSurfVer = m_impl->capturedSurfaceVersion;
    const uint64_t capWorldKey = m_impl->capturedWorldKey;
    const UiFixedText<64> capWinId = m_impl->capturedWindowId;
    const UiFixedText<64> capElId = m_impl->capturedElementId;
    const Rml::Element* capElPtr = m_impl->capturedElementPtr;

    m_impl->captureActive = false;
    m_impl->captureIsBackdrop = false;
    m_impl->captureClickEligible = false;
    m_impl->capturedPointerId = 0u;
    m_impl->capturedSlotIndex = 0u;
    m_impl->capturedWindowGen = 0u;
    m_impl->capturedDocGen = 0u;
    m_impl->capturedDocVersion = 0u;
    m_impl->capturedInteractionGen = 0u;
    m_impl->capturedSurfaceVersion = 0u;
    m_impl->capturedWorldKey = 0u;
    m_impl->capturedTargetId = 0u;
    m_impl->capturedWindowId.Clear();
    m_impl->capturedElementId.Clear();
    m_impl->capturedElementPtr = nullptr;

    // Verify full identity tuple: window handle/gen, document gen/ver, interaction gen, surface/world, barrier!
    const int32_t capOrderIdx = m_impl->FindOrderIndexById(capWinId.View());
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    const WindowSlot* capWs = (capSlot < kMaxWindowStackDepth) ? m_impl->slotPtrs[capSlot] : nullptr;
    const bool identityValid = (capOrderIdx >= 0) &&
                               (m_impl->order[static_cast<uint32_t>(capOrderIdx)] == capSlot) &&
                               (capWs != nullptr) &&
                               (capWs->state == UiWindowState::Active) &&
                               (capWs->acceptingActions) &&
                               (capWs->generation == capGen) &&
                               (capWs->documentGeneration == capDocGen) &&
                               (capWs->documentVersion == capDocVer) &&
                               (capIntGen == m_impl->interactionGeneration) &&
                               (capSurfVer == m_impl->surfaceVersion) &&
                               (capWorldKey == m_impl->worldKey) &&
                               !(barrierIdx >= 0 && capOrderIdx < barrierIdx);
    if (!identityValid) {
        (void)rmlCtx->ProcessMouseLeave();
        (void)rmlCtx->ProcessMouseButtonUp(0, 0);
        ++m_impl->stats.canceledPointerReleases;
        res.captureCanceled = true;
        res.consumed = modalActive;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y, wasBackdrop);
    res.clippedOut = hit.clippedOut;
    res.hitTargetId = hit.targetId;

    if (wasBackdrop) {
        res.consumed = true;
        res.hitBackdrop = hit.hitBackdrop;
        res.blockedByModal = (capWs->mode != UiWindowMode::Overlay);
        res.hitWindowId = capWinId;
        if (wasClickEligible && hit.orderIndex == capOrderIdx && hit.hitBackdrop) {
            if (capWs->closeOnBackdropClick) {
                m_impl->RecordConfirmGuardOutcome(capWinId.View(), UiConfirmOutcome::DismissedByBackdrop);
                ++m_impl->stats.popCount;
                m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(capOrderIdx), true);
                res.backdropClosedWindow = true;
            } else {
                m_impl->NoteConfirmGuardBlockedRouting(capWinId.View());
            }
        }
        return Result<UiInputRouteResult>::Success(res);
    }

    bool sameTarget = false;
    if (wasClickEligible && hit.orderIndex == capOrderIdx && hit.element != nullptr && !hit.hitBackdrop) {
        UiFixedText<64> releaseId{};
        AssignElementId(hit.element, releaseId);
        if (!capElId.IsEmpty()) {
            sameTarget = releaseId.Equals(capElId.View());
        } else {
            sameTarget = (hit.element == capElPtr) && IsElementInDocumentFast(capWs->document, capElPtr);
        }
    }

    if (sameTarget) {
        const ConfirmClickAction guardAction = m_impl->EvaluateConfirmGuardClick(capWinId.View(), capElId.View());
        if (guardAction == ConfirmClickAction::Block) {
            (void)rmlCtx->ProcessMouseLeave();
            (void)rmlCtx->ProcessMouseButtonUp(0, 0);
            res.consumed = true;
            res.blockedByModal = true;
            res.triggeredClick = false;
            res.hitWindowId = capWinId;
            res.hitElementId = capElId;
            return Result<UiInputRouteResult>::Success(res);
        }

        (void)rmlCtx->ProcessMouseMove(x, y, 0);
        if (rmlCtx->GetHoverElement() == hit.element) {
            (void)rmlCtx->ProcessMouseButtonUp(0, 0);
        } else {
            (void)rmlCtx->ProcessMouseLeave();
            (void)rmlCtx->ProcessMouseButtonUp(0, 0);
            Rml::Dictionary params;
            params["button"] = 0;
            params["mouse_x"] = x;
            params["mouse_y"] = y;
            hit.element->DispatchEvent(Rml::EventId::Mouseup, params);
            hit.element->DispatchEvent(Rml::EventId::Click, params);
        }
        m_impl->SyncUiSystemContext(rmlCtx, true);

        if (guardAction == ConfirmClickAction::ConfirmedAutoClose ||
            guardAction == ConfirmClickAction::CanceledAutoClose) {
            const int32_t stillIdx = m_impl->FindOrderIndexById(capWinId.View());
            if (stillIdx >= 0) {
                ++m_impl->stats.popCount;
                m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(stillIdx), true);
            }
        }

        res.consumed = true;
        res.triggeredClick = true;
        res.hitWindowId = capWinId;
        res.hitElementId = capElId;
        return Result<UiInputRouteResult>::Success(res);
    }

    // Pointer was dragged out or released off target: end gesture with zero click!
    (void)rmlCtx->ProcessMouseLeave();
    (void)rmlCtx->ProcessMouseButtonUp(0, 0);
    res.consumed = modalActive;
    res.blockedByModal = modalActive;
    res.triggeredClick = false;
    return Result<UiInputRouteResult>::Success(res);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerCancel(UiPointerId pointerId, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiInputRouteResult res{};
    const bool modalActive = m_impl->cachedModalBarrierIndex >= 0;
    if (m_impl->captureActive && m_impl->capturedPointerId == pointerId) {
        m_impl->CancelActivePointerCapture(true, true);
        res.captureCanceled = true;
        res.consumed = true;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }
    bool bgCanceled = false;
    if (m_impl->ConsumeBackgroundPointerUp(pointerId, bgCanceled)) {
        res.captureCanceled = true;
    }
    res.consumed = modalActive;
    res.blockedByModal = modalActive;
    return Result<UiInputRouteResult>::Success(res);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerClick(int32_t x, int32_t y, uint64_t sequence) noexcept {
    Result<UiInputRouteResult> downRes = ProcessPointerDown(0u, UiPointerButton::Primary, x, y, sequence);
    if (downRes.IsErr()) {
        return downRes;
    }
    const UiInputRouteResult downVal = downRes.Value();
    if (!downVal.captureStarted) {
        return downRes;
    }
    return ProcessPointerUp(0u, UiPointerButton::Primary, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerWheel(int32_t x, int32_t y, float deltaX, float deltaY,
                                                              uint32_t modifiers, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!isfinite(deltaX) || !isfinite(deltaY)) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "non-finite pointer wheel delta", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiInputRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiInputRouteResult res{};
    if (m_impl->count == 0u) {
        return Result<UiInputRouteResult>::Success(res);
    }

    const bool modalActive = m_impl->cachedModalBarrierIndex >= 0;
    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y);
    res.clippedOut = hit.clippedOut;
    res.hitTargetId = hit.targetId;
    res.hitBackdrop = hit.hitBackdrop;

    if (hit.blockedByModal) {
        (void)rmlCtx->ProcessMouseLeave();
        ++m_impl->stats.modalBlockedPointers;
        res.consumed = true;
        res.blockedByModal = true;
        if (hit.orderIndex >= 0) {
            const WindowSlot* hws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]];
            if (hws != nullptr) {
                res.hitWindowId = hws->windowId;
            }
        }
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    if (hit.orderIndex >= 0 && hit.element != nullptr) {
        const WindowSlot* hws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]];
        if (hws != nullptr) {
            res.hitWindowId = hws->windowId;
        }
        AssignElementId(hit.element, res.hitElementId);
        if (m_impl->ui->GetInputModalityState(m_impl->context).activeModality == UiInputModality::Gamepad) {
            (void)SetInputModality(UiInputModality::KeyboardMouse);
        }
        (void)rmlCtx->ProcessMouseMove(x, y, 0);
        Rml::Element* hover = rmlCtx->GetHoverElement();
        if (hws != nullptr && hws->document != nullptr &&
            (hover == nullptr || hover->GetOwnerDocument() != hws->document)) {
            Rml::Dictionary scrollParams;
            scrollParams["mouse_x"] = x;
            scrollParams["mouse_y"] = y;
            scrollParams["wheel_delta_x"] = deltaX;
            scrollParams["wheel_delta_y"] = deltaY;
            if (hit.element->DispatchEvent(Rml::EventId::Mousescroll, scrollParams)) {
                if (Rml::Element* scroller = hit.element->GetClosestScrollableContainer(); scroller != nullptr) {
                    int32_t vpW = 0;
                    int32_t vpH = 0;
                    float dpr = 1.0f;
                    uint64_t layoutVer = 0u;
                    (void)UiWindowStackBridge::GetContextViewport(*m_impl->ui, m_impl->context, vpW, vpH, dpr,
                                                                  layoutVer);
                    const float unit = 80.0f * (dpr > 0.0f ? dpr : 1.0f);
                    scroller->SetScrollLeft(scroller->GetScrollLeft() + deltaX * unit);
                    scroller->SetScrollTop(scroller->GetScrollTop() + deltaY * unit);
                    hws->document->UpdateDocument();
                }
            }
        } else {
            const Result<bool> wheelRes =
                m_impl->ui->ProcessPointerWheel(m_impl->context, deltaX, deltaY, modifiers, sequence);
            if (wheelRes.IsErr()) {
                return Result<UiInputRouteResult>::Failure(wheelRes.GetError());
            }
        }
        m_impl->SyncUiSystemContext(rmlCtx, true);
        res.consumed = true;
        res.blockedByModal = modalActive;
        return Result<UiInputRouteResult>::Success(res);
    }

    (void)rmlCtx->ProcessMouseLeave();
    res.consumed = modalActive;
    res.blockedByModal = modalActive;
    return Result<UiInputRouteResult>::Success(res);
}

void UiWindowStack::CancelPointerCapture() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->CancelActivePointerCapture(true, true);
}

void UiWindowStack::OnWindowFocusLost() noexcept {
    if (!IsInitialized()) {
        return;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    // docs/ui.md §5.2: blur during pending locale preparation invalidates candidate FIRST!
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();
    // A platform blur may never produce the original key releases.
    m_impl->keyPresses = {};
    const bool hadGamepadConfirm = m_impl->gamepadConfirmHeld;
    const bool hadGamepadCancel = m_impl->gamepadCancelHeld;
    m_impl->gamepadConfirmHeld = false;
    m_impl->gamepadCancelHeld = false;
    if (rmlCtx != nullptr) {
        if (hadGamepadConfirm) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, false, 0u);
        }
        if (hadGamepadCancel) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, false, 0u);
        }
    }
    m_impl->CancelActivePointerCapture(true, true, true);
    if (rmlCtx != nullptr) {
        UiWindowStackBridge::InterruptHostTextInput(*m_impl->ui, m_impl->context);
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }
}

void UiWindowStack::OnSurfaceChanged(uint64_t newSurfaceVersion) noexcept {
    if (!IsInitialized()) {
        return;
    }
    if (newSurfaceVersion == 0u || newSurfaceVersion == m_impl->surfaceVersion) {
        ++m_impl->surfaceVersion;
    } else {
        m_impl->surfaceVersion = newSurfaceVersion;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();
    m_impl->CancelActivePointerCapture(true, true, true);
}

void UiWindowStack::OnWorldChanged(uint64_t newWorldKey) noexcept {
    if (!IsInitialized()) {
        return;
    }
    if (newWorldKey == 0u || newWorldKey == m_impl->worldKey) {
        ++m_impl->worldKey;
    } else {
        m_impl->worldKey = newWorldKey;
    }
    m_impl->dispatchWorldKey = m_impl->worldKey;
    m_impl->CancelFocusedKeys();
    m_impl->stats.actionEventsDropped += static_cast<uint64_t>(m_impl->actionQueue.Size());
    m_impl->actionQueue.Clear();
    m_impl->stepDedup.Clear();
    if (m_impl->ui != nullptr && m_impl->ui->IsInitialized()) {
        (void)m_impl->ui->SetDispatchContext(m_impl->context, m_impl->dispatchWorldKey, m_impl->dispatchTargetTick,
                                             m_impl->dispatchEntityRef);
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();
    // A world change also cancels reopens waiting behind a closing document. Their tickets
    // carry slot and document generations but cannot establish the new world's identity.
    bool canceled = false;
    for (uint32_t i = 0u; i < kMaxWindowStackDepth; ++i) {
        const WindowSlot* slot = m_impl->slotPtrs[i];
        if (slot != nullptr && slot->state == UiWindowState::Preparing) {
            m_impl->ClearWindowSlotToIdle(i, rmlCtx);
            ++m_impl->stats.prepareCanceledCount;
            canceled = true;
        }
    }
    m_impl->pendingReopenCount = 0u;
    if (canceled && rmlCtx != nullptr) {
        UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    }
    m_impl->CancelActivePointerCapture(true, true, true);
    if (rmlCtx != nullptr) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }
}

Result<void> UiWindowStack::OnSceneTransitionBegin(uint64_t nextSceneEpoch) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (nextSceneEpoch == 0u) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "nextSceneEpoch must be non-zero", 3));
    }
    if (nextSceneEpoch <= m_impl->currentSceneEpoch) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::StaleLease, "nextSceneEpoch must advance past currentSceneEpoch", 4));
    }
    if (m_impl->inSceneTransition) {
        if (nextSceneEpoch == m_impl->pendingSceneEpoch) {
            return Result<void>::Success();
        }
        if (nextSceneEpoch < m_impl->pendingSceneEpoch) {
            return Result<void>::Failure(
                MakeStackError(ErrorCode::StaleLease, "older scene transition epoch rejected", 5));
        }
    }

    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();

    if (!m_impl->inSceneTransition) {
        m_impl->preTransitionFocusedWindowId = m_impl->focusedWindowId;
    }
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws != nullptr && ws->state == UiWindowState::Active) {
            m_impl->SaveScrollState(*ws);
        }
    }
    if (!m_impl->focusedWindowId.IsEmpty()) {
        const int32_t focusIdx = m_impl->FindOrderIndexById(m_impl->focusedWindowId.View());
        if (focusIdx >= 0) {
            WindowSlot* fws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusIdx)]];
            if (fws != nullptr && fws->state == UiWindowState::Active) {
                m_impl->SaveCurrentWindowFocus(rmlCtx, *fws);
            }
        }
    }

    const uint64_t prevCaptureTarget = m_impl->captureActive ? m_impl->capturedTargetId : 0u;
    m_impl->CancelFocusedKeys();
    m_impl->CancelActivePointerCapture(true, true, true);

    m_impl->inSceneTransition = true;
    m_impl->pendingSceneEpoch = nextSceneEpoch;
    ++m_impl->stats.sceneTransitionBegins;

    // 1. Cancel any Preparing slots whose policy is CloseOnSceneChange (invalidates their tickets).
    for (uint32_t i = 0u; i < kMaxWindowStackDepth; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[i];
        if (ws != nullptr && ws->state == UiWindowState::Preparing &&
            ws->sceneTransitionPolicy == UiSceneTransitionPolicy::CloseOnSceneChange) {
            m_impl->RemovePendingReopenEntry(i);
            m_impl->ClearWindowSlotToIdle(i, rmlCtx);
            ++m_impl->stats.prepareCanceledCount;
            ++m_impl->stats.sceneClosedWindowCount;
        }
    }

    // 2. Process stacked windows top-down per UiSceneTransitionPolicy.
    FixedArray<UiWindowHandle, kMaxWindowStackDepth> closedHandles{};
    FixedArray<UiFixedText<64>, kMaxWindowStackDepth> closedIds{};
    uint32_t closedEventCount = 0u;
    FixedArray<uint32_t, kMaxPendingRequests> promoteSlots{};
    uint32_t promoteCount = 0u;
    const bool hadBarrierBefore = m_impl->cachedModalBarrierIndex >= 0;

    for (int32_t i = static_cast<int32_t>(m_impl->count) - 1; i >= 0; --i) {
        const uint32_t orderIdx = static_cast<uint32_t>(i);
        const uint32_t slotIdx = m_impl->order[orderIdx];
        WindowSlot* ws = m_impl->slotPtrs[slotIdx];
        if (ws == nullptr) {
            continue;
        }
        if (ws->sceneTransitionPolicy == UiSceneTransitionPolicy::CloseOnSceneChange) {
            const bool wasClosing = (ws->state == UiWindowState::Closing);
            const uint32_t closedGen = ws->generation;
            const uint64_t closedTargetId = ws->targetId;
            const UiFixedText<64> closedWinId = ws->windowId;
            const UiWindowHandle closedHandle{slotIdx + 1u, closedGen, m_impl->stackGeneration};

            if (!wasClosing) {
                ++m_impl->stats.closeStartedCount;
            }
            if (m_impl->callbacks.onCancelTarget != nullptr && closedTargetId != 0u &&
                closedTargetId != prevCaptureTarget) {
                m_impl->callbacks.onCancelTarget(m_impl->callbacks.userData, closedTargetId);
            }

            // Unlink any surviving queued reopen waiting on this closing window.
            for (uint32_t r = 0u; r < m_impl->pendingReopenCount;) {
                const uint32_t qSlot = m_impl->pendingReopenSlots[r];
                WindowSlot* qws = m_impl->slotPtrs[qSlot];
                if (qws != nullptr && qws->state == UiWindowState::Preparing && qws->waitingForOldClose &&
                    ((qws->waitCloseSlot == slotIdx && qws->waitCloseGen == closedGen) ||
                     qws->windowId.Equals(closedWinId.View()))) {
                    m_impl->RemovePendingReopenEntry(qSlot);
                    qws->waitingForOldClose = false;
                    if ((qws->autoActivateOnOldClose || qws->payloadReady) && promoteCount < kMaxPendingRequests) {
                        promoteSlots[promoteCount++] = qSlot;
                    }
                    continue;
                }
                ++r;
            }

            m_impl->ClearWindowSlotToIdle(slotIdx, rmlCtx);
            m_impl->RemoveTabGroupsForWindow(closedWinId.View());
            m_impl->FinalizeConfirmGuardIfPending(closedWinId.View(), UiConfirmOutcome::ClosedExternally);

            for (uint32_t k = orderIdx; k + 1u < m_impl->count; ++k) {
                m_impl->order[k] = m_impl->order[k + 1u];
            }
            --m_impl->count;
            ++m_impl->stackMutationEpoch;
            ++m_impl->stats.closeCompletedCount;
            ++m_impl->stats.sceneClosedWindowCount;

            if (closedEventCount < kMaxWindowStackDepth) {
                closedHandles[closedEventCount] = closedHandle;
                closedIds[closedEventCount] = closedWinId;
                ++closedEventCount;
            }
        } else if (ws->sceneTransitionPolicy == UiSceneTransitionPolicy::HideAndRestoreOnScene) {
            if (!ws->hiddenBySceneTransition) {
                ws->hiddenBySceneTransition = true;
                ws->acceptingActions = false;
                if (ws->state == UiWindowState::Active) {
                    ++m_impl->stats.sceneHiddenWindowCount;
                }
            }
        }
        // UiSceneTransitionPolicy::PersistAcrossScene stays active and visible.
    }

    m_impl->RecomputeBarrierCache();
    const bool hasBarrierAfter = m_impl->cachedModalBarrierIndex >= 0;
    if (hadBarrierBefore || hasBarrierAfter) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, m_impl->focusedWindowId.View(), true);
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();

    for (uint32_t e = 0u; e < closedEventCount; ++e) {
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::WindowClosed, closedHandles[e],
                                        closedIds[e].View());
    }
    for (uint32_t p = 0u; p < promoteCount; ++p) {
        (void)m_impl->ActivatePreparingSlot(rmlCtx, promoteSlots[p], nullptr);
    }
    m_impl->NotifyStackObservers(UiWindowStackObserverEvent::SceneOrInterruptionChanged);
    return Result<void>::Success();
}

Result<void> UiWindowStack::OnSceneTransitionComplete(uint64_t nextSceneEpoch) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (!m_impl->inSceneTransition) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "no scene transition in progress", 3));
    }
    if (nextSceneEpoch != m_impl->pendingSceneEpoch) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::StaleLease, "scene transition complete epoch mismatch", 4));
    }

    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();

    const bool hadBarrierBefore = m_impl->cachedModalBarrierIndex >= 0;
    m_impl->currentSceneEpoch = nextSceneEpoch;
    m_impl->pendingSceneEpoch = 0u;
    m_impl->inSceneTransition = false;
    ++m_impl->stats.sceneTransitionCompletes;

    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws != nullptr && ws->hiddenBySceneTransition) {
            ws->hiddenBySceneTransition = false;
            if (ws->state == UiWindowState::Active) {
                ws->acceptingActions = !ws->pausedByInterruption;
                ++m_impl->stats.sceneRestoredWindowCount;
            }
        }
    }

    ++m_impl->stackMutationEpoch;
    m_impl->RecomputeBarrierCache();
    const bool hasBarrierAfter = m_impl->cachedModalBarrierIndex >= 0;
    if (hadBarrierBefore != hasBarrierAfter) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws != nullptr && ws->visible && ws->state == UiWindowState::Active) {
            m_impl->RestoreScrollState(*ws);
        }
    }
    m_impl->RestoreFocusPreservingWindow(rmlCtx, m_impl->preTransitionFocusedWindowId.View(), true);
    m_impl->preTransitionFocusedWindowId.Clear();
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();
    m_impl->NotifyStackObservers(UiWindowStackObserverEvent::SceneOrInterruptionChanged);
    return Result<void>::Success();
}

bool UiWindowStack::IsInSceneTransition() const noexcept {
    return IsInitialized() && m_impl->inSceneTransition;
}

uint64_t UiWindowStack::CurrentSceneEpoch() const noexcept {
    return IsInitialized() ? m_impl->currentSceneEpoch : 0u;
}

Result<void> UiWindowStack::OnSystemInterruptionBegin(UiInterruptionReason reason) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (static_cast<uint8_t>(reason) > static_cast<uint8_t>(UiInterruptionReason::AudioOrCall)) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid UiInterruptionReason", 3));
    }

    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->InvalidatePendingThemeSwitch();

    if (m_impl->interruptionDepth == 0u) {
        m_impl->preInterruptionFocusedWindowId = m_impl->focusedWindowId;
        for (uint32_t i = 0u; i < m_impl->count; ++i) {
            WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
            if (ws != nullptr && ws->state == UiWindowState::Active) {
                m_impl->SaveScrollState(*ws);
            }
        }
        if (!m_impl->focusedWindowId.IsEmpty()) {
            const int32_t focusIdx = m_impl->FindOrderIndexById(m_impl->focusedWindowId.View());
            if (focusIdx >= 0) {
                WindowSlot* fws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusIdx)]];
                if (fws != nullptr && fws->state == UiWindowState::Active) {
                    m_impl->SaveCurrentWindowFocus(rmlCtx, *fws);
                }
            }
        }
    }

    const uint64_t prevCaptureTarget = m_impl->captureActive ? m_impl->capturedTargetId : 0u;
    m_impl->keyPresses = {};
    const bool hadGamepadConfirm = m_impl->gamepadConfirmHeld;
    const bool hadGamepadCancel = m_impl->gamepadCancelHeld;
    m_impl->gamepadConfirmHeld = false;
    m_impl->gamepadCancelHeld = false;
    if (hadGamepadConfirm) {
        (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, false, 0u);
    }
    if (hadGamepadCancel) {
        (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, false, 0u);
    }
    m_impl->CancelActivePointerCapture(true, true, true);
    ++m_impl->stats.interruptionCaptureCancelCount;
    UiWindowStackBridge::InterruptHostTextInput(*m_impl->ui, m_impl->context);
    UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);

    ++m_impl->interruptionDepth;
    m_impl->lastInterruptionReason = reason;
    ++m_impl->stats.interruptionBegins;

    // 1. Cancel any Preparing slots whose policy is CloseOnInterruption.
    for (uint32_t i = 0u; i < kMaxWindowStackDepth; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[i];
        if (ws != nullptr && ws->state == UiWindowState::Preparing &&
            ws->interruptionPolicy == UiInterruptionPolicy::CloseOnInterruption) {
            m_impl->RemovePendingReopenEntry(i);
            m_impl->ClearWindowSlotToIdle(i, rmlCtx);
            ++m_impl->stats.prepareCanceledCount;
            ++m_impl->stats.interruptionClosedWindowCount;
        }
    }

    // 2. Enforce per-window UiInterruptionPolicy top-down.
    FixedArray<UiWindowHandle, kMaxWindowStackDepth> closedHandles{};
    FixedArray<UiFixedText<64>, kMaxWindowStackDepth> closedIds{};
    uint32_t closedEventCount = 0u;
    FixedArray<uint32_t, kMaxPendingRequests> promoteSlots{};
    uint32_t promoteCount = 0u;

    for (int32_t i = static_cast<int32_t>(m_impl->count) - 1; i >= 0; --i) {
        const uint32_t orderIdx = static_cast<uint32_t>(i);
        const uint32_t slotIdx = m_impl->order[orderIdx];
        WindowSlot* ws = m_impl->slotPtrs[slotIdx];
        if (ws == nullptr) {
            continue;
        }
        if (ws->interruptionPolicy == UiInterruptionPolicy::CloseOnInterruption) {
            const bool wasClosing = (ws->state == UiWindowState::Closing);
            const uint32_t closedGen = ws->generation;
            const uint64_t closedTargetId = ws->targetId;
            const UiFixedText<64> closedWinId = ws->windowId;
            const UiWindowHandle closedHandle{slotIdx + 1u, closedGen, m_impl->stackGeneration};

            if (!wasClosing) {
                ++m_impl->stats.closeStartedCount;
            }
            if (m_impl->callbacks.onCancelTarget != nullptr && closedTargetId != 0u &&
                closedTargetId != prevCaptureTarget) {
                m_impl->callbacks.onCancelTarget(m_impl->callbacks.userData, closedTargetId);
            }

            for (uint32_t r = 0u; r < m_impl->pendingReopenCount;) {
                const uint32_t qSlot = m_impl->pendingReopenSlots[r];
                WindowSlot* qws = m_impl->slotPtrs[qSlot];
                if (qws != nullptr && qws->state == UiWindowState::Preparing && qws->waitingForOldClose &&
                    ((qws->waitCloseSlot == slotIdx && qws->waitCloseGen == closedGen) ||
                     qws->windowId.Equals(closedWinId.View()))) {
                    m_impl->RemovePendingReopenEntry(qSlot);
                    qws->waitingForOldClose = false;
                    if ((qws->autoActivateOnOldClose || qws->payloadReady) && promoteCount < kMaxPendingRequests) {
                        promoteSlots[promoteCount++] = qSlot;
                    }
                    continue;
                }
                ++r;
            }

            m_impl->ClearWindowSlotToIdle(slotIdx, rmlCtx);
            m_impl->RemoveTabGroupsForWindow(closedWinId.View());
            m_impl->FinalizeConfirmGuardIfPending(closedWinId.View(), UiConfirmOutcome::ClosedExternally);

            for (uint32_t k = orderIdx; k + 1u < m_impl->count; ++k) {
                m_impl->order[k] = m_impl->order[k + 1u];
            }
            --m_impl->count;
            ++m_impl->stackMutationEpoch;
            ++m_impl->stats.closeCompletedCount;
            ++m_impl->stats.interruptionClosedWindowCount;

            if (closedEventCount < kMaxWindowStackDepth) {
                closedHandles[closedEventCount] = closedHandle;
                closedIds[closedEventCount] = closedWinId;
                ++closedEventCount;
            }
        } else if (ws->interruptionPolicy == UiInterruptionPolicy::PauseAndCancelCaptures) {
            if (ws->state == UiWindowState::Active && !ws->pausedByInterruption) {
                ws->pausedByInterruption = true;
                ws->acceptingActions = false;
                ++m_impl->stats.interruptionPausedWindowCount;
            }
        }
        // UiInterruptionPolicy::PreserveState preserves its active state while captures are canceled.
    }

    m_impl->RecomputeBarrierCache();
    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, m_impl->focusedWindowId.View(), true);
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();

    for (uint32_t e = 0u; e < closedEventCount; ++e) {
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::WindowClosed, closedHandles[e],
                                        closedIds[e].View());
    }
    for (uint32_t p = 0u; p < promoteCount; ++p) {
        (void)m_impl->ActivatePreparingSlot(rmlCtx, promoteSlots[p], nullptr);
    }
    m_impl->NotifyStackObservers(UiWindowStackObserverEvent::SceneOrInterruptionChanged);
    return Result<void>::Success();
}

Result<void> UiWindowStack::OnSystemInterruptionEnd() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (m_impl->interruptionDepth == 0u) {
        return Result<void>::Success();
    }

    --m_impl->interruptionDepth;
    ++m_impl->stats.interruptionEnds;
    if (m_impl->interruptionDepth > 0u) {
        return Result<void>::Success();
    }

    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws != nullptr && ws->pausedByInterruption) {
            ws->pausedByInterruption = false;
            if (ws->state == UiWindowState::Active && !ws->hiddenBySceneTransition) {
                ws->acceptingActions = true;
            }
        }
    }

    m_impl->RecomputeBarrierCache();
    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws != nullptr && ws->visible && ws->state == UiWindowState::Active) {
            m_impl->RestoreScrollState(*ws);
        }
    }
    m_impl->RestoreFocusPreservingWindow(rmlCtx, m_impl->preInterruptionFocusedWindowId.View(), true);
    m_impl->preInterruptionFocusedWindowId.Clear();
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();
    m_impl->NotifyStackObservers(UiWindowStackObserverEvent::SceneOrInterruptionChanged);
    return Result<void>::Success();
}

bool UiWindowStack::IsInterrupted() const noexcept {
    return IsInitialized() && m_impl->interruptionDepth > 0u;
}

uint32_t UiWindowStack::GetInterruptionDepth() const noexcept {
    return IsInitialized() ? m_impl->interruptionDepth : 0u;
}

bool UiWindowStack::IsPointerCaptureActive() const noexcept { return IsInitialized() && m_impl->captureActive; }

UiPointerId UiWindowStack::GetCapturedPointerId() const noexcept {
    return (IsInitialized() && m_impl->captureActive) ? m_impl->capturedPointerId : UiPointerId{};
}

bool UiWindowStack::IsPointerCaptureClickEligible() const noexcept {
    return IsInitialized() && m_impl->captureActive && m_impl->captureClickEligible;
}

StringView UiWindowStack::GetCapturedWindowId() const noexcept {
    return (IsInitialized() && m_impl->captureActive) ? m_impl->capturedWindowId.View() : StringView();
}

StringView UiWindowStack::GetCapturedElementId() const noexcept {
    return (IsInitialized() && m_impl->captureActive) ? m_impl->capturedElementId.View() : StringView();
}

uint64_t UiWindowStack::HitTestTargetId(int32_t x, int32_t y) const noexcept {
    if (!IsInitialized() || m_impl->count == 0u) {
        return 0u;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return 0u;
    }
    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y);
    return (hit.orderIndex >= 0 && (hit.element != nullptr || hit.blockedByModal)) ? hit.targetId : 0u;
}

Result<UiKeyRouteResult> UiWindowStack::ProcessKeyEvent(uint32_t keyCode, bool pressed, uint64_t sequence) noexcept {
    return ProcessKeyEventWithModifiers(keyCode, pressed, 0u, sequence);
}

Result<UiKeyRouteResult> UiWindowStack::ProcessKeyEventWithModifiers(
    uint32_t keyCode, bool pressed, uint32_t modifiers, uint64_t sequence, bool repeat) noexcept {
    if (!IsInitialized()) {
        return Result<UiKeyRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiKeyRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);
    if (m_impl->ui->GetInputModalityState(m_impl->context).activeModality == UiInputModality::Gamepad) {
        (void)SetInputModality(UiInputModality::KeyboardMouse);
    }

    UiKeyRouteResult res{};
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    const bool modalBarrier = barrierIdx >= 0;

    res.focusedElementId = m_impl->focusedElementId;
    Rml::Element* focus = rmlCtx->GetFocusElement();
    const int32_t focusedIndex = focus ? m_impl->FindOrderIndexByDocument(focus->GetOwnerDocument()) : -1;
    const auto* target = focusedIndex >= 0 && focusedIndex >= barrierIdx
        ? m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusedIndex)]] : nullptr;
    const bool eligible = target && target->state == UiWindowState::Active && target->visible &&
                          target->acceptingActions && m_impl->focusedWindowId.Equals(target->windowId.View());
    if (eligible) res.targetWindowId = target->windowId;

    using KeyPress = UiWindowStackImpl::KeyPress;
    if (auto* key = m_impl->keyPresses.TryGet(keyCode)) {
        const bool held = *key == KeyPress::Passed || *key == KeyPress::Consumed;
        const bool initial = pressed && !repeat && *key == KeyPress::Idle;
        const bool deliver = initial || (held && (!pressed || repeat));
        res.consumedByUi = *key == KeyPress::Consumed || *key == KeyPress::Canceled ||
                           (pressed && repeat && !held);
        if (eligible && deliver) {
            const auto& stats = m_impl->stats;
            const uint64_t actions = stats.actionEventsDispatched + stats.actionEventsDropped;
            const bool editing = m_impl->ui->WantsTextInput(m_impl->context);
            const bool isActivationKey = (keyCode == 13u || keyCode == 136u || keyCode == 32u);
            const bool canKeyboardClick =
                focus != nullptr && focus->GetComputedValues().tab_index() == Rml::Style::TabIndex::Auto;
            const UiFixedText<64> targetWinId = target->windowId;
            UiFixedText<64> focusElId{};
            AssignElementId(focus, focusElId);
            ConfirmClickAction kbGuardAction = ConfirmClickAction::NotGuarded;
            if (pressed && !editing && isActivationKey && canKeyboardClick) {
                if (repeat) {
                    if (m_impl->FindConfirmGuardIndex(targetWinId.View()) >= 0) {
                        kbGuardAction = ConfirmClickAction::Block;
                    }
                } else {
                    kbGuardAction = m_impl->EvaluateConfirmGuardClick(targetWinId.View(), focusElId.View());
                }
            }
            if (kbGuardAction == ConfirmClickAction::Block) {
                res.consumedByUi = true;
                *key = KeyPress::Consumed;
            } else {
                const bool stopped = UiWindowStackBridge::DispatchFocusedKey(
                    *m_impl->ui, m_impl->context, keyCode, pressed, modifiers);
                // An RML callback can enqueue an action without stopping bubbling.
                // Such a shortcut must not also become a gameplay edge.
                res.consumedByUi |= stopped || editing ||
                    actions != stats.actionEventsDispatched + stats.actionEventsDropped;
                if (kbGuardAction == ConfirmClickAction::ConfirmedAutoClose ||
                    kbGuardAction == ConfirmClickAction::CanceledAutoClose) {
                    res.consumedByUi = true;
                    const int32_t stillIdx = m_impl->FindOrderIndexById(targetWinId.View());
                    if (stillIdx >= 0) {
                        ++m_impl->stats.popCount;
                        m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(stillIdx), true);
                    }
                    if (pressed) {
                        *key = KeyPress::Canceled;
                    }
                } else {
                    if (pressed) *key = (res.consumedByUi || modalBarrier) ? KeyPress::Consumed : KeyPress::Passed;
                    if (auto* next = rmlCtx->GetFocusElement(); next != focus) {
                        m_impl->CancelFocusedKeys();
                        if (next && next->GetOwnerDocument() == target->document) {
                            AssignElementId(next, m_impl->focusedElementId);
                            m_impl->focusedOnRoot = next == target->document;
                            m_impl->SyncUiSystemContext(rmlCtx, true);
                        }
                    }
                }
            }
        }
        if (!pressed) *key = KeyPress::Idle;
    }
    res.gameplayKeyEdge = UiWindowStackBridge::ProcessKeyCapture(
        *m_impl->ui, m_impl->context, keyCode, pressed, modalBarrier || res.consumedByUi);

    // Resolve topmost active target window (preferring focused window if active, else topmost active).
    auto pickTopActiveWindowId = [this]() noexcept -> UiFixedText<64> {
        for (int32_t i = static_cast<int32_t>(m_impl->count) - 1; i >= 0; --i) {
            const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(i)]];
            if (ws != nullptr && ws->state == UiWindowState::Active) {
                return ws->windowId;
            }
        }
        if (m_impl->count > 0u && m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]] != nullptr) {
            return m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
        }
        return UiFixedText<64>{};
    };

    res.consumedByControl = res.consumedByUi;
    if (modalBarrier) {
        res.consumedByUi = true;
        res.blockedByModal = true;
        res.gameplayKeyEdge = false;
        if (!eligible) res.targetWindowId = pickTopActiveWindowId();
        ++m_impl->stats.modalBlockedKeys;
        return Result<UiKeyRouteResult>::Success(res);
    }

    if (!eligible && m_impl->count > 0u) {
        res.targetWindowId = m_impl->focusedWindowId.IsEmpty() ? pickTopActiveWindowId() : m_impl->focusedWindowId;
    }
    return Result<UiKeyRouteResult>::Success(res);
}

Result<UiBackActionResult> UiWindowStack::ProcessBackAction(uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiBackActionResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiBackActionResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    // Control event arriving during locale candidate preparation invalidates candidate FIRST (docs/ui.md §5.2).
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);

    UiBackActionResult res{};
    if (m_impl->count == 0u) {
        return Result<UiBackActionResult>::Success(res);
    }

    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    const int32_t minIdx = barrierIdx >= 0 ? barrierIdx : 0;

    // Walk top-down: find first eligible window; Closing consumes once & stops;
    // non-dismissible Modal/Exclusive consumes & stops; single Back closes at most ONE layer!
    for (int32_t i = static_cast<int32_t>(m_impl->count) - 1; i >= minIdx; --i) {
        const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(i)]];
        if (ws == nullptr) {
            continue;
        }
        if (ws->state == UiWindowState::Closing) {
            res.handled = true;
            res.consumedWhileClosing = true;
            res.closedWindow = false;
            res.blockedByModal = (ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive);
            res.handledByWindowId = ws->windowId;
            res.newTopWindowId = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
            res.restoredFocusElementId = m_impl->focusedElementId;
            ++m_impl->stats.duplicateCloseConsumed;
            ++m_impl->stats.backActionsHandled;
            return Result<UiBackActionResult>::Success(res);
        }
        if (ws->state != UiWindowState::Active || !ws->visible || ws->hiddenBySceneTransition) {
            continue;
        }
        if (ws->pausedByInterruption) {
            if (ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive) {
                res.handled = true;
                res.blockedByModal = true;
                res.closedWindow = false;
                res.handledByWindowId = ws->windowId;
                res.newTopWindowId = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
                res.restoredFocusElementId = m_impl->focusedElementId;
                ++m_impl->stats.modalBlockedBackActions;
                ++m_impl->stats.backActionsHandled;
                return Result<UiBackActionResult>::Success(res);
            }
            continue;
        }
        if (ws->handleBackAction) {
            res.handled = true;
            res.closedWindow = true;
            res.handledByWindowId = ws->windowId;
            res.closedWindowId = ws->windowId;
            m_impl->RecordConfirmGuardOutcome(ws->windowId.View(), UiConfirmOutcome::DismissedByBack);
            if (static_cast<uint32_t>(i) + 1u < m_impl->count) {
                ++m_impl->stats.closeMiddleCount;
            } else {
                ++m_impl->stats.popCount;
            }
            ++m_impl->stats.backActionsHandled;
            m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(i), true);
            if (m_impl->count > 0u) {
                res.newTopWindowId = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
            }
            res.restoredFocusElementId = m_impl->focusedElementId;
            return Result<UiBackActionResult>::Success(res);
        }
        if (ws->mode == UiWindowMode::Modal || ws->mode == UiWindowMode::Exclusive) {
            res.handled = true;
            res.blockedByModal = true;
            res.closedWindow = false;
            res.handledByWindowId = ws->windowId;
            res.newTopWindowId = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
            res.restoredFocusElementId = m_impl->focusedElementId;
            m_impl->NoteConfirmGuardBlockedRouting(ws->windowId.View());
            ++m_impl->stats.modalBlockedBackActions;
            ++m_impl->stats.backActionsHandled;
            return Result<UiBackActionResult>::Success(res);
        }
    }

    if (barrierIdx >= 0) {
        res.handled = true;
        res.blockedByModal = true;
        res.handledByWindowId = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(barrierIdx)]]->windowId;
        res.newTopWindowId = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]]->windowId;
        res.restoredFocusElementId = m_impl->focusedElementId;
        ++m_impl->stats.modalBlockedBackActions;
        ++m_impl->stats.backActionsHandled;
    }
    return Result<UiBackActionResult>::Success(res);
}

Result<void> UiWindowStack::SetInputModality(UiInputModality modality) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (static_cast<uint8_t>(modality) > static_cast<uint8_t>(UiInputModality::Touch)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid UiInputModality", 2));
    }
    const UiInputModality prev = m_impl->ui->GetInputModalityState(m_impl->context).activeModality;
    const Result<void> setRes = m_impl->ui->SetInputModality(m_impl->context, modality);
    if (setRes.IsErr()) {
        return setRes;
    }
    if (prev != modality) {
        if (modality == UiInputModality::Gamepad) {
            if (m_impl->captureActive) {
                m_impl->CancelActivePointerCapture(true, true);
            }
        } else {
            m_impl->gamepadConfirmHeld = false;
            m_impl->gamepadCancelHeld = false;
        }
        const char* attrVal = ModalityAttrValue(modality);
        for (uint32_t i = 0u; i < m_impl->count; ++i) {
            WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
            if (ws != nullptr && ws->document != nullptr && ws->state == UiWindowState::Active) {
                ws->document->SetAttribute("data-input-modality", attrVal);
            }
        }
    }
    return Result<void>::Success();
}

UiInputModalityState UiWindowStack::GetInputModalityState() const noexcept {
    if (!IsInitialized()) {
        return UiInputModalityState{};
    }
    return m_impl->ui->GetInputModalityState(m_impl->context);
}

Result<UiKeyRouteResult> UiWindowStack::ProcessGamepadNavigation(UiGamepadNavAction action, bool pressed,
                                                                 uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<UiKeyRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (static_cast<uint8_t>(action) > static_cast<uint8_t>(UiGamepadNavAction::Cancel)) {
        return Result<UiKeyRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "invalid UiGamepadNavAction", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<UiKeyRouteResult>::Failure(
            MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    UiWindowStackBridge::SetNextSourceSequence(*m_impl->ui, m_impl->context, sequence);
    const Result<void> modRes = SetInputModality(UiInputModality::Gamepad);
    if (modRes.IsErr()) {
        return Result<UiKeyRouteResult>::Failure(modRes.GetError());
    }

    UiKeyRouteResult res{};
    if (m_impl->count == 0u) {
        if (!pressed) {
            if (action == UiGamepadNavAction::Confirm) {
                m_impl->gamepadConfirmHeld = false;
            } else if (action == UiGamepadNavAction::Cancel) {
                m_impl->gamepadCancelHeld = false;
            }
        }
        return Result<UiKeyRouteResult>::Success(res);
    }

    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    const bool modalBarrier = barrierIdx >= 0;
    const int32_t minIdx = modalBarrier ? barrierIdx : 0;

    // Single-shot debounce for Confirm / Cancel release edges even if focus/window changed while held.
    if (action == UiGamepadNavAction::Confirm && !pressed) {
        const bool wasHeld = m_impl->gamepadConfirmHeld;
        m_impl->gamepadConfirmHeld = false;
        if (wasHeld) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, false, sequence);
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        res.consumedByUi = modalBarrier;
        res.blockedByModal = modalBarrier;
        res.focusedElementId = m_impl->focusedElementId;
        res.targetWindowId = m_impl->focusedWindowId;
        return Result<UiKeyRouteResult>::Success(res);
    }
    if (action == UiGamepadNavAction::Cancel && !pressed) {
        const bool wasHeld = m_impl->gamepadCancelHeld;
        m_impl->gamepadCancelHeld = false;
        if (wasHeld) {
            (void)m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, false, sequence);
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        res.consumedByUi = modalBarrier;
        res.blockedByModal = modalBarrier;
        res.focusedElementId = m_impl->focusedElementId;
        res.targetWindowId = m_impl->focusedWindowId;
        return Result<UiKeyRouteResult>::Success(res);
    }

    // Resolve the eligible target window (focused window above barrier, or topmost active interactive window).
    WindowSlot* target = nullptr;
    if (!m_impl->focusedWindowId.IsEmpty()) {
        const int32_t focusIdx = m_impl->FindOrderIndexById(m_impl->focusedWindowId.View());
        if (focusIdx >= minIdx) {
            WindowSlot* cand = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusIdx)]];
            if (cand != nullptr && cand->state == UiWindowState::Active && cand->visible &&
                !cand->hiddenBySceneTransition && !cand->pausedByInterruption && cand->acceptingActions &&
                cand->document != nullptr) {
                target = cand;
            }
        }
    }
    if (target == nullptr) {
        for (int32_t i = static_cast<int32_t>(m_impl->count) - 1; i >= minIdx; --i) {
            WindowSlot* cand = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(i)]];
            if (cand != nullptr && cand->state == UiWindowState::Active && cand->visible &&
                !cand->hiddenBySceneTransition && !cand->pausedByInterruption && cand->acceptingActions &&
                cand->document != nullptr &&
                cand->document->GetComputedValues().focus() != Rml::Style::Focus::None) {
                target = cand;
                break;
            }
        }
    }

    if (target == nullptr) {
        if (modalBarrier) {
            res.consumedByUi = true;
            res.blockedByModal = true;
            res.consumedByControl = false;
            res.targetWindowId = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(barrierIdx)]]->windowId;
            res.focusedElementId = m_impl->focusedElementId;
            ++m_impl->stats.modalBlockedKeys;
        }
        return Result<UiKeyRouteResult>::Success(res);
    }

    const UiFixedText<64> targetWinId = target->windowId;
    res.targetWindowId = targetWinId;
    res.focusedElementId = m_impl->focusedElementId;

    // Helper: temporarily bind UiSystem's activeDocument to target->document so UiSystem::ProcessGamepadNavigation
    // strictly scopes focus collection & dispatch to this stack window (even beneath passive overlays).
    auto bindTargetDocument = [&]() noexcept {
        StringView backdropId{};
        if (modalBarrier) {
            const WindowSlot* bws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(barrierIdx)]];
            if (bws != nullptr) {
                backdropId = bws->backdropElementId.View();
            }
        }
        UiWindowStackBridge::SyncContextState(*m_impl->ui, m_impl->context, target->document, modalBarrier, backdropId,
                                              rmlCtx->GetFocusElement(), false, true);
    };

    if (action == UiGamepadNavAction::Cancel) {
        if (m_impl->gamepadCancelHeld) {
            res.consumedByUi = true;
            res.consumedByControl = true;
            res.blockedByModal = modalBarrier;
            return Result<UiKeyRouteResult>::Success(res);
        }
        m_impl->gamepadCancelHeld = true;
        if (m_impl->ui->GetImeState(m_impl->context).composing) {
            bindTargetDocument();
            const Result<bool> imeCancelRes =
                m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, true, sequence);
            m_impl->SyncUiSystemContext(rmlCtx, true);
            if (imeCancelRes.IsErr()) {
                return Result<UiKeyRouteResult>::Failure(imeCancelRes.GetError());
            }
            res.consumedByControl = imeCancelRes.Value();
            res.consumedByUi = imeCancelRes.Value() || modalBarrier;
            res.blockedByModal = modalBarrier;
            res.focusedElementId = m_impl->focusedElementId;
            return Result<UiKeyRouteResult>::Success(res);
        }
        const Result<UiBackActionResult> backRes = ProcessBackAction(sequence);
        if (backRes.IsErr()) {
            return Result<UiKeyRouteResult>::Failure(backRes.GetError());
        }
        if (backRes.Value().handled || backRes.Value().blockedByModal) {
            res.consumedByControl = backRes.Value().handled;
            res.consumedByUi = true;
            res.blockedByModal = backRes.Value().blockedByModal || modalBarrier;
            if (!backRes.Value().handledByWindowId.IsEmpty()) {
                res.targetWindowId = backRes.Value().handledByWindowId;
            }
            res.focusedElementId = m_impl->focusedElementId;
            return Result<UiKeyRouteResult>::Success(res);
        }
        bindTargetDocument();
        const Result<bool> escRes =
            m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Cancel, true, sequence);
        m_impl->SyncUiSystemContext(rmlCtx, true);
        if (escRes.IsErr()) {
            return Result<UiKeyRouteResult>::Failure(escRes.GetError());
        }
        res.consumedByControl = escRes.Value();
        res.consumedByUi = escRes.Value() || modalBarrier;
        res.blockedByModal = modalBarrier;
        res.focusedElementId = m_impl->focusedElementId;
        return Result<UiKeyRouteResult>::Success(res);
    }

    if (action == UiGamepadNavAction::Confirm) {
        if (m_impl->gamepadConfirmHeld) {
            res.consumedByUi = true;
            res.consumedByControl = true;
            res.blockedByModal = modalBarrier;
            return Result<UiKeyRouteResult>::Success(res);
        }
        m_impl->gamepadConfirmHeld = true;
        if (!m_impl->ui->GetImeState(m_impl->context).composing) {
            Rml::Element* focus = rmlCtx->GetFocusElement();
            if (focus == nullptr || focus == target->document || focus->GetOwnerDocument() != target->document ||
                !IsElementFocusable(focus)) {
                focus = FindFirstFocusableDescendant(target->document, m_impl->allocator,
                                                     m_impl->stats.fullTreeScanCount);
            }
            UiFixedText<64> focusElId{};
            AssignElementId(focus, focusElId);
            const ConfirmClickAction guardAction =
                m_impl->EvaluateConfirmGuardClick(targetWinId.View(), focusElId.View());
            if (guardAction == ConfirmClickAction::Block) {
                res.consumedByUi = true;
                res.consumedByControl = true;
                res.blockedByModal = modalBarrier;
                res.focusedElementId = focusElId;
                return Result<UiKeyRouteResult>::Success(res);
            }
            bindTargetDocument();
            const Result<bool> confRes =
                m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, true, sequence);
            if (confRes.IsErr()) {
                m_impl->SyncUiSystemContext(rmlCtx, false);
                return Result<UiKeyRouteResult>::Failure(confRes.GetError());
            }
            if (guardAction == ConfirmClickAction::ConfirmedAutoClose ||
                guardAction == ConfirmClickAction::CanceledAutoClose) {
                const int32_t stillIdx = m_impl->FindOrderIndexById(targetWinId.View());
                if (stillIdx >= 0) {
                    ++m_impl->stats.popCount;
                    m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(stillIdx), true);
                }
                res.consumedByUi = true;
                res.consumedByControl = true;
                res.blockedByModal = modalBarrier;
                res.focusedElementId = m_impl->focusedElementId;
                return Result<UiKeyRouteResult>::Success(res);
            }
            Rml::Element* nextFocus = rmlCtx->GetFocusElement();
            if (nextFocus != nullptr && nextFocus->GetOwnerDocument() == target->document) {
                m_impl->focusedWindowId = targetWinId;
                AssignElementId(nextFocus, m_impl->focusedElementId);
                m_impl->focusedOnRoot = (nextFocus == target->document);
                target->savedFocusElementId = m_impl->focusedElementId;
                target->savedFocusWasRoot = m_impl->focusedOnRoot;
            }
            m_impl->SyncUiSystemContext(rmlCtx, true);
            res.consumedByControl = confRes.Value();
            res.consumedByUi = confRes.Value() || modalBarrier;
            res.blockedByModal = modalBarrier;
            res.focusedElementId = m_impl->focusedElementId;
            return Result<UiKeyRouteResult>::Success(res);
        }
        bindTargetDocument();
        const Result<bool> imeConfRes =
            m_impl->ui->ProcessGamepadNavigation(m_impl->context, UiGamepadNavAction::Confirm, true, sequence);
        m_impl->SyncUiSystemContext(rmlCtx, true);
        if (imeConfRes.IsErr()) {
            return Result<UiKeyRouteResult>::Failure(imeConfRes.GetError());
        }
        res.consumedByControl = imeConfRes.Value();
        res.consumedByUi = imeConfRes.Value() || modalBarrier;
        res.blockedByModal = modalBarrier;
        res.focusedElementId = m_impl->focusedElementId;
        return Result<UiKeyRouteResult>::Success(res);
    }

    // Directional / FocusNext / FocusPrev navigation.
    Rml::Element* prevFocus = rmlCtx->GetFocusElement();
    bindTargetDocument();
    const Result<bool> navRes = m_impl->ui->ProcessGamepadNavigation(m_impl->context, action, pressed, sequence);
    if (navRes.IsErr()) {
        m_impl->SyncUiSystemContext(rmlCtx, false);
        return Result<UiKeyRouteResult>::Failure(navRes.GetError());
    }
    Rml::Element* nextFocus = rmlCtx->GetFocusElement();
    if (nextFocus != nullptr && nextFocus->GetOwnerDocument() == target->document) {
        if (nextFocus != prevFocus) {
            m_impl->CancelFocusedKeys();
            ++m_impl->stats.focusTransitions;
        }
        m_impl->focusedWindowId = targetWinId;
        AssignElementId(nextFocus, m_impl->focusedElementId);
        m_impl->focusedOnRoot = (nextFocus == target->document);
        target->savedFocusElementId = m_impl->focusedElementId;
        target->savedFocusWasRoot = m_impl->focusedOnRoot;
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    res.consumedByControl = navRes.Value();
    res.consumedByUi = navRes.Value() || modalBarrier;
    res.blockedByModal = modalBarrier;
    res.focusedElementId = m_impl->focusedElementId;
    return Result<UiKeyRouteResult>::Success(res);
}

// ---- Atomic two-phase locale refresh & high-level SetLocale() auto-relocalization ----

Result<void> UiWindowStack::BeginLocaleRefresh(const UiLocaleRefreshRequest& request) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->hasPendingRefresh) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "a locale refresh transaction is already pending", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    if (request.localeTag.IsEmpty()) {
        ++m_impl->stats.localeRefreshFailures;
        ++m_impl->stats.localeRollbacks;
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "localeTag cannot be empty", 4));
    }

    // Verify all overrides refer to live Active windows and fit requiredHitElementIds cap before staging anything.
    for (size_t k = 0; k < request.overrides.Size(); ++k) {
        if (request.overrides[k].requiredHitElementIds.Size() > kMaxRequiredHitTargets) {
            ++m_impl->stats.localeRefreshFailures;
            ++m_impl->stats.localeRollbacks;
            return Result<void>::Failure(MakeStackError(
                ErrorCode::OutOfCapacity, "locale refresh override requiredHitElementIds exceeds max 8", 10));
        }
        const int32_t idx = m_impl->FindOrderIndexById(request.overrides[k].windowId);
        if (idx < 0 ||
            m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(idx)]]->state != UiWindowState::Active) {
            ++m_impl->stats.localeRefreshFailures;
            ++m_impl->stats.localeRollbacks;
            return Result<void>::Failure(
                MakeStackError(ErrorCode::NotFound, "locale refresh override references unknown/inactive windowId", 5));
        }
    }

    // Parse optional global stylesheet first.
    Rml::SharedPtr<Rml::StyleSheetContainer> globalSheet{};
    if (request.applyGlobalStyle) {
        Result<Rml::SharedPtr<Rml::StyleSheetContainer>> gRes =
            m_impl->ParseStyleSheet(request.globalStylePathOrContent, request.isInlineGlobalStyle);
        if (gRes.IsErr()) {
            ++m_impl->stats.localeRefreshFailures;
            ++m_impl->stats.localeRollbacks;
            return Result<void>::Failure(gRes.GetError());
        }
        globalSheet = std::move(gRes.Value());
    }

    if (!m_impl->AllocateStagedSlots(m_impl->count)) {
        ++m_impl->stats.localeRefreshFailures;
        ++m_impl->stats.localeRollbacks;
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "staged refresh slots OOM", 9));
    }

    // Snapshot IME, scroll, and identity state WITHOUT mutating live windows or canceling live capture!
    m_impl->stagedImeState = m_impl->ui->GetImeState(m_impl->context);
    m_impl->stagedSurfaceVersion = m_impl->surfaceVersion;
    m_impl->stagedWorldKey = m_impl->worldKey;
    m_impl->stagedStackMutationEpoch = m_impl->stackMutationEpoch;
    m_impl->stagedInteractionGen = m_impl->interactionGeneration;
    m_impl->stagedVerifyHitTargets = request.verifyCriticalHitTargets;

    const int32_t exclusiveBase = m_impl->cachedExclusiveBaseIndex;

    m_impl->stagedCount = m_impl->count;
    for (uint32_t i = 0; i < m_impl->count; ++i) {
        const uint32_t slotIdx = m_impl->order[i];
        WindowSlot& ws = *m_impl->slotPtrs[slotIdx];
        m_impl->SaveScrollState(ws);

        StagedRefreshSlot& st = m_impl->stagedSlots[i];
        st.active = true;
        st.slotIndex = slotIdx;
        st.expectedWindowGen = ws.generation;
        st.expectedDocGen = ws.documentGeneration;
        st.expectedDocVersion = ws.documentVersion;
        st.replaceDocument = false;
        st.replaceStyle = false;
        st.candidateDoc = nullptr;
        st.candidateSheet.reset();
        st.newInlineRml.Release();
        st.newInlineStyle.Release();
        st.newRmlPath.Clear();
        st.newStylePath.Clear();
        st.requiredHitCount = 0u;

        const UiWindowReloadSpec* ov = nullptr;
        for (size_t k = 0; k < request.overrides.Size(); ++k) {
            if (ws.windowId.Equals(request.overrides[k].windowId)) {
                ov = &request.overrides[k];
                break;
            }
        }

        if (ov != nullptr && !ov->requiredHitElementIds.IsEmpty()) {
            const size_t nReq = ov->requiredHitElementIds.Size() < kMaxRequiredHitTargets
                                    ? ov->requiredHitElementIds.Size()
                                    : kMaxRequiredHitTargets;
            for (size_t k = 0; k < nReq; ++k) {
                st.requiredHitIds[st.requiredHitCount++].Assign(ov->requiredHitElementIds[k]);
            }
        }

        const bool wantReloadDoc = request.reloadAllDocuments || (ov != nullptr && ov->reloadDocument);
        const bool wantStyle = (ov != nullptr && ov->applyStyle) || request.applyGlobalStyle;

        if (wantStyle) {
            if (ov != nullptr && ov->applyStyle) {
                Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
                    m_impl->ParseStyleSheet(ov->stylePathOrContent, ov->isInlineStyle);
                if (sRes.IsErr()) {
                    m_impl->CleanupStagedRefresh(rmlCtx, true);
                    ++m_impl->stats.localeRefreshFailures;
                    ++m_impl->stats.localeRollbacks;
                    return Result<void>::Failure(sRes.GetError());
                }
                st.candidateSheet = std::move(sRes.Value());
                st.replaceStyle = true;
                st.newIsInlineStyle = ov->isInlineStyle;
                if (ov->isInlineStyle) {
                    if (!st.newInlineStyle.TryAssign(ov->stylePathOrContent)) {
                        m_impl->CleanupStagedRefresh(rmlCtx, true);
                        ++m_impl->stats.localeRefreshFailures;
                        ++m_impl->stats.localeRollbacks;
                        return Result<void>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "staged inline style OOM", 6));
                    }
                } else {
                    st.newStylePath.Assign(ov->stylePathOrContent);
                }
            } else if (globalSheet) {
                st.candidateSheet = globalSheet;
                st.replaceStyle = true;
                st.newIsInlineStyle = request.isInlineGlobalStyle;
                if (request.isInlineGlobalStyle) {
                    if (!st.newInlineStyle.TryAssign(request.globalStylePathOrContent)) {
                        m_impl->CleanupStagedRefresh(rmlCtx, true);
                        ++m_impl->stats.localeRefreshFailures;
                        ++m_impl->stats.localeRollbacks;
                        return Result<void>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "staged global style OOM", 7));
                    }
                } else {
                    st.newStylePath.Assign(request.globalStylePathOrContent);
                }
            }
        }

        if (wantReloadDoc) {
            const bool useInline = (ov != nullptr && (ov->isInlineRml || !ov->rmlPath.IsEmpty()))
                                       ? ov->isInlineRml
                                       : ws.isInlineRml;
            const StringView rmlPath = (ov != nullptr && !ov->rmlPath.IsEmpty()) ? ov->rmlPath : ws.rmlPath.View();
            const StringView rmlContent = (ov != nullptr && ov->isInlineRml) ? ov->rmlContent : ws.inlineRml.View();

            Result<Rml::ElementDocument*> candRes =
                m_impl->LoadCandidateDocument(rmlCtx, rmlPath, rmlContent, useInline);
            if (candRes.IsErr()) {
                m_impl->CleanupStagedRefresh(rmlCtx, true);
                ++m_impl->stats.localeRefreshFailures;
                ++m_impl->stats.localeRollbacks;
                return Result<void>::Failure(candRes.GetError());
            }
            st.candidateDoc = candRes.Value();
            if (st.candidateSheet) {
                st.candidateDoc->SetStyleSheetContainer(st.candidateSheet);
            } else if (ws.hasCustomStyle) {
                const StringView prevStyle = ws.isInlineStyle ? ws.inlineStyle.View() : ws.stylePath.View();
                Result<Rml::SharedPtr<Rml::StyleSheetContainer>> prevSheetRes =
                    m_impl->ParseStyleSheet(prevStyle, ws.isInlineStyle);
                if (prevSheetRes.IsErr()) {
                    m_impl->CleanupStagedRefresh(rmlCtx, true);
                    ++m_impl->stats.localeRefreshFailures;
                    ++m_impl->stats.localeRollbacks;
                    return Result<void>::Failure(prevSheetRes.GetError());
                }
                st.candidateDoc->SetStyleSheetContainer(prevSheetRes.Value());
            }
            st.candidateDoc->UpdateDocument();

            // C15-01 §5.2 item 2: verify critical interactive elements with IsHitTarget semantics!
            const bool willBeVisible = static_cast<int32_t>(i) >= exclusiveBase;
            if (!m_impl->deferBeginHitValidation && willBeVisible &&
                (st.requiredHitCount > 0u || request.verifyCriticalHitTargets)) {
                Result<void> hitValid = m_impl->ValidateCandidateHitTargets(
                    rmlCtx, st.candidateDoc, st.requiredHitIds, st.requiredHitCount, ws.defaultFocusElementId.View(),
                    request.verifyCriticalHitTargets, true);
                if (hitValid.IsErr()) {
                    m_impl->CleanupStagedRefresh(rmlCtx, true);
                    ++m_impl->stats.localeRefreshFailures;
                    ++m_impl->stats.localeRollbacks;
                    return hitValid;
                }
            }

            st.replaceDocument = true;
            st.newIsInlineRml = useInline;
            st.newRmlPath.Assign(rmlPath);
            if (useInline) {
                if (!st.newInlineRml.TryAssign(rmlContent)) {
                    m_impl->CleanupStagedRefresh(rmlCtx, true);
                    ++m_impl->stats.localeRefreshFailures;
                    ++m_impl->stats.localeRollbacks;
                    return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "staged inline RML OOM", 8));
                }
            }
        }
    }

    m_impl->hasPendingRefresh = true;
    m_impl->stagedInvalidated = false;
    m_impl->stagedValidated = false;
    m_impl->stagedLocaleTag.Assign(request.localeTag);
    m_impl->stagedLocaleGeneration = request.localeGeneration;
    m_impl->UpdateResourcePeaks();
    return Result<void>::Success();
}

Result<void> UiWindowStack::ValidateBeforeCommitLocaleRefresh(uint64_t expectedLocaleGeneration,
                                                              uint64_t expectedSurfaceVersion) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!m_impl->hasPendingRefresh) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "no pending locale refresh transaction", 2));
    }
    if (m_impl->stagedInvalidated) {
        m_impl->stagedValidated = false;
        return Result<void>::Failure(
            MakeStackError(ErrorCode::StaleLease, "pending locale refresh invalidated by close/blur/surface change", 3));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        m_impl->stagedValidated = false;
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 4));
    }
    if (expectedLocaleGeneration != 0u && m_impl->stagedLocaleGeneration != expectedLocaleGeneration) {
        m_impl->stagedValidated = false;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "locale generation mismatch", 5));
    }
    if (m_impl->surfaceVersion != m_impl->stagedSurfaceVersion ||
        (expectedSurfaceVersion != 0u && m_impl->surfaceVersion != expectedSurfaceVersion)) {
        m_impl->stagedValidated = false;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "surface version changed", 6));
    }
    if (m_impl->worldKey != m_impl->stagedWorldKey || m_impl->stackMutationEpoch != m_impl->stagedStackMutationEpoch ||
        m_impl->count != m_impl->stagedCount) {
        m_impl->stagedValidated = false;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "window stack mutated before commit", 7));
    }

    const int32_t exclusiveBase = m_impl->cachedExclusiveBaseIndex;
    for (uint32_t i = 0; i < m_impl->stagedCount; ++i) {
        const StagedRefreshSlot& st = m_impl->stagedSlots[i];
        if (!st.active || m_impl->order[i] != st.slotIndex) {
            m_impl->stagedValidated = false;
            return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "window order changed before commit", 8));
        }
        const WindowSlot* ws = m_impl->slotPtrs[st.slotIndex];
        if (ws == nullptr || ws->state != UiWindowState::Active || ws->generation != st.expectedWindowGen ||
            ws->documentGeneration != st.expectedDocGen || ws->documentVersion != st.expectedDocVersion) {
            m_impl->stagedValidated = false;
            return Result<void>::Failure(
                MakeStackError(ErrorCode::StaleLease, "window instance/document generation changed", 9));
        }
        if (st.replaceDocument) {
            if (st.candidateDoc == nullptr) {
                m_impl->stagedValidated = false;
                return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "candidate document missing", 10));
            }
            const bool willBeVisible = static_cast<int32_t>(i) >= exclusiveBase;
            if (willBeVisible && (st.requiredHitCount > 0u || m_impl->stagedVerifyHitTargets)) {
                Result<void> hitRes = m_impl->ValidateCandidateHitTargets(
                    rmlCtx, st.candidateDoc, st.requiredHitIds, st.requiredHitCount, ws->defaultFocusElementId.View(),
                    m_impl->stagedVerifyHitTargets, true);
                if (hitRes.IsErr()) {
                    m_impl->stagedValidated = false;
                    return hitRes;
                }
            }
        } else if (ws->document == nullptr) {
            m_impl->stagedValidated = false;
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "live window document missing", 11));
        }
    }

    m_impl->stagedValidated = true;
    return Result<void>::Success();
}

void UiWindowStack::CommitValidatedLocaleRefreshNoFail() noexcept {
    if (!IsInitialized() || !m_impl->hasPendingRefresh || m_impl->stagedInvalidated || !m_impl->stagedValidated) {
        return;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return;
    }

    // Preserve currently focused window's saved focus, scroll, and IME state before swapping.
    const UiImeState savedIme = m_impl->ui->GetImeState(m_impl->context);
    const UiFixedText<64> prevFocusedWindowId = m_impl->focusedWindowId;
    for (uint32_t i = 0; i < m_impl->count; ++i) {
        m_impl->SaveScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    if (m_impl->count > 0u) {
        const int32_t focusOrderIdx = m_impl->FindOrderIndexById(prevFocusedWindowId.View());
        if (focusOrderIdx >= 0) {
            m_impl->SaveCurrentWindowFocus(rmlCtx,
                                           *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusOrderIdx)]]);
        }
    }

    // Cancel old press/capture so stale pointer Up can NEVER fire on post-locale-switch layout!
    m_impl->CancelActivePointerCapture(true, true, true);

    if (m_impl->stagedSlots != nullptr) {
        for (uint32_t i = 0; i < m_impl->stagedCount; ++i) {
            StagedRefreshSlot& st = m_impl->stagedSlots[i];
            if (!st.active) {
                continue;
            }
            WindowSlot& ws = *m_impl->slotPtrs[st.slotIndex];
            if (st.replaceDocument && st.candidateDoc != nullptr) {
                if (ws.document != nullptr) {
                    m_impl->CloseDocumentSafe(rmlCtx, ws.document, true);
                }
                ws.document = st.candidateDoc;
                if (ws.document != nullptr) {
                    ws.document->SetAttribute("__nova_window_id", MakeRmlString(ws.windowId.View()));
                }
                st.candidateDoc = nullptr;
                ws.documentGeneration = BumpGen(ws.documentGeneration);
                m_impl->slotDocGenerations[st.slotIndex] = ws.documentGeneration;
                ws.documentVersion = ++m_impl->nextDocumentVersion;
                ws.isInlineRml = st.newIsInlineRml;
                ws.rmlPath = st.newRmlPath;
                ws.inlineRml = std::move(st.newInlineRml);
            } else if (st.replaceStyle && st.candidateSheet && ws.document != nullptr) {
                ws.document->SetStyleSheetContainer(st.candidateSheet);
            }

            if (st.replaceStyle) {
                ws.hasCustomStyle = true;
                ws.isInlineStyle = st.newIsInlineStyle;
                ws.stylePath = st.newStylePath;
                ws.inlineStyle = std::move(st.newInlineStyle);
            }

            st.candidateSheet.reset();
            st.newInlineRml.Release();
            st.newInlineStyle.Release();
            st.requiredHitCount = 0u;
            st.active = false;
        }
        m_impl->FreeStagedSlots();
    }

    m_impl->activeLocaleTag = m_impl->stagedLocaleTag;
    m_impl->activeLocaleGeneration = m_impl->stagedLocaleGeneration;
    m_impl->stagedCount = 0u;
    m_impl->hasPendingRefresh = false;
    m_impl->stagedInvalidated = false;
    m_impl->stagedValidated = false;
    m_impl->stagedLocaleTag.Clear();
    m_impl->stagedLocaleGeneration = 0u;
    ++m_impl->stats.localeRefreshSuccesses;

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, prevFocusedWindowId.View(), true);
    for (uint32_t i = 0; i < m_impl->count; ++i) {
        m_impl->RestoreScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);

    // Restore IME composition if focused element remained compatible; otherwise cancel stale preedit cleanly.
    if (savedIme.composing && !savedIme.preeditText.IsEmpty()) {
        if (!savedIme.focusedElementId.IsEmpty() && m_impl->focusedElementId.Equals(savedIme.focusedElementId.View())) {
            (void)m_impl->ui->ImeSetComposition(m_impl->context, savedIme.preeditText.View());
        } else {
            (void)m_impl->ui->ImeCancelComposition(m_impl->context);
        }
    }
    m_impl->UpdateResourcePeaks();
    if (!m_impl->suppressCommitTextureInvalidation) {
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::LocaleChanged, UiWindowHandle{}, StringView());
    }
}

Result<void> UiWindowStack::CommitLocaleRefresh() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!m_impl->stagedValidated) {
        Result<void> validRes = ValidateBeforeCommitLocaleRefresh(0u, 0u);
        if (validRes.IsErr()) {
            return validRes;
        }
    }
    CommitValidatedLocaleRefreshNoFail();
    return Result<void>::Success();
}

void UiWindowStack::RollbackLocaleRefresh() noexcept {
    if (!IsInitialized() || !m_impl->hasPendingRefresh) {
        return;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->CleanupStagedRefresh(rmlCtx, rmlCtx != nullptr);
    ++m_impl->stats.localeRollbacks;
}

Result<void> UiWindowStack::RefreshLocaleAndStyles(const UiLocaleRefreshRequest& request) noexcept {
    Result<void> beginRes = BeginLocaleRefresh(request);
    if (beginRes.IsErr()) {
        return beginRes;
    }
    Result<void> validRes = ValidateBeforeCommitLocaleRefresh(request.localeGeneration, m_impl->surfaceVersion);
    if (validRes.IsErr()) {
        RollbackLocaleRefresh();
        return validRes;
    }
    CommitValidatedLocaleRefreshNoFail();
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetLocale(StringView localeTag, uint64_t localeGeneration,
                                      const UiLocaleRefreshRequest* optionalRefresh) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->hasPendingRefresh && !m_impl->stagedInvalidated) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "cannot call SetLocale while locale refresh is pending", 2));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    if (localeTag.IsEmpty() || localeTag.Size() >= 64u || !IsValidUtf8NoNul(localeTag)) {
        ++m_impl->stats.localeRefreshFailures;
        ++m_impl->stats.localeRollbacks;
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "localeTag invalid or empty", 4));
    }

    const uint64_t nextGen =
        (localeGeneration != 0u) ? localeGeneration : (m_impl->activeLocaleGeneration + 1u);

    const bool hasRefresh = (optionalRefresh != nullptr);
    UiLocaleRefreshRequest req{};
    if (hasRefresh) {
        req = *optionalRefresh;
        if (req.localeTag.IsEmpty()) {
            req.localeTag = localeTag;
        }
        if (req.localeGeneration == 0u) {
            req.localeGeneration = nextGen;
        }
        // Defer hit-target validation until after candidate docs are localized when a resolver is active.
        m_impl->deferBeginHitValidation = (m_impl->localeResolver.resolveText != nullptr);
        const Result<void> beginRes = BeginLocaleRefresh(req);
        m_impl->deferBeginHitValidation = false;
        if (beginRes.IsErr()) {
            return beginRes;
        }
    }

    auto failAndRollback = [&](const Error& err) noexcept -> Result<void> {
        if (hasRefresh) {
            RollbackLocaleRefresh();
            ++m_impl->stats.localeRefreshFailures;
        } else {
            ++m_impl->stats.localeRefreshFailures;
            ++m_impl->stats.localeRollbacks;
        }
        return Result<void>::Failure(err);
    };

    // Phase 1: Stage & validate all element and DataModel text resolutions into an owned arena
    // BEFORE mutating any live DOM/models! Protects against scratch-buffer UiLocaleResolver reuse.
    Array<char> resolvedArena(m_impl->allocator);
    Array<PendingElementLocaleUpdate> elemUpdates(m_impl->allocator);
    Array<PendingFieldLocaleUpdate> fieldUpdates(m_impl->allocator);

    if (m_impl->localeResolver.resolveText != nullptr) {
        Array<Rml::Element*> traverseStack(m_impl->allocator);
        for (uint32_t i = 0u; i < m_impl->count; ++i) {
            Rml::ElementDocument* targetDoc = nullptr;
            bool isCandidateDoc = false;
            if (hasRefresh && m_impl->stagedSlots != nullptr && i < m_impl->stagedCount &&
                m_impl->stagedSlots[i].active && m_impl->stagedSlots[i].replaceDocument &&
                m_impl->stagedSlots[i].candidateDoc != nullptr) {
                targetDoc = m_impl->stagedSlots[i].candidateDoc;
                isCandidateDoc = true;
            } else {
                WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
                if (ws == nullptr || ws->state != UiWindowState::Active || ws->document == nullptr) {
                    continue;
                }
                targetDoc = ws->document;
            }
            traverseStack.Clear();
            if (traverseStack.Capacity() == 0u && !traverseStack.Reserve(32u)) {
                return failAndRollback(MakeStackError(ErrorCode::OutOfMemory, "relocalize traverse OOM", 5));
            }
            (void)traverseStack.TryPushBack(targetDoc);
            while (!traverseStack.IsEmpty()) {
                Rml::Element* cur = traverseStack.Data()[traverseStack.Size() - 1u];
                traverseStack.PopBack();
                if (cur == nullptr) {
                    continue;
                }
                UiFixedText<128> key{};
                if (ReadElementLocaleKey(cur, key)) {
                    StringView resolved{};
                    if (!m_impl->localeResolver.resolveText(m_impl->localeResolver.userData, localeTag, key.View(),
                                                            resolved)) {
                        return failAndRollback(
                            MakeStackError(ErrorCode::NotFound, "SetLocale missing translation key for element", 6));
                    }
                    if (!IsValidUtf8NoNul(resolved)) {
                        return failAndRollback(MakeStackError(
                            ErrorCode::InvalidArgument, "SetLocale resolver returned invalid UTF-8 for element", 12));
                    }
                    size_t textOff = 0u;
                    size_t textLen = 0u;
                    if (!AppendToArena(resolvedArena, resolved, textOff, textLen)) {
                        return failAndRollback(
                            MakeStackError(ErrorCode::OutOfMemory, "relocalize arena OOM for element", 7));
                    }
                    if (elemUpdates.Size() >= elemUpdates.Capacity()) {
                        const size_t nextCap = elemUpdates.Capacity() == 0u ? 16u : elemUpdates.Capacity() * 2u;
                        if (!elemUpdates.Reserve(nextCap)) {
                            return failAndRollback(
                                MakeStackError(ErrorCode::OutOfMemory, "relocalize element stage OOM", 7));
                        }
                    }
                    (void)elemUpdates.TryPushBack(
                        PendingElementLocaleUpdate{targetDoc, cur, textOff, textLen, isCandidateDoc});
                }
                const int childCount = cur->GetNumChildren(false);
                for (int c = childCount - 1; c >= 0; --c) {
                    Rml::Element* child = cur->GetChild(c);
                    if (child != nullptr && child->GetTagName() != "#text") {
                        if (traverseStack.Size() >= traverseStack.Capacity()) {
                            if (!traverseStack.Reserve(traverseStack.Capacity() * 2u + 16u)) {
                                return failAndRollback(
                                    MakeStackError(ErrorCode::OutOfMemory, "relocalize traverse grow OOM", 8));
                            }
                        }
                        (void)traverseStack.TryPushBack(child);
                    }
                }
            }
        }

        for (size_t m = 0u; m < m_impl->dynamicModels.Size(); ++m) {
            DynamicModel* model = m_impl->dynamicModels.Data()[m];
            for (size_t f = 0u; f < model->fields.Size(); ++f) {
                DynamicField* fld = model->fields.Data()[f];
                if (fld->kind == UiFieldType::Text && fld->hasLocaleKey) {
                    StringView resolved{};
                    if (!m_impl->localeResolver.resolveText(m_impl->localeResolver.userData, localeTag,
                                                            fld->localeKey.View(), resolved)) {
                        return failAndRollback(MakeStackError(
                            ErrorCode::NotFound, "SetLocale missing translation key for model field", 9));
                    }
                    if (!IsValidUtf8NoNul(resolved)) {
                        return failAndRollback(MakeStackError(
                            ErrorCode::InvalidArgument, "SetLocale resolver returned invalid UTF-8 for model field",
                            13));
                    }
                    size_t textOff = 0u;
                    size_t textLen = 0u;
                    if (!AppendToArena(resolvedArena, resolved, textOff, textLen)) {
                        return failAndRollback(
                            MakeStackError(ErrorCode::OutOfMemory, "relocalize arena OOM for field", 10));
                    }
                    if (fieldUpdates.Size() >= fieldUpdates.Capacity()) {
                        const size_t nextCap = fieldUpdates.Capacity() == 0u ? 16u : fieldUpdates.Capacity() * 2u;
                        if (!fieldUpdates.Reserve(nextCap)) {
                            return failAndRollback(
                                MakeStackError(ErrorCode::OutOfMemory, "relocalize field stage OOM", 10));
                        }
                    }
                    // Pre-reserve field String capacity so Phase 2 commit cannot fail OOM!
                    if (fld->textValue.View() != resolved && !fld->textValue.Reserve(resolved.Size())) {
                        return failAndRollback(
                            MakeStackError(ErrorCode::OutOfMemory, "relocalize field buffer OOM", 11));
                    }
                    (void)fieldUpdates.TryPushBack(PendingFieldLocaleUpdate{model, fld, textOff, textLen});
                }
            }
        }
    }

    auto arenaSlice = [&resolvedArena](size_t off, size_t len) noexcept -> StringView {
        if (len == 0u) {
            return StringView();
        }
        return StringView(resolvedArena.Data() + off, len);
    };

    const UiFixedText<64> prevFocusedWindowId = m_impl->focusedWindowId;

    if (hasRefresh) {
        // Apply staged localization to offscreen candidate documents BEFORE hit-target validation & commit!
        for (size_t i = 0u; i < elemUpdates.Size(); ++i) {
            const PendingElementLocaleUpdate& u = elemUpdates.Data()[i];
            if (u.isCandidateDoc) {
                SetElementPlainText(u.doc, u.element, arenaSlice(u.textOffset, u.textLen));
            }
        }
        if (m_impl->stagedSlots != nullptr) {
            for (uint32_t i = 0u; i < m_impl->stagedCount; ++i) {
                if (m_impl->stagedSlots[i].active && m_impl->stagedSlots[i].replaceDocument &&
                    m_impl->stagedSlots[i].candidateDoc != nullptr) {
                    m_impl->stagedSlots[i].candidateDoc->UpdateDocument();
                }
            }
        }
        const Result<void> validRes = ValidateBeforeCommitLocaleRefresh(req.localeGeneration, m_impl->surfaceVersion);
        if (validRes.IsErr()) {
            return failAndRollback(validRes.GetError());
        }

        // Phase 2: Atomic commit (suppress inner LocaleChanged until live docs & models are also updated).
        m_impl->suppressCommitTextureInvalidation = true;
        CommitValidatedLocaleRefreshNoFail();
        m_impl->suppressCommitTextureInvalidation = false;

        bool appliedPostCommit = false;
        for (size_t i = 0u; i < elemUpdates.Size(); ++i) {
            const PendingElementLocaleUpdate& u = elemUpdates.Data()[i];
            if (!u.isCandidateDoc) {
                SetElementPlainText(u.doc, u.element, arenaSlice(u.textOffset, u.textLen));
                appliedPostCommit = true;
            }
        }
        for (size_t i = 0u; i < fieldUpdates.Size(); ++i) {
            const PendingFieldLocaleUpdate& u = fieldUpdates.Data()[i];
            const StringView text = arenaSlice(u.textOffset, u.textLen);
            if (u.field->textValue.View() != text) {
                (void)u.field->textValue.TryAssign(text);
                u.model->handle.DirtyVariable(Rml::String(u.field->name.CStr(), u.field->name.length));
                ++m_impl->stats.dynamicModelDirtyNotifications;
                appliedPostCommit = true;
            }
        }
        ++m_impl->stats.autoRelocalizeCount;
        if (appliedPostCommit) {
            UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
            m_impl->SyncVisibilityAndZOrder();
            m_impl->RestoreFocusPreservingWindow(rmlCtx, prevFocusedWindowId.View(), true);
            for (uint32_t i = 0u; i < m_impl->count; ++i) {
                m_impl->RestoreScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
            }
            m_impl->SyncUiSystemContext(rmlCtx, true);
        }
        m_impl->UpdateResourcePeaks();
        m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::LocaleChanged, UiWindowHandle{}, StringView());
        return Result<void>::Success();
    }

    // Phase 2 (in-place relocalization): preserve scroll/focus, cancel active capture, apply plain text & model updates!
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->SaveScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    if (m_impl->count > 0u) {
        const int32_t focusOrderIdx = m_impl->FindOrderIndexById(prevFocusedWindowId.View());
        if (focusOrderIdx >= 0) {
            m_impl->SaveCurrentWindowFocus(rmlCtx,
                                           *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusOrderIdx)]]);
        }
    }
    m_impl->CancelActivePointerCapture(true, true, true);

    for (size_t i = 0u; i < elemUpdates.Size(); ++i) {
        const PendingElementLocaleUpdate& u = elemUpdates.Data()[i];
        SetElementPlainText(u.doc, u.element, arenaSlice(u.textOffset, u.textLen));
    }
    for (size_t i = 0u; i < fieldUpdates.Size(); ++i) {
        const PendingFieldLocaleUpdate& u = fieldUpdates.Data()[i];
        const StringView text = arenaSlice(u.textOffset, u.textLen);
        if (u.field->textValue.View() != text) {
            (void)u.field->textValue.TryAssign(text);
            u.model->handle.DirtyVariable(Rml::String(u.field->name.CStr(), u.field->name.length));
            ++m_impl->stats.dynamicModelDirtyNotifications;
        }
    }

    m_impl->activeLocaleTag.Assign(localeTag);
    m_impl->activeLocaleGeneration = nextGen;
    ++m_impl->stats.localeRefreshSuccesses;
    ++m_impl->stats.autoRelocalizeCount;

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, prevFocusedWindowId.View(), true);
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->RestoreScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->UpdateResourcePeaks();
    m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::LocaleChanged, UiWindowHandle{}, StringView());
    return Result<void>::Success();
}

bool UiWindowStack::HasPendingLocaleRefresh() const noexcept { return IsInitialized() && m_impl->hasPendingRefresh; }

bool UiWindowStack::IsPendingLocaleRefreshInvalidated() const noexcept {
    return IsInitialized() && m_impl->hasPendingRefresh && m_impl->stagedInvalidated;
}

StringView UiWindowStack::GetActiveLocaleTag() const noexcept {
    return IsInitialized() ? m_impl->activeLocaleTag.View() : StringView();
}

uint64_t UiWindowStack::GetActiveLocaleGeneration() const noexcept {
    return IsInitialized() ? m_impl->activeLocaleGeneration : 0u;
}

// ---- Theme Token Registry & Transactional Theme Switching ----

Result<void> UiWindowStack::RegisterTheme(const UiThemeDescriptor& desc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (desc.themeId.IsEmpty() || desc.themeId.Size() >= 64u || !IsValidUtf8NoNul(desc.themeId)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid themeId", 2));
    }
    if (desc.tokens.Size() > kMaxTokensPerTheme) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "theme token count exceeds max 128", 3));
    }
    for (size_t i = 0u; i < desc.tokens.Size(); ++i) {
        if (!IsValidThemeToken(desc.tokens[i])) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid theme token", 4));
        }
        for (size_t j = 0u; j < i; ++j) {
            if (desc.tokens[j].name.Equals(desc.tokens[i].name.View())) {
                return Result<void>::Failure(MakeStackError(ErrorCode::DuplicateKey, "duplicate theme token name", 5));
            }
        }
    }
    if (desc.applyStylesheet && desc.stylesheetPathOrContent.IsEmpty()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "empty theme stylesheet", 6));
    }

    ThemeRuntime* rt = m_impl->EnsureThemeRuntime();
    if (rt == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ThemeRuntime alloc OOM", 7));
    }
    if (rt->FindThemeIndex(desc.themeId) >= 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::AlreadyExists, "themeId already registered", 8));
    }
    if (rt->themes.Size() >= kMaxRegisteredThemes) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "max registered themes reached", 9));
    }
    if (rt->themes.Size() >= rt->themes.Capacity()) {
        const size_t nextCap = rt->themes.Capacity() == 0u ? 4u : rt->themes.Capacity() * 2u;
        if (!rt->themes.Reserve(nextCap > kMaxRegisteredThemes ? kMaxRegisteredThemes : nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "themes array OOM", 10));
        }
    }

    void* mem = m_impl->allocator.AllocateRaw(sizeof(ThemeEntry), alignof(ThemeEntry));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ThemeEntry alloc OOM", 11));
    }
    ThemeEntry* entry = ::new (mem) ThemeEntry(m_impl->allocator);
    entry->themeId.Assign(desc.themeId);
    entry->applyStylesheet = desc.applyStylesheet;
    entry->isInlineStylesheet = desc.isInlineStylesheet;
    entry->verifyCriticalHitTargets = desc.verifyCriticalHitTargets;

    bool ok = true;
    if (!desc.tokens.IsEmpty()) {
        ok = entry->tokens.Reserve(desc.tokens.Size());
        for (size_t i = 0u; ok && i < desc.tokens.Size(); ++i) {
            ok = entry->tokens.TryPushBack(desc.tokens[i]);
        }
    }
    if (ok && desc.applyStylesheet) {
        if (desc.isInlineStylesheet) {
            ok = entry->inlineStylesheet.TryAssign(desc.stylesheetPathOrContent);
        } else {
            if (desc.stylesheetPathOrContent.Size() >= 128u) {
                ok = false;
            } else {
                entry->stylesheetPath.Assign(desc.stylesheetPathOrContent);
            }
        }
    }
    if (!ok) {
        entry->~ThemeEntry();
        m_impl->allocator.DeallocateRaw(entry, sizeof(ThemeEntry), alignof(ThemeEntry));
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "theme descriptor staging failed", 12));
    }
    (void)rt->themes.TryPushBack(entry);
    return Result<void>::Success();
}

Result<void> UiWindowStack::ReplaceTheme(const UiThemeDescriptor& desc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (desc.themeId.IsEmpty() || desc.themeId.Size() >= 64u || !IsValidUtf8NoNul(desc.themeId)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid themeId", 2));
    }
    if (desc.tokens.Size() > kMaxTokensPerTheme) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "theme token count exceeds max 128", 3));
    }
    for (size_t i = 0u; i < desc.tokens.Size(); ++i) {
        if (!IsValidThemeToken(desc.tokens[i])) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid theme token", 4));
        }
        for (size_t j = 0u; j < i; ++j) {
            if (desc.tokens[j].name.Equals(desc.tokens[i].name.View())) {
                return Result<void>::Failure(MakeStackError(ErrorCode::DuplicateKey, "duplicate theme token name", 5));
            }
        }
    }
    if (desc.applyStylesheet && desc.stylesheetPathOrContent.IsEmpty()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "empty theme stylesheet", 6));
    }

    ThemeRuntime* rt = m_impl->EnsureThemeRuntime();
    if (rt == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ThemeRuntime alloc OOM", 7));
    }
    if (rt->hasPendingSwitch) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "cannot replace theme while switch is pending", 8));
    }
    const int32_t existingIdx = rt->FindThemeIndex(desc.themeId);
    if (existingIdx < 0) {
        return RegisterTheme(desc);
    }

    // Build isolated candidate entry; existing entry stays untouched until commit succeeds.
    void* mem = m_impl->allocator.AllocateRaw(sizeof(ThemeEntry), alignof(ThemeEntry));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ThemeEntry alloc OOM", 9));
    }
    ThemeEntry* candidate = ::new (mem) ThemeEntry(m_impl->allocator);
    candidate->themeId.Assign(desc.themeId);
    candidate->applyStylesheet = desc.applyStylesheet;
    candidate->isInlineStylesheet = desc.isInlineStylesheet;
    candidate->verifyCriticalHitTargets = desc.verifyCriticalHitTargets;

    bool ok = true;
    if (!desc.tokens.IsEmpty()) {
        ok = candidate->tokens.Reserve(desc.tokens.Size());
        for (size_t i = 0u; ok && i < desc.tokens.Size(); ++i) {
            ok = candidate->tokens.TryPushBack(desc.tokens[i]);
        }
    }
    if (ok && desc.applyStylesheet) {
        if (desc.isInlineStylesheet) {
            ok = candidate->inlineStylesheet.TryAssign(desc.stylesheetPathOrContent);
        } else {
            if (desc.stylesheetPathOrContent.Size() >= 128u) {
                ok = false;
            } else {
                candidate->stylesheetPath.Assign(desc.stylesheetPathOrContent);
            }
        }
    }
    auto destroyCandidate = [&]() noexcept {
        candidate->~ThemeEntry();
        m_impl->allocator.DeallocateRaw(candidate, sizeof(ThemeEntry), alignof(ThemeEntry));
        candidate = nullptr;
    };
    if (!ok) {
        destroyCandidate();
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "theme descriptor staging failed", 10));
    }

    if (existingIdx != rt->activeThemeIndex) {
        ThemeEntry* oldEntry = rt->themes.Data()[static_cast<size_t>(existingIdx)];
        rt->themes.Data()[static_cast<size_t>(existingIdx)] = candidate;
        oldEntry->~ThemeEntry();
        m_impl->allocator.DeallocateRaw(oldEntry, sizeof(ThemeEntry), alignof(ThemeEntry));
        return Result<void>::Success();
    }

    // Replacing the currently active theme: run full transactional preflight before mutating live DOM!
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        destroyCandidate();
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 11));
    }

    Rml::SharedPtr<Rml::StyleSheetContainer> parsedSheet{};
    if (candidate->applyStylesheet) {
        const StringView src = candidate->isInlineStylesheet ? candidate->inlineStylesheet.View()
                                                             : candidate->stylesheetPath.View();
        Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
            m_impl->ParseStyleSheet(src, candidate->isInlineStylesheet);
        if (sRes.IsErr()) {
            destroyCandidate();
            ++m_impl->stats.themeSwitchFailures;
            ++m_impl->stats.themeRollbacks;
            return Result<void>::Failure(sRes.GetError());
        }
        parsedSheet = std::move(sRes.Value());
    }

    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws == nullptr || ws->state != UiWindowState::Active || ws->document == nullptr) {
            continue;
        }
        ErrorCode tokenErr = ErrorCode::Ok;
        if (!ValidateThemeTokensAgainstDocument(ws->document, *candidate, m_impl->allocator, tokenErr)) {
            destroyCandidate();
            ++m_impl->stats.themeSwitchFailures;
            ++m_impl->stats.themeRollbacks;
            return Result<void>::Failure(MakeStackError(
                tokenErr, "active window references missing or mismatched theme token", 12));
        }
    }

    if (parsedSheet && candidate->verifyCriticalHitTargets) {
        const int32_t exclusiveBase = m_impl->cachedExclusiveBaseIndex;
        for (uint32_t i = 0u; i < m_impl->count; ++i) {
            const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
            if (ws == nullptr || ws->state != UiWindowState::Active || static_cast<int32_t>(i) < exclusiveBase) {
                continue;
            }
            if (ws->requiredHitCount == 0u && ws->defaultFocusElementId.IsEmpty()) {
                continue;
            }
            Result<Rml::ElementDocument*> candDocRes =
                m_impl->LoadCandidateDocument(rmlCtx, ws->rmlPath.View(), ws->inlineRml.View(), ws->isInlineRml);
            if (candDocRes.IsErr()) {
                destroyCandidate();
                ++m_impl->stats.themeSwitchFailures;
                ++m_impl->stats.themeRollbacks;
                return Result<void>::Failure(candDocRes.GetError());
            }
            Rml::ElementDocument* candDoc = candDocRes.Value();
            candDoc->SetStyleSheetContainer(parsedSheet);
            ApplyThemeTokensToDocument(candDoc, *candidate, m_impl->allocator);
            candDoc->UpdateDocument();
            const Result<void> hitRes = m_impl->ValidateCandidateHitTargets(
                rmlCtx, candDoc, ws->requiredHitIds, ws->requiredHitCount, ws->defaultFocusElementId.View(), true,
                false);
            m_impl->CloseDocumentSafe(rmlCtx, candDoc, false);
            UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
            if (hitRes.IsErr()) {
                destroyCandidate();
                ++m_impl->stats.themeSwitchFailures;
                ++m_impl->stats.themeRollbacks;
                return hitRes;
            }
        }
    }

    // No-fail commit swap of active ThemeEntry & live DOM refresh.
    const UiFixedText<64> prevFocusedWindowId = m_impl->focusedWindowId;
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->SaveScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    if (m_impl->count > 0u) {
        const int32_t focusOrderIdx = m_impl->FindOrderIndexById(prevFocusedWindowId.View());
        if (focusOrderIdx >= 0) {
            m_impl->SaveCurrentWindowFocus(rmlCtx,
                                           *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusOrderIdx)]]);
        }
    }
    m_impl->CancelActivePointerCapture(true, true, true);

    ThemeEntry* oldActive = rt->themes.Data()[static_cast<size_t>(existingIdx)];
    rt->themes.Data()[static_cast<size_t>(existingIdx)] = candidate;
    oldActive->~ThemeEntry();
    m_impl->allocator.DeallocateRaw(oldActive, sizeof(ThemeEntry), alignof(ThemeEntry));

    rt->activeSheet = std::move(parsedSheet);
    ++rt->themeGeneration;

    const ThemeEntry& activeTheme = *rt->themes.Data()[static_cast<size_t>(existingIdx)];
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws == nullptr || ws->state != UiWindowState::Active || ws->document == nullptr) {
            continue;
        }
        if (activeTheme.applyStylesheet && rt->activeSheet) {
            ws->document->SetStyleSheetContainer(rt->activeSheet);
            ws->hasCustomStyle = true;
            ws->isInlineStyle = activeTheme.isInlineStylesheet;
            if (activeTheme.isInlineStylesheet) {
                ws->stylePath.Clear();
                (void)ws->inlineStyle.TryAssign(activeTheme.inlineStylesheet.View());
            } else {
                ws->stylePath = activeTheme.stylesheetPath;
                ws->inlineStyle.Release();
            }
        }
        ApplyThemeTokensToDocument(ws->document, activeTheme, m_impl->allocator);
        ws->document->UpdateDocument();
    }
    m_impl->SyncThemeDynamicModel(rmlCtx, activeTheme);

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, prevFocusedWindowId.View(), true);
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->RestoreScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::ThemeChanged, UiWindowHandle{}, StringView());
    ++m_impl->stats.themeSwitchSuccesses;
    return Result<void>::Success();
}

Result<void> UiWindowStack::UnregisterTheme(StringView themeId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->themeRuntime == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "theme not found", 2));
    }
    ThemeRuntime& rt = *m_impl->themeRuntime;
    const int32_t idx = rt.FindThemeIndex(themeId);
    if (idx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "theme not found", 2));
    }
    if (idx == rt.activeThemeIndex || (rt.hasPendingSwitch && idx == rt.stagedThemeIndex)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "cannot unregister active or staged theme", 3));
    }
    ThemeEntry* entry = rt.themes.Data()[static_cast<size_t>(idx)];
    entry->~ThemeEntry();
    m_impl->allocator.DeallocateRaw(entry, sizeof(ThemeEntry), alignof(ThemeEntry));
    for (size_t i = static_cast<size_t>(idx); i + 1u < rt.themes.Size(); ++i) {
        rt.themes.Data()[i] = rt.themes.Data()[i + 1u];
    }
    rt.themes.PopBack();
    if (rt.activeThemeIndex > idx) {
        --rt.activeThemeIndex;
    }
    if (rt.hasPendingSwitch && rt.stagedThemeIndex > idx) {
        --rt.stagedThemeIndex;
    }
    return Result<void>::Success();
}

bool UiWindowStack::HasTheme(StringView themeId) const noexcept {
    return IsInitialized() && m_impl->themeRuntime != nullptr && m_impl->themeRuntime->FindThemeIndex(themeId) >= 0;
}

Result<void> UiWindowStack::PrepareThemeSwitch(StringView themeId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (m_impl->themeRuntime == nullptr) {
        ++m_impl->stats.themeSwitchFailures;
        ++m_impl->stats.themeRollbacks;
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "theme not registered", 3));
    }
    ThemeRuntime& rt = *m_impl->themeRuntime;
    if (rt.hasPendingSwitch) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "theme switch already pending", 4));
    }
    const int32_t candidateIdx = rt.FindThemeIndex(themeId);
    if (candidateIdx < 0) {
        ++m_impl->stats.themeSwitchFailures;
        ++m_impl->stats.themeRollbacks;
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "theme not registered", 5));
    }
    const ThemeEntry& candidate = *rt.themes.Data()[static_cast<size_t>(candidateIdx)];

    // 1. Validate & parse optional theme stylesheet into isolated StyleSheetContainer without mutating live DOM.
    Rml::SharedPtr<Rml::StyleSheetContainer> parsedSheet{};
    if (candidate.applyStylesheet) {
        const StringView src = candidate.isInlineStylesheet ? candidate.inlineStylesheet.View()
                                                            : candidate.stylesheetPath.View();
        Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
            m_impl->ParseStyleSheet(src, candidate.isInlineStylesheet);
        if (sRes.IsErr()) {
            ++m_impl->stats.themeSwitchFailures;
            ++m_impl->stats.themeRollbacks;
            return Result<void>::Failure(sRes.GetError());
        }
        parsedSheet = std::move(sRes.Value());
    }

    // 2. Validate that all active windows' data-theme-* token references exist with matching kinds.
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws == nullptr || ws->state != UiWindowState::Active || ws->document == nullptr) {
            continue;
        }
        ErrorCode tokenErr = ErrorCode::Ok;
        if (!ValidateThemeTokensAgainstDocument(ws->document, candidate, m_impl->allocator, tokenErr)) {
            ++m_impl->stats.themeSwitchFailures;
            ++m_impl->stats.themeRollbacks;
            return Result<void>::Failure(MakeStackError(
                tokenErr, "active window references missing or mismatched theme token", 6));
        }
    }

    // 3. Preflight layout & required hit-target integrity on isolated hidden candidates when stylesheet changes.
    if (parsedSheet && candidate.verifyCriticalHitTargets) {
        const int32_t exclusiveBase = m_impl->cachedExclusiveBaseIndex;
        for (uint32_t i = 0u; i < m_impl->count; ++i) {
            const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
            if (ws == nullptr || ws->state != UiWindowState::Active || static_cast<int32_t>(i) < exclusiveBase) {
                continue;
            }
            if (ws->requiredHitCount == 0u && ws->defaultFocusElementId.IsEmpty()) {
                continue;
            }
            Result<Rml::ElementDocument*> candDocRes =
                m_impl->LoadCandidateDocument(rmlCtx, ws->rmlPath.View(), ws->inlineRml.View(), ws->isInlineRml);
            if (candDocRes.IsErr()) {
                ++m_impl->stats.themeSwitchFailures;
                ++m_impl->stats.themeRollbacks;
                return Result<void>::Failure(candDocRes.GetError());
            }
            Rml::ElementDocument* candDoc = candDocRes.Value();
            candDoc->SetStyleSheetContainer(parsedSheet);
            ApplyThemeTokensToDocument(candDoc, candidate, m_impl->allocator);
            candDoc->UpdateDocument();
            const Result<void> hitRes = m_impl->ValidateCandidateHitTargets(
                rmlCtx, candDoc, ws->requiredHitIds, ws->requiredHitCount, ws->defaultFocusElementId.View(), true,
                false);
            m_impl->CloseDocumentSafe(rmlCtx, candDoc, false);
            UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
            if (hitRes.IsErr()) {
                ++m_impl->stats.themeSwitchFailures;
                ++m_impl->stats.themeRollbacks;
                return hitRes;
            }
        }
    }

    rt.stagedThemeIndex = candidateIdx;
    rt.stagedSheet = std::move(parsedSheet);
    rt.stagedSurfaceVersion = m_impl->surfaceVersion;
    rt.stagedWorldKey = m_impl->worldKey;
    rt.stagedStackMutationEpoch = m_impl->stackMutationEpoch;
    rt.stagedThemeGeneration = rt.themeGeneration;
    rt.hasPendingSwitch = true;
    rt.pendingInvalidated = false;
    return Result<void>::Success();
}

Result<void> UiWindowStack::CommitThemeSwitch() noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (m_impl->themeRuntime == nullptr || !m_impl->themeRuntime->hasPendingSwitch) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "no pending theme switch", 3));
    }
    ThemeRuntime& rt = *m_impl->themeRuntime;
    if (rt.pendingInvalidated || rt.stagedThemeIndex < 0 ||
        static_cast<size_t>(rt.stagedThemeIndex) >= rt.themes.Size() ||
        rt.stagedSurfaceVersion != m_impl->surfaceVersion || rt.stagedWorldKey != m_impl->worldKey ||
        rt.stagedStackMutationEpoch != m_impl->stackMutationEpoch ||
        rt.stagedThemeGeneration != rt.themeGeneration) {
        ++m_impl->stats.themeSwitchFailures;
        return Result<void>::Failure(
            MakeStackError(ErrorCode::StaleLease, "pending theme switch invalidated before commit", 4));
    }

    // Preserve focus and scroll positions across active windows; cancel stale capture before relayout!
    const UiFixedText<64> prevFocusedWindowId = m_impl->focusedWindowId;
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->SaveScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    if (m_impl->count > 0u) {
        const int32_t focusOrderIdx = m_impl->FindOrderIndexById(prevFocusedWindowId.View());
        if (focusOrderIdx >= 0) {
            m_impl->SaveCurrentWindowFocus(rmlCtx,
                                           *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(focusOrderIdx)]]);
        }
    }
    m_impl->CancelActivePointerCapture(true, true, true);

    rt.activeThemeIndex = rt.stagedThemeIndex;
    rt.activeSheet = std::move(rt.stagedSheet);
    rt.stagedSheet.reset();
    rt.stagedThemeIndex = -1;
    rt.hasPendingSwitch = false;
    rt.pendingInvalidated = false;
    ++rt.themeGeneration;

    const ThemeEntry& activeTheme = *rt.themes.Data()[static_cast<size_t>(rt.activeThemeIndex)];
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[i]];
        if (ws == nullptr || ws->state != UiWindowState::Active || ws->document == nullptr) {
            continue;
        }
        if (activeTheme.applyStylesheet && rt.activeSheet) {
            ws->document->SetStyleSheetContainer(rt.activeSheet);
            ws->hasCustomStyle = true;
            ws->isInlineStyle = activeTheme.isInlineStylesheet;
            if (activeTheme.isInlineStylesheet) {
                ws->stylePath.Clear();
                (void)ws->inlineStyle.TryAssign(activeTheme.inlineStylesheet.View());
            } else {
                ws->stylePath = activeTheme.stylesheetPath;
                ws->inlineStyle.Release();
            }
        }
        ApplyThemeTokensToDocument(ws->document, activeTheme, m_impl->allocator);
        ws->document->UpdateDocument();
    }
    m_impl->SyncThemeDynamicModel(rmlCtx, activeTheme);

    UiWindowStackBridge::FlushContextUpdate(*m_impl->ui, m_impl->context);
    m_impl->SyncVisibilityAndZOrder();
    m_impl->RestoreFocusPreservingWindow(rmlCtx, prevFocusedWindowId.View(), true);
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        m_impl->RestoreScrollState(*m_impl->slotPtrs[m_impl->order[i]]);
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    m_impl->EmitTextureInvalidation(UiTextureInvalidationReason::ThemeChanged, UiWindowHandle{}, StringView());
    ++m_impl->stats.themeSwitchSuccesses;
    return Result<void>::Success();
}

void UiWindowStack::RollbackThemeSwitch() noexcept {
    if (!IsInitialized() || m_impl->themeRuntime == nullptr || !m_impl->themeRuntime->hasPendingSwitch) {
        return;
    }
    ThemeRuntime& rt = *m_impl->themeRuntime;
    rt.stagedSheet.reset();
    rt.stagedThemeIndex = -1;
    rt.hasPendingSwitch = false;
    rt.pendingInvalidated = false;
    ++m_impl->stats.themeRollbacks;
}

Result<void> UiWindowStack::SwitchTheme(StringView themeId) noexcept {
    const Result<void> prep = PrepareThemeSwitch(themeId);
    if (prep.IsErr()) {
        return prep;
    }
    const Result<void> comm = CommitThemeSwitch();
    if (comm.IsErr()) {
        RollbackThemeSwitch();
        return comm;
    }
    return Result<void>::Success();
}

Result<UiThemeToken> UiWindowStack::GetActiveThemeToken(StringView tokenName) const noexcept {
    if (!IsInitialized()) {
        return Result<UiThemeToken>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->themeRuntime == nullptr || m_impl->themeRuntime->activeThemeIndex < 0) {
        return Result<UiThemeToken>::Failure(MakeStackError(ErrorCode::NotFound, "no active theme", 2));
    }
    const ThemeEntry* active = m_impl->themeRuntime->themes.Data()[static_cast<size_t>(m_impl->themeRuntime->activeThemeIndex)];
    const UiThemeToken* tok = active->FindToken(tokenName);
    if (tok == nullptr) {
        return Result<UiThemeToken>::Failure(MakeStackError(ErrorCode::NotFound, "theme token not found", 3));
    }
    return Result<UiThemeToken>::Success(*tok);
}

Result<UiThemeColor> UiWindowStack::GetThemeColor(StringView tokenName) const noexcept {
    const Result<UiThemeToken> tok = GetActiveThemeToken(tokenName);
    if (tok.IsErr()) {
        return Result<UiThemeColor>::Failure(tok.GetError());
    }
    if (tok.Value().kind != UiThemeTokenKind::Color) {
        return Result<UiThemeColor>::Failure(MakeStackError(ErrorCode::InvalidArgument, "token is not Color", 4));
    }
    return Result<UiThemeColor>::Success(tok.Value().color);
}

Result<float> UiWindowStack::GetThemeSpacing(StringView tokenName) const noexcept {
    const Result<UiThemeToken> tok = GetActiveThemeToken(tokenName);
    if (tok.IsErr()) {
        return Result<float>::Failure(tok.GetError());
    }
    if (tok.Value().kind != UiThemeTokenKind::SpacingPx) {
        return Result<float>::Failure(MakeStackError(ErrorCode::InvalidArgument, "token is not SpacingPx", 4));
    }
    return Result<float>::Success(tok.Value().floatValue);
}

Result<float> UiWindowStack::GetThemeFontScale(StringView tokenName) const noexcept {
    const Result<UiThemeToken> tok = GetActiveThemeToken(tokenName);
    if (tok.IsErr()) {
        return Result<float>::Failure(tok.GetError());
    }
    if (tok.Value().kind != UiThemeTokenKind::FontScale) {
        return Result<float>::Failure(MakeStackError(ErrorCode::InvalidArgument, "token is not FontScale", 4));
    }
    return Result<float>::Success(tok.Value().floatValue);
}

UiThemeState UiWindowStack::GetThemeState() const noexcept {
    UiThemeState st{};
    if (!IsInitialized() || m_impl->themeRuntime == nullptr) {
        return st;
    }
    const ThemeRuntime& rt = *m_impl->themeRuntime;
    st.themeGeneration = rt.themeGeneration;
    st.registeredThemeCount = static_cast<uint32_t>(rt.themes.Size());
    st.hasPendingSwitch = rt.hasPendingSwitch;
    st.pendingInvalidated = rt.pendingInvalidated;
    if (rt.activeThemeIndex >= 0 && static_cast<size_t>(rt.activeThemeIndex) < rt.themes.Size()) {
        const ThemeEntry* active = rt.themes.Data()[static_cast<size_t>(rt.activeThemeIndex)];
        st.activeThemeId = active->themeId;
        st.activeTokenCount = static_cast<uint32_t>(active->tokens.Size());
    }
    if (rt.hasPendingSwitch && rt.stagedThemeIndex >= 0 && static_cast<size_t>(rt.stagedThemeIndex) < rt.themes.Size()) {
        st.pendingThemeId = rt.themes.Data()[static_cast<size_t>(rt.stagedThemeIndex)]->themeId;
    }
    return st;
}

// ---- Reusable Component Helper 1: Toast / Banner Queue Policy ----

Result<void> UiWindowStack::ConfigureToastQueue(const UiToastConfig& config) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (config.maxVisible == 0u || config.maxVisible > kMaxToastVisibleLimit) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "maxVisible must be 1..8", 2));
    }
    if (config.maxQueued > kMaxToastQueueLimit) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "maxQueued exceeds 64", 3));
    }
    ToastRuntime* tr = m_impl->EnsureToastRuntime();
    if (tr == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ToastRuntime OOM", 4));
    }
    if (!tr->visible.Reserve(config.maxVisible) ||
        (config.maxQueued > 0u && !tr->queued.Reserve(config.maxQueued))) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "toast queue reserve OOM", 5));
    }
    tr->config = config;
    // Trim excess visible toasts back into queue (or drop if queue full) when maxVisible shrinks.
    while (tr->visible.Size() > tr->config.maxVisible) {
        ToastItemInternal moved = tr->visible.Data()[tr->visible.Size() - 1u];
        tr->visible.PopBack();
        moved.entry.visible = false;
        if (tr->queued.Size() < tr->config.maxQueued) {
            UiWindowStackImpl::InsertQueuedToastSorted(tr->queued, moved);
        } else {
            ++tr->stats.droppedCount;
        }
    }
    while (tr->queued.Size() > tr->config.maxQueued) {
        tr->queued.PopBack();
        ++tr->stats.droppedCount;
    }
    UiWindowStackImpl::PromoteQueuedToasts(*tr);
    return Result<void>::Success();
}

Result<uint64_t> UiWindowStack::EnqueueToast(const UiToastDesc& desc) noexcept {
    if (!IsInitialized()) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!isfinite(desc.durationSeconds) || desc.durationSeconds <= 0.0f) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::InvalidArgument, "durationSeconds must be > 0", 2));
    }
    if ((desc.title.IsEmpty() && desc.message.IsEmpty()) || !IsValidUtf8NoNul(desc.title) ||
        !IsValidUtf8NoNul(desc.message) || !IsValidUtf8NoNul(desc.dedupeKey)) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid toast text or UTF-8", 3));
    }
    ToastRuntime* tr = m_impl->EnsureToastRuntime();
    if (tr == nullptr) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ToastRuntime OOM", 4));
    }
    if (tr->visible.Capacity() < tr->config.maxVisible && !tr->visible.Reserve(tr->config.maxVisible)) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::OutOfMemory, "toast visible reserve OOM", 5));
    }
    if (tr->config.maxQueued > 0u && tr->queued.Capacity() < tr->config.maxQueued &&
        !tr->queued.Reserve(tr->config.maxQueued)) {
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::OutOfMemory, "toast queue reserve OOM", 6));
    }

    // 1. Dedupe coalescing across both visible and queued toasts.
    if (!desc.dedupeKey.IsEmpty()) {
        auto tryCoalesce = [&](Array<ToastItemInternal>& list) noexcept -> uint64_t {
            for (size_t i = 0u; i < list.Size(); ++i) {
                ToastItemInternal& cur = list.Data()[i];
                if (cur.entry.dedupeKey.Equals(desc.dedupeKey)) {
                    ++cur.entry.repeatCount;
                    cur.entry.title.Assign(desc.title);
                    cur.entry.message.Assign(desc.message);
                    cur.entry.durationSeconds = desc.durationSeconds;
                    cur.entry.remainingSeconds = desc.durationSeconds;
                    if (static_cast<uint8_t>(desc.priority) > static_cast<uint8_t>(cur.entry.priority)) {
                        cur.entry.priority = desc.priority;
                    }
                    ++tr->stats.coalescedCount;
                    return cur.entry.toastId;
                }
            }
            return 0u;
        };
        if (const uint64_t existingId = tryCoalesce(tr->visible); existingId != 0u) {
            return Result<uint64_t>::Success(existingId);
        }
        if (const uint64_t existingId = tryCoalesce(tr->queued); existingId != 0u) {
            return Result<uint64_t>::Success(existingId);
        }
    }

    ToastItemInternal item{};
    item.entry.toastId = tr->nextToastId++;
    item.entry.dedupeKey.Assign(desc.dedupeKey);
    item.entry.title.Assign(desc.title);
    item.entry.message.Assign(desc.message);
    item.entry.priority = desc.priority;
    item.entry.durationSeconds = desc.durationSeconds;
    item.entry.remainingSeconds = desc.durationSeconds;
    item.entry.repeatCount = 1u;
    item.entry.categoryId = desc.categoryId;
    item.enqueueSeq = tr->nextEnqueueSeq++;

    // 2. Direct display when a visible slot is free.
    if (tr->visible.Size() < tr->config.maxVisible) {
        item.entry.visible = true;
        (void)tr->visible.TryPushBack(item);
        ++tr->stats.enqueuedCount;
        UiWindowStackImpl::SyncToastCounters(*tr);
        return Result<uint64_t>::Success(item.entry.toastId);
    }

    // 3. Critical preemption: preempt the lowest-priority oldest visible toast if incoming is Critical and strictly higher.
    if (desc.priority == UiToastPriority::Critical) {
        size_t victimIdx = tr->visible.Size();
        for (size_t i = 0u; i < tr->visible.Size(); ++i) {
            const ToastItemInternal& v = tr->visible.Data()[i];
            if (v.entry.priority < UiToastPriority::Critical) {
                if (victimIdx == tr->visible.Size() ||
                    static_cast<uint8_t>(v.entry.priority) < static_cast<uint8_t>(tr->visible.Data()[victimIdx].entry.priority) ||
                    (v.entry.priority == tr->visible.Data()[victimIdx].entry.priority &&
                     v.enqueueSeq < tr->visible.Data()[victimIdx].enqueueSeq)) {
                    victimIdx = i;
                }
            }
        }
        if (victimIdx < tr->visible.Size()) {
            ToastItemInternal preempted = tr->visible.Data()[victimIdx];
            UiWindowStackImpl::EraseToastAt(tr->visible, victimIdx);
            preempted.entry.visible = false;
            item.entry.visible = true;
            (void)tr->visible.TryPushBack(item);
            if (tr->queued.Size() < tr->config.maxQueued) {
                UiWindowStackImpl::InsertQueuedToastSorted(tr->queued, preempted);
            } else if (tr->config.maxQueued > 0u &&
                       tr->config.overflowPolicy == UiToastQueuePolicy::DropOldestLowestPriority) {
                tr->queued.PopBack();
                ++tr->stats.droppedCount;
                UiWindowStackImpl::InsertQueuedToastSorted(tr->queued, preempted);
            } else {
                ++tr->stats.droppedCount;
            }
            ++tr->stats.enqueuedCount;
            UiWindowStackImpl::SyncToastCounters(*tr);
            return Result<uint64_t>::Success(item.entry.toastId);
        }
    }

    // 4. Queue admission & overflow policy.
    if (tr->config.maxQueued == 0u) {
        ++tr->stats.droppedCount;
        return Result<uint64_t>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "toast queue disabled/full", 7));
    }
    if (tr->queued.Size() >= tr->config.maxQueued) {
        if (tr->config.overflowPolicy == UiToastQueuePolicy::RejectWhenFull ||
            tr->config.overflowPolicy == UiToastQueuePolicy::CoalesceByDedupeKey) {
            ++tr->stats.droppedCount;
            return Result<uint64_t>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "toast queue full", 8));
        }
        // DropOldestLowestPriority: victim is the lowest-priority oldest entry in queued (sorted priority DESC, seq ASC).
        size_t victimIdx = 0u;
        for (size_t i = 1u; i < tr->queued.Size(); ++i) {
            const ToastItemInternal& cur = tr->queued.Data()[i];
            const ToastItemInternal& best = tr->queued.Data()[victimIdx];
            if (static_cast<uint8_t>(cur.entry.priority) < static_cast<uint8_t>(best.entry.priority) ||
                (cur.entry.priority == best.entry.priority && cur.enqueueSeq < best.enqueueSeq)) {
                victimIdx = i;
            }
        }
        if (static_cast<uint8_t>(item.entry.priority) <
            static_cast<uint8_t>(tr->queued.Data()[victimIdx].entry.priority)) {
            ++tr->stats.droppedCount;
            return Result<uint64_t>::Failure(
                MakeStackError(ErrorCode::OutOfCapacity, "incoming toast lower priority than full queue", 9));
        }
        UiWindowStackImpl::EraseToastAt(tr->queued, victimIdx);
        ++tr->stats.droppedCount;
    }

    item.entry.visible = false;
    UiWindowStackImpl::InsertQueuedToastSorted(tr->queued, item);
    ++tr->stats.enqueuedCount;
    UiWindowStackImpl::SyncToastCounters(*tr);
    return Result<uint64_t>::Success(item.entry.toastId);
}

Result<void> UiWindowStack::DismissToast(uint64_t toastId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->toastRuntime == nullptr || toastId == 0u) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "toastId not found", 2));
    }
    ToastRuntime& tr = *m_impl->toastRuntime;
    for (size_t i = 0u; i < tr.visible.Size(); ++i) {
        if (tr.visible.Data()[i].entry.toastId == toastId) {
            UiWindowStackImpl::EraseToastAt(tr.visible, i);
            ++tr.stats.dismissedCount;
            UiWindowStackImpl::PromoteQueuedToasts(tr);
            return Result<void>::Success();
        }
    }
    for (size_t i = 0u; i < tr.queued.Size(); ++i) {
        if (tr.queued.Data()[i].entry.toastId == toastId) {
            UiWindowStackImpl::EraseToastAt(tr.queued, i);
            ++tr.stats.dismissedCount;
            UiWindowStackImpl::SyncToastCounters(tr);
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "toastId not found", 3));
}

void UiWindowStack::ClearToasts() noexcept {
    if (!IsInitialized() || m_impl->toastRuntime == nullptr) {
        return;
    }
    m_impl->toastRuntime->visible.Clear();
    m_impl->toastRuntime->queued.Clear();
    UiWindowStackImpl::SyncToastCounters(*m_impl->toastRuntime);
}

void UiWindowStack::TickToasts(double deltaSeconds) noexcept {
    if (!IsInitialized() || !isfinite(deltaSeconds) || deltaSeconds <= 0.0) {
        return;
    }
    m_impl->TickToastsInternal(deltaSeconds);
}

size_t UiWindowStack::GetVisibleToasts(Span<UiToastEntry> outEntries) const noexcept {
    if (!IsInitialized() || m_impl->toastRuntime == nullptr || outEntries.IsEmpty()) {
        return 0u;
    }
    const auto& v = m_impl->toastRuntime->visible;
    const size_t n = v.Size() < outEntries.Size() ? v.Size() : outEntries.Size();
    for (size_t i = 0u; i < n; ++i) {
        outEntries.Data()[i] = v.Data()[i].entry;
    }
    return n;
}

size_t UiWindowStack::GetQueuedToasts(Span<UiToastEntry> outEntries) const noexcept {
    if (!IsInitialized() || m_impl->toastRuntime == nullptr || outEntries.IsEmpty()) {
        return 0u;
    }
    const auto& q = m_impl->toastRuntime->queued;
    const size_t n = q.Size() < outEntries.Size() ? q.Size() : outEntries.Size();
    for (size_t i = 0u; i < n; ++i) {
        outEntries.Data()[i] = q.Data()[i].entry;
    }
    return n;
}

UiToastStats UiWindowStack::GetToastStats() const noexcept {
    if (!IsInitialized() || m_impl->toastRuntime == nullptr) {
        return UiToastStats{};
    }
    return m_impl->toastRuntime->stats;
}

// ---- Reusable Component Helper 2: Tabbed Panel State & Focus Restoration ----

Result<void> UiWindowStack::RegisterTabGroup(const UiTabGroupDesc& desc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    if (desc.windowId.IsEmpty() || desc.groupId.IsEmpty() || desc.groupId.Size() >= 64u || desc.tabs.IsEmpty() ||
        desc.tabs.Size() > kMaxTabsPerGroup) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid tab group descriptor", 3));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(desc.windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group window not found", 4));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws.state != UiWindowState::Active || ws.document == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "tab group window not active", 5));
    }
    if (desc.initialTabIndex >= desc.tabs.Size() || !desc.tabs[desc.initialTabIndex].enabled) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid or disabled initial tab", 6));
    }
    for (size_t i = 0u; i < desc.tabs.Size(); ++i) {
        const UiTabDesc& td = desc.tabs[i];
        if (td.tabId.IsEmpty() || td.tabId.Size() >= 64u || td.panelElementId.IsEmpty() ||
            td.panelElementId.Size() >= 64u) {
            return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid tab entry", 7));
        }
        if (FindElementByIdSafe(ws.document, td.panelElementId) == nullptr) {
            return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab panel element missing in DOM", 8));
        }
        for (size_t j = 0u; j < i; ++j) {
            if (desc.tabs[j].tabId == td.tabId) {
                return Result<void>::Failure(MakeStackError(ErrorCode::DuplicateKey, "duplicate tabId in group", 9));
            }
        }
    }

    TabRuntime* tr = m_impl->EnsureTabRuntime();
    if (tr == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "TabRuntime OOM", 10));
    }
    if (m_impl->FindTabGroup(desc.windowId, desc.groupId) != nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::AlreadyExists, "tab group already registered", 11));
    }
    if (tr->groups.Size() >= kMaxTabGroups) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "max tab groups reached", 12));
    }
    if (tr->groups.Size() >= tr->groups.Capacity()) {
        const size_t nextCap = tr->groups.Capacity() == 0u ? 4u : tr->groups.Capacity() * 2u;
        if (!tr->groups.Reserve(nextCap > kMaxTabGroups ? kMaxTabGroups : nextCap)) {
            return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "tab groups array OOM", 13));
        }
    }

    void* mem = m_impl->allocator.AllocateRaw(sizeof(TabGroupInternal), alignof(TabGroupInternal));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "TabGroupInternal OOM", 14));
    }
    TabGroupInternal* group = ::new (mem) TabGroupInternal(m_impl->allocator);
    group->windowId.Assign(desc.windowId);
    group->groupId.Assign(desc.groupId);
    group->activeTabIndex = desc.initialTabIndex;
    group->wrapNavigation = desc.wrapNavigation;
    if (!group->tabs.Reserve(desc.tabs.Size())) {
        group->~TabGroupInternal();
        m_impl->allocator.DeallocateRaw(group, sizeof(TabGroupInternal), alignof(TabGroupInternal));
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "tab entries OOM", 15));
    }
    for (size_t i = 0u; i < desc.tabs.Size(); ++i) {
        TabEntryInternal te{};
        te.tabId.Assign(desc.tabs[i].tabId);
        te.triggerElementId.Assign(desc.tabs[i].triggerElementId);
        te.panelElementId.Assign(desc.tabs[i].panelElementId);
        te.defaultFocusElementId.Assign(desc.tabs[i].defaultFocusElementId);
        te.enabled = desc.tabs[i].enabled;
        (void)group->tabs.TryPushBack(te);
    }
    (void)tr->groups.TryPushBack(group);

    // Synchronize initial panel visibility & trigger active markers.
    for (size_t i = 0u; i < group->tabs.Size(); ++i) {
        const bool isActive = (i == static_cast<size_t>(group->activeTabIndex));
        const TabEntryInternal& te = group->tabs.Data()[i];
        if (Rml::Element* panel = FindElementByIdSafe(ws.document, te.panelElementId.View()); panel != nullptr) {
            SetElementVisiblePreservingDisplay(ws.document, panel, isActive);
        }
        if (Rml::Element* trig = FindElementByIdSafe(ws.document, te.triggerElementId.View()); trig != nullptr) {
            trig->SetAttribute("data-active", isActive ? Rml::String("true") : Rml::String("false"));
            trig->SetClass("tab-active", isActive);
            if (!te.enabled) {
                trig->SetAttribute("disabled", Rml::String("true"));
            }
        }
    }
    ws.document->UpdateDocument();

    // If this window currently has focus, focus the initial tab's default target.
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    if (ws.visible && !(barrierIdx >= 0 && orderIdx < barrierIdx) && m_impl->focusedWindowId.Equals(desc.windowId)) {
        const TabEntryInternal& activeTab = group->tabs.Data()[group->activeTabIndex];
        Rml::Element* focusTarget = FindElementByIdSafe(ws.document, activeTab.defaultFocusElementId.View());
        if (!IsElementFocusable(focusTarget)) {
            Rml::Element* panel = FindElementByIdSafe(ws.document, activeTab.panelElementId.View());
            focusTarget = FindFirstFocusableInSubtree(panel, m_impl->allocator, m_impl->stats.fullTreeScanCount);
        }
        if (!IsElementFocusable(focusTarget)) {
            focusTarget = FindElementByIdSafe(ws.document, activeTab.triggerElementId.View());
        }
        if (IsElementFocusable(focusTarget)) {
            m_impl->ApplyFocusToWindow(rmlCtx, ws, focusTarget, FocusCandidateKind::Default, false);
        }
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::UnregisterTabGroup(StringView windowId, StringView groupId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->tabRuntime == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
    }
    TabRuntime& tr = *m_impl->tabRuntime;
    for (size_t i = 0u; i < tr.groups.Size(); ++i) {
        TabGroupInternal* g = tr.groups.Data()[i];
        if (g != nullptr && g->windowId.Equals(windowId) && g->groupId.Equals(groupId)) {
            g->~TabGroupInternal();
            m_impl->allocator.DeallocateRaw(g, sizeof(TabGroupInternal), alignof(TabGroupInternal));
            for (size_t j = i; j + 1u < tr.groups.Size(); ++j) {
                tr.groups.Data()[j] = tr.groups.Data()[j + 1u];
            }
            tr.groups.PopBack();
            return Result<void>::Success();
        }
    }
    return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
}

Result<void> UiWindowStack::SelectTab(StringView windowId, StringView groupId, uint32_t tabIndex,
                                      bool restoreFocus) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    TabGroupInternal* group = m_impl->FindTabGroup(windowId, groupId);
    if (group == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 3));
    }
    if (tabIndex >= group->tabs.Size()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "tabIndex out of range", 4));
    }
    if (!group->tabs.Data()[tabIndex].enabled) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "target tab is disabled", 5));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab window not found", 6));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws.state != UiWindowState::Active || ws.document == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "tab window not active", 7));
    }
    if (tabIndex == group->activeTabIndex) {
        return Result<void>::Success();
    }

    TabEntryInternal& oldTab = group->tabs.Data()[group->activeTabIndex];
    TabEntryInternal& newTab = group->tabs.Data()[tabIndex];

    // Save focus inside the outgoing tab panel before hiding it!
    if (m_impl->focusedWindowId.Equals(windowId) && !m_impl->focusedElementId.IsEmpty()) {
        Rml::Element* oldPanel = FindElementByIdSafe(ws.document, oldTab.panelElementId.View());
        Rml::Element* curFocus = FindElementByIdSafe(ws.document, m_impl->focusedElementId.View());
        if (oldPanel != nullptr && curFocus != nullptr && IsElementDescendantOrSelf(oldPanel, curFocus)) {
            oldTab.savedFocusElementId = m_impl->focusedElementId;
        }
    }

    if (Rml::Element* oldPanel = FindElementByIdSafe(ws.document, oldTab.panelElementId.View()); oldPanel != nullptr) {
        SetElementVisiblePreservingDisplay(ws.document, oldPanel, false);
    }
    if (Rml::Element* oldTrig = FindElementByIdSafe(ws.document, oldTab.triggerElementId.View()); oldTrig != nullptr) {
        oldTrig->SetAttribute("data-active", Rml::String("false"));
        oldTrig->SetClass("tab-active", false);
    }

    group->activeTabIndex = tabIndex;
    if (Rml::Element* newPanel = FindElementByIdSafe(ws.document, newTab.panelElementId.View()); newPanel != nullptr) {
        SetElementVisiblePreservingDisplay(ws.document, newPanel, true);
    }
    if (Rml::Element* newTrig = FindElementByIdSafe(ws.document, newTab.triggerElementId.View()); newTrig != nullptr) {
        newTrig->SetAttribute("data-active", Rml::String("true"));
        newTrig->SetClass("tab-active", true);
    }
    ws.document->UpdateDocument();

    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    if (restoreFocus && ws.visible && !(barrierIdx >= 0 && orderIdx < barrierIdx)) {
        Rml::Element* target = nullptr;
        FocusCandidateKind kind = FocusCandidateKind::Default;
        bool isRestore = false;

        if (!newTab.savedFocusElementId.IsEmpty()) {
            Rml::Element* savedEl = FindElementByIdSafe(ws.document, newTab.savedFocusElementId.View());
            if (IsElementFocusable(savedEl)) {
                target = savedEl;
                kind = FocusCandidateKind::Saved;
                isRestore = true;
            }
        }
        if (target == nullptr && !newTab.defaultFocusElementId.IsEmpty()) {
            Rml::Element* defEl = FindElementByIdSafe(ws.document, newTab.defaultFocusElementId.View());
            if (IsElementFocusable(defEl)) {
                target = defEl;
                kind = newTab.savedFocusElementId.IsEmpty() ? FocusCandidateKind::Default
                                                            : FocusCandidateKind::FirstFocusable;
                isRestore = !newTab.savedFocusElementId.IsEmpty();
            }
        }
        if (target == nullptr) {
            Rml::Element* newPanel = FindElementByIdSafe(ws.document, newTab.panelElementId.View());
            if (Rml::Element* firstEl =
                    FindFirstFocusableInSubtree(newPanel, m_impl->allocator, m_impl->stats.fullTreeScanCount);
                firstEl != nullptr) {
                target = firstEl;
                kind = FocusCandidateKind::FirstFocusable;
                isRestore = true;
            }
        }
        if (target == nullptr && !newTab.triggerElementId.IsEmpty()) {
            Rml::Element* trigEl = FindElementByIdSafe(ws.document, newTab.triggerElementId.View());
            if (IsElementFocusable(trigEl)) {
                target = trigEl;
                kind = FocusCandidateKind::FirstFocusable;
                isRestore = true;
            }
        }
        if (target == nullptr) {
            target = ws.document;
            kind = FocusCandidateKind::WindowRoot;
            isRestore = true;
        }
        m_impl->ApplyFocusToWindow(rmlCtx, ws, target, kind, isRestore);
    }

    ++m_impl->stats.tabSwitchCount;
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SelectTabById(StringView windowId, StringView groupId, StringView tabId,
                                          bool restoreFocus) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const TabGroupInternal* group = m_impl->FindTabGroupConst(windowId, groupId);
    if (group == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
    }
    for (size_t i = 0u; i < group->tabs.Size(); ++i) {
        if (group->tabs.Data()[i].tabId.Equals(tabId)) {
            return SelectTab(windowId, groupId, static_cast<uint32_t>(i), restoreFocus);
        }
    }
    return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tabId not found in group", 3));
}

Result<uint32_t> UiWindowStack::CycleTab(StringView windowId, StringView groupId, int32_t delta,
                                         bool restoreFocus) noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const TabGroupInternal* group = m_impl->FindTabGroupConst(windowId, groupId);
    if (group == nullptr) {
        return Result<uint32_t>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
    }
    if (delta == 0 || group->tabs.Size() <= 1u) {
        return Result<uint32_t>::Success(group->activeTabIndex);
    }
    const int32_t n = static_cast<int32_t>(group->tabs.Size());
    const int32_t step = delta > 0 ? 1 : -1;
    int32_t cur = static_cast<int32_t>(group->activeTabIndex);
    for (int32_t tries = 0; tries < n; ++tries) {
        int32_t next = cur + step;
        if (next < 0 || next >= n) {
            if (!group->wrapNavigation) {
                return Result<uint32_t>::Success(group->activeTabIndex);
            }
            next = (next + n) % n;
        }
        cur = next;
        if (group->tabs.Data()[static_cast<size_t>(cur)].enabled) {
            const Result<void> sel = SelectTab(windowId, groupId, static_cast<uint32_t>(cur), restoreFocus);
            if (sel.IsErr()) {
                return Result<uint32_t>::Failure(sel.GetError());
            }
            return Result<uint32_t>::Success(static_cast<uint32_t>(cur));
        }
    }
    return Result<uint32_t>::Success(group->activeTabIndex);
}

Result<void> UiWindowStack::SetTabEnabled(StringView windowId, StringView groupId, StringView tabId,
                                          bool enabled) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    TabGroupInternal* group = m_impl->FindTabGroup(windowId, groupId);
    if (group == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
    }
    int32_t targetIdx = -1;
    uint32_t enabledCount = 0u;
    for (size_t i = 0u; i < group->tabs.Size(); ++i) {
        if (group->tabs.Data()[i].enabled) {
            ++enabledCount;
        }
        if (group->tabs.Data()[i].tabId.Equals(tabId)) {
            targetIdx = static_cast<int32_t>(i);
        }
    }
    if (targetIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "tabId not found", 3));
    }
    TabEntryInternal& tab = group->tabs.Data()[static_cast<size_t>(targetIdx)];
    if (tab.enabled == enabled) {
        return Result<void>::Success();
    }
    if (!enabled && enabledCount <= 1u) {
        return Result<void>::Failure(
            MakeStackError(ErrorCode::InvalidState, "cannot disable the last enabled tab in group", 4));
    }
    tab.enabled = enabled;
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx >= 0) {
        WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
        if (ws != nullptr && ws->document != nullptr && !tab.triggerElementId.IsEmpty()) {
            if (Rml::Element* trig = FindElementByIdSafe(ws->document, tab.triggerElementId.View()); trig != nullptr) {
                if (enabled) {
                    trig->RemoveAttribute("disabled");
                } else {
                    trig->SetAttribute("disabled", Rml::String("true"));
                }
            }
        }
    }
    if (!enabled && static_cast<uint32_t>(targetIdx) == group->activeTabIndex) {
        for (size_t i = 0u; i < group->tabs.Size(); ++i) {
            if (group->tabs.Data()[i].enabled) {
                return SelectTab(windowId, groupId, static_cast<uint32_t>(i), true);
            }
        }
    }
    return Result<void>::Success();
}

Result<UiTabGroupState> UiWindowStack::GetTabGroupState(StringView windowId, StringView groupId) const noexcept {
    if (!IsInitialized()) {
        return Result<UiTabGroupState>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const TabGroupInternal* group = m_impl->FindTabGroupConst(windowId, groupId);
    if (group == nullptr) {
        return Result<UiTabGroupState>::Failure(MakeStackError(ErrorCode::NotFound, "tab group not found", 2));
    }
    UiTabGroupState st{};
    st.windowId = group->windowId;
    st.groupId = group->groupId;
    st.tabCount = static_cast<uint32_t>(group->tabs.Size());
    st.activeTabIndex = group->activeTabIndex;
    if (group->activeTabIndex < group->tabs.Size()) {
        const TabEntryInternal& active = group->tabs.Data()[group->activeTabIndex];
        st.activeTabId = active.tabId;
        st.activeSavedFocusElementId = active.savedFocusElementId;
    }
    return Result<UiTabGroupState>::Success(st);
}

// ---- Reusable Component Helper 3: Modal Confirm-Dialog Routing Guard ----

Result<UiWindowHandle> UiWindowStack::PushConfirmDialog(const UiConfirmDialogDesc& desc) noexcept {
    if (!IsInitialized()) {
        return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (desc.windowDesc.mode != UiWindowMode::Modal && desc.windowDesc.mode != UiWindowMode::Exclusive) {
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "confirm dialog must use Modal or Exclusive mode", 2));
    }
    if (desc.confirmElementId.IsEmpty() || desc.confirmElementId.Size() >= 64u || desc.cancelElementId.IsEmpty() ||
        desc.cancelElementId.Size() >= 64u || desc.confirmElementId == desc.cancelElementId) {
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "confirmElementId and cancelElementId must be distinct non-empty IDs", 3));
    }
    if (!isfinite(desc.confirmArmDelaySeconds) || desc.confirmArmDelaySeconds < 0.0f) {
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "confirmArmDelaySeconds must be finite >= 0", 4));
    }

    ConfirmGuardRuntime* crt = m_impl->EnsureConfirmRuntime();
    if (crt == nullptr) {
        return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::OutOfMemory, "ConfirmGuardRuntime OOM", 5));
    }
    if (crt->activeGuards.Size() >= kMaxConfirmGuards) {
        return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::OutOfCapacity, "max confirm guards reached", 6));
    }
    if (crt->activeGuards.Size() >= crt->activeGuards.Capacity()) {
        const size_t nextCap = crt->activeGuards.Capacity() == 0u ? 4u : crt->activeGuards.Capacity() * 2u;
        if (!crt->activeGuards.Reserve(nextCap > kMaxConfirmGuards ? kMaxConfirmGuards : nextCap)) {
            return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::OutOfMemory, "confirm guards OOM", 7));
        }
    }

    UiWindowDesc winDesc = desc.windowDesc;
    winDesc.handleBackAction = desc.allowBackToCancel;
    winDesc.closeOnBackdropClick = desc.allowBackdropToCancel;

    const Result<UiWindowHandle> pushRes = PushWindow(winDesc);
    if (pushRes.IsErr()) {
        return pushRes;
    }

    // Verify both confirm & cancel interactive elements exist in the pushed dialog; roll back cleanly if missing!
    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(pushRes.Value());
    Rml::ElementDocument* doc = (orderIdx >= 0) ? m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]]->document
                                                : nullptr;
    if (doc == nullptr || FindElementByIdSafe(doc, desc.confirmElementId) == nullptr ||
        FindElementByIdSafe(doc, desc.cancelElementId) == nullptr) {
        (void)CloseWindow(pushRes.Value());
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::NotFound, "confirm or cancel element missing in confirm dialog DOM", 8));
    }

    ConfirmGuardEntry entry{};
    entry.handle = pushRes.Value();
    entry.windowId.Assign(winDesc.windowId);
    entry.confirmElementId.Assign(desc.confirmElementId);
    entry.cancelElementId.Assign(desc.cancelElementId);
    entry.requestTag = desc.requestTag;
    entry.remainingArmSeconds = desc.confirmArmDelaySeconds;
    entry.allowCancelBeforeArmed = desc.allowCancelBeforeArmed;
    entry.allowBackToCancel = desc.allowBackToCancel;
    entry.allowBackdropToCancel = desc.allowBackdropToCancel;
    entry.autoCloseOnDecision = desc.autoCloseOnDecision;
    entry.result.windowId = entry.windowId;
    entry.result.requestTag = desc.requestTag;
    entry.result.outcome = UiConfirmOutcome::Pending;

    (void)crt->activeGuards.TryPushBack(entry);
    crt->lastResult = entry.result;
    return pushRes;
}

bool UiWindowStack::IsConfirmDialogArmed(StringView windowId) const noexcept {
    if (!IsInitialized()) {
        return false;
    }
    const int32_t idx = m_impl->FindConfirmGuardIndex(windowId);
    if (idx < 0) {
        return false;
    }
    return m_impl->confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)].remainingArmSeconds <= 0.0f;
}

Result<UiConfirmDialogResult> UiWindowStack::GetConfirmDialogResult(StringView windowId) const noexcept {
    if (!IsInitialized()) {
        return Result<UiConfirmDialogResult>::Failure(
            MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const int32_t idx = m_impl->FindConfirmGuardIndex(windowId);
    if (idx >= 0) {
        return Result<UiConfirmDialogResult>::Success(
            m_impl->confirmRuntime->activeGuards.Data()[static_cast<size_t>(idx)].result);
    }
    if (m_impl->confirmRuntime != nullptr && m_impl->confirmRuntime->lastResult.windowId.Equals(windowId)) {
        return Result<UiConfirmDialogResult>::Success(m_impl->confirmRuntime->lastResult);
    }
    return Result<UiConfirmDialogResult>::Failure(MakeStackError(ErrorCode::NotFound, "confirm dialog not found", 2));
}

UiConfirmDialogResult UiWindowStack::GetLastConfirmDialogResult() const noexcept {
    if (!IsInitialized() || m_impl->confirmRuntime == nullptr) {
        return UiConfirmDialogResult{};
    }
    return m_impl->confirmRuntime->lastResult;
}

// ---- Per-window DOM inspection & mutation helpers ----

Result<void> UiWindowStack::GetWindowElementText(StringView windowId, StringView elementId,
                                                 UiFixedText<256>& outText) const noexcept {
    outText.Clear();
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->ResolveLiveRmlContextConst() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    const WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    UiWindowStackBridge::ExtractElementPlainText(el, outText);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetWindowElementText(StringView windowId, StringView elementId,
                                                 StringView utf8Text) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!IsValidUtf8NoNul(utf8Text)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid UTF-8 text", 5));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    SetElementPlainText(ws.document, el, utf8Text);
    ws.document->UpdateDocument();
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetWindowElementRichText(StringView windowId, StringView elementId, StringView markupUtf8,
                                                     const UiRichTextParseOptions* options) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!IsValidUtf8NoNul(markupUtf8)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid UTF-8 rich text", 5));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    String safeRml(m_impl->allocator);
    Result<void> renderRes = RenderRichTextToSafeRml(markupUtf8, m_impl->allocator, safeRml, options);
    if (renderRes.IsErr()) {
        return renderRes;
    }
    el->SetInnerRML(MakeRmlString(safeRml.View()));
    ws.document->UpdateDocument();
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::SetWindowElementVisible(StringView windowId, StringView elementId, bool visible) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    // Preserve display:flex / inline-flex / inline-block (both stylesheet & inline) across hide/show!
    if (!visible) {
        Rml::Element* liveFocus = rmlCtx->GetFocusElement();
        const bool wasLiveFocused =
            (liveFocus != nullptr && IsElementDescendantOrSelf(el, liveFocus)) ||
            (m_impl->focusedWindowId.Equals(windowId) && m_impl->focusedElementId.Equals(elementId));

        if (m_impl->captureActive && m_impl->capturedWindowId.Equals(windowId) &&
            ((m_impl->capturedElementPtr != nullptr && IsElementDescendantOrSelf(el, m_impl->capturedElementPtr)) ||
             m_impl->capturedElementId.Equals(elementId))) {
            m_impl->CancelActivePointerCapture(true, true);
        }

        if (el->GetComputedValues().display() != Rml::Style::Display::None && !el->HasAttribute("__nova_prev_display")) {
            if (const Rml::Property* localDisp = el->GetLocalProperty(Rml::PropertyId::Display); localDisp != nullptr) {
                const Rml::String prev = localDisp->ToString();
                if (!prev.empty() && prev != "none") {
                    el->SetAttribute("__nova_prev_display", prev);
                }
            }
        }
        el->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::None));
        ws.document->UpdateDocument();

        if (wasLiveFocused) {
            const FocusResolution res = m_impl->ResolveFocusTarget(ws, true);
            if (res.element != nullptr) {
                m_impl->ApplyFocusToWindow(rmlCtx, ws, res.element, res.kind, true);
            } else {
                m_impl->RestoreFocusPreservingWindow(rmlCtx, StringView(), true);
            }
        }
    } else {
        if (el->HasAttribute("__nova_prev_display")) {
            const Rml::String prev = el->GetAttribute<Rml::String>("__nova_prev_display", Rml::String());
            el->RemoveAttribute("__nova_prev_display");
            if (!prev.empty() && prev != "none") {
                el->SetProperty("display", prev);
            } else {
                el->RemoveProperty(Rml::PropertyId::Display);
            }
        } else {
            el->RemoveProperty(Rml::PropertyId::Display);
        }
        ws.document->UpdateDocument();
        // Only fall back to display:block if the stylesheet itself hid the element with display:none.
        if (el->GetComputedValues().display() == Rml::Style::Display::None) {
            el->SetProperty(Rml::PropertyId::Display, Rml::Property(Rml::Style::Display::Block));
            ws.document->UpdateDocument();
        }
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<UiRectI> UiWindowStack::GetWindowElementRect(StringView windowId, StringView elementId) const noexcept {
    if (!IsInitialized()) {
        return Result<UiRectI>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->ResolveLiveRmlContextConst() == nullptr) {
        return Result<UiRectI>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<UiRectI>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    const WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<UiRectI>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    if (!UiWindowStackBridge::IsElementVisibleChain(el)) {
        return Result<UiRectI>::Success(UiRectI{});
    }
    return Result<UiRectI>::Success(UiWindowStackBridge::ReadElementBorderRect(el));
}

namespace {
uint64_t ParseViewKey(const Rml::String& text) noexcept {
    if (text.empty() || text[0] == '0') return 0u;
    uint64_t value = 0u;
    for (const char c : text) {
        if (c < '0' || c > '9') return 0u;
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (value > (UINT64_MAX - digit) / 10u) return 0u;
        value = value * 10u + digit;
    }
    return value;
}
} // namespace

bool UiWindowStack::HasUniqueWindowView(StringView windowId, StringView viewKey) const noexcept {
    if (!IsInitialized() || !m_impl->ResolveLiveRmlContextConst() || viewKey.IsEmpty()) return false;
    const int32_t index = m_impl->FindOrderIndexById(windowId);
    if (index < 0) return false;
    const auto& window = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(index)]];
    if (!window.document || window.state != UiWindowState::Active) return false;
    bool found = false;
    Rml::Element* node = window.document;
    while (node != nullptr) {
        if (node->GetTagName() == "nova-view") {
            const Rml::String key = node->GetAttribute<Rml::String>("view-key", "");
            if (StringView(key.c_str(), key.size()) == viewKey) {
                if (found) return false;
                found = true;
            }
        }
        node = NextWindowNode(window.document, node);
    }
    return found;
}

Result<UiDeclaredView> UiWindowStack::ResolveDeclaredView(uint64_t windowKey, uint64_t slotKey) const noexcept {
    if (!IsInitialized() || !m_impl->ResolveLiveRmlContextConst()) {
        return MakeStackError(ErrorCode::InvalidState, "window stack unavailable", 1);
    }
    if (!windowKey || !slotKey) return MakeStackError(ErrorCode::InvalidArgument, "zero view key", 2);
    UiDeclaredView output{};
    uint64_t declaredSlot = 0u;
    for (uint32_t i = 0u; i < m_impl->count; ++i) {
        const uint32_t index = m_impl->order[i];
        const auto& window = *m_impl->slotPtrs[index];
        if (!window.document || window.state != UiWindowState::Active) continue;
        uint32_t declarations = 0u;
        bool matched = false;
        for (Rml::Element* el = window.document; el; el = NextWindowNode(window.document, el)) {
            if (el->GetTagName() != "nova-view" ||
                (!el->HasAttribute("data-nova-window") && !el->HasAttribute("data-nova-slot"))) continue;
            ++declarations;
            const uint64_t key = ParseViewKey(el->GetAttribute<Rml::String>("data-nova-window", ""));
            const uint64_t slot = ParseViewKey(el->GetAttribute<Rml::String>("data-nova-slot", ""));
            if (!key || !slot) return MakeStackError(ErrorCode::InvalidArgument, "invalid view declaration", 3);
            if (key != windowKey) continue;
            if (output.window.IsValid()) return MakeStackError(ErrorCode::DuplicateKey, "ambiguous view window", 4);
            const auto view = el->GetAttribute<Rml::String>("view-key", "");
            const StringView name(view.c_str(), view.size());
            if (name.IsEmpty() || name.Size() >= sizeof(output.viewKey.data) ||
                name.ContainsEmbeddedNul() || !name.CheckUtf8().IsValid()) {
                return MakeStackError(ErrorCode::InvalidArgument, "invalid view-key", 5);
            }
            if (el->GetAttribute<Rml::String>("input-mode", "none") != "none" ||
                el->GetComputedValues().pointer_events() != Rml::Style::PointerEvents::None) {
                return MakeStackError(ErrorCode::IncompatibleContent, "preview must ignore input", 6);
            }
            matched = true;
            declaredSlot = slot;
            output.window = {index + 1u, window.generation, m_impl->stackGeneration};
            output.windowId = window.windowId;
            output.viewKey.Assign(name);
            output.layoutRevision = m_impl->surfaceVersion ? m_impl->surfaceVersion : 1u;
        }
        if (matched && (declarations != 1u || !HasUniqueWindowView(output.windowId.View(), output.viewKey.View()))) {
            return MakeStackError(ErrorCode::DuplicateKey, "ambiguous slot declaration", 7);
        }
    }
    if (declaredSlot != slotKey) return MakeStackError(ErrorCode::NotFound, "window or slot not declared", 8);
    return Result<UiDeclaredView>::Success(output);
}

bool UiWindowStack::IsWindowElementHitTarget(StringView windowId, StringView elementId) const noexcept {
    if (!IsInitialized()) {
        return false;
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return false;
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return false;
    }
    const WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws.state != UiWindowState::Active || !ws.visible || ws.document == nullptr) {
        return false;
    }
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return false;
    }
    int32_t vpW = 0;
    int32_t vpH = 0;
    float dpr = 1.0f;
    uint64_t layoutVer = 0u;
    (void)UiWindowStackBridge::GetContextViewport(*m_impl->ui, m_impl->context, vpW, vpH, dpr, layoutVer);
    return VerifyElementHitTargetInDoc(rmlCtx, ws.document, el, vpW, vpH);
}

Result<void> UiWindowStack::SetWindowElementScroll(StringView windowId, StringView elementId, float scrollLeft,
                                                   float scrollTop) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!isfinite(scrollLeft) || !isfinite(scrollTop)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "non-finite scroll offset", 5));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el =
        elementId.IsEmpty() ? static_cast<Rml::Element*>(ws.document) : FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    el->SetScrollLeft(scrollLeft);
    el->SetScrollTop(scrollTop);
    if (elementId.IsEmpty()) {
        ws.savedScrollLeft = el->GetScrollLeft();
        ws.savedScrollTop = el->GetScrollTop();
    } else {
        uint32_t slot = kMaxScrollEntriesPerWindow;
        for (uint32_t i = 0; i < kMaxScrollEntriesPerWindow; ++i) {
            if (ws.trackedScrolls[i].used && ws.trackedScrolls[i].elementId.Equals(elementId)) {
                slot = i;
                break;
            }
            if (!ws.trackedScrolls[i].used && slot == kMaxScrollEntriesPerWindow) {
                slot = i;
            }
        }
        if (slot < kMaxScrollEntriesPerWindow) {
            ws.trackedScrolls[slot].used = true;
            ws.trackedScrolls[slot].elementId.Assign(elementId);
            ws.trackedScrolls[slot].scrollLeft = el->GetScrollLeft();
            ws.trackedScrolls[slot].scrollTop = el->GetScrollTop();
        }
    }
    return Result<void>::Success();
}

Result<void> UiWindowStack::GetWindowElementScroll(StringView windowId, StringView elementId, float& outScrollLeft,
                                                   float& outScrollTop) const noexcept {
    outScrollLeft = 0.0f;
    outScrollTop = 0.0f;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (m_impl->ResolveLiveRmlContextConst() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    const WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el =
        elementId.IsEmpty() ? static_cast<Rml::Element*>(ws.document) : FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    outScrollLeft = el->GetScrollLeft();
    outScrollTop = el->GetScrollTop();
    return Result<void>::Success();
}

Result<void> UiWindowStack::RemoveWindowElement(StringView windowId, StringView elementId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    if (el == ws.document || el->GetParentNode() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "cannot remove document root", 5));
    }

    const bool wasLiveFocused =
        (rmlCtx->GetFocusElement() == el) ||
        (m_impl->focusedWindowId.Equals(windowId) && m_impl->focusedElementId.Equals(elementId));

    if (m_impl->captureActive && m_impl->capturedWindowId.Equals(windowId) &&
        (m_impl->capturedElementPtr == el || m_impl->capturedElementId.Equals(elementId))) {
        m_impl->CancelActivePointerCapture(true, true);
    }

    Rml::Element* parent = el->GetParentNode();
    Rml::ElementPtr removed = parent->RemoveChild(el);
    removed.reset();
    ws.document->UpdateDocument();

    if (wasLiveFocused) {
        const FocusResolution res = m_impl->ResolveFocusTarget(ws, true);
        if (res.element != nullptr) {
            m_impl->ApplyFocusToWindow(rmlCtx, ws, res.element, res.kind, true);
        }
    }
    m_impl->SyncUiSystemContext(rmlCtx, true);
    return Result<void>::Success();
}

Result<void> UiWindowStack::CaptureWindowDomSnapshot(StringView windowId, AllocatorContext allocator,
                                                     UiDomSnapshot& outSnapshot) const noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidArgument, "invalid snapshot allocator", 2));
    }
    if (m_impl->ResolveLiveRmlContextConst() == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 3));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 4));
    }
    const WindowSlot& ws = *m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws.document == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "window document missing", 5));
    }

    int32_t vpW = 0;
    int32_t vpH = 0;
    float dpr = 1.0f;
    uint64_t layoutVer = 0u;
    (void)UiWindowStackBridge::GetContextViewport(*m_impl->ui, m_impl->context, vpW, vpH, dpr, layoutVer);

    outSnapshot.layoutVersion = layoutVer;
    outSnapshot.viewportWidth = vpW;
    outSnapshot.viewportHeight = vpH;
    outSnapshot.dpr = dpr;
    outSnapshot.nodes = Array<UiDomNodeSnapshot>(allocator);
    outSnapshot.visibleCount = 0u;
    outSnapshot.hiddenCount = 0u;
    outSnapshot.overflowCount = 0u;
    if (!outSnapshot.nodes.Reserve(64u)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DOM snapshot reserve failed", 6));
    }

    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(64u)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DOM traverse stack OOM", 7));
    }
    ++m_impl->stats.fullTreeScanCount;
    (void)stack.TryPushBack(ws.document);

    while (!stack.IsEmpty()) {
        Rml::Element* el = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (el == nullptr) {
            continue;
        }
        const Rml::String& tagName = el->GetTagName();
        if (tagName == "#text") {
            continue;
        }

        UiDomNodeSnapshot node{};
        AssignElementId(el, node.id);
        node.tag.Assign(StringView(tagName.c_str(), tagName.size()));
        UiWindowStackBridge::ExtractElementPlainText(el, node.text);
        node.hitRect = UiWindowStackBridge::ReadElementBorderRect(el);

        const bool visChain = ws.visible && UiWindowStackBridge::IsElementVisibleChain(el);
        node.zeroSize = node.hitRect.IsEmpty();
        node.visible = visChain && !node.zeroSize;
        const int64_t rectRight = static_cast<int64_t>(node.hitRect.x) + static_cast<int64_t>(node.hitRect.width);
        const int64_t rectBottom = static_cast<int64_t>(node.hitRect.y) + static_cast<int64_t>(node.hitRect.height);
        node.overflowsViewport = node.visible &&
                                 (node.hitRect.x < 0 || node.hitRect.y < 0 ||
                                  rectRight > static_cast<int64_t>(vpW) ||
                                  rectBottom > static_cast<int64_t>(vpH));
        const bool hasClickAttr = el->HasAttribute("data-event-click") || tagName == "button" || tagName == "input";
        node.clickable = node.visible && hasClickAttr;

        if (node.visible) {
            ++outSnapshot.visibleCount;
        } else {
            ++outSnapshot.hiddenCount;
        }
        if (node.overflowsViewport) {
            ++outSnapshot.overflowCount;
        }

        if (outSnapshot.nodes.Size() >= outSnapshot.nodes.Capacity()) {
            if (!outSnapshot.nodes.Reserve(outSnapshot.nodes.Capacity() * 2u + 32u)) {
                return Result<void>::Failure(MakeStackError(ErrorCode::OutOfMemory, "DOM snapshot grow failed", 8));
            }
        }
        (void)outSnapshot.nodes.TryPushBack(node);

        const int childCount = el->GetNumChildren(false);
        for (int i = childCount - 1; i >= 0; --i) {
            Rml::Element* child = el->GetChild(i);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 32u)) {
                        return Result<void>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "DOM traverse stack grow failed", 9));
                    }
                }
                if (!stack.TryPushBack(child)) {
                    return Result<void>::Failure(
                        MakeStackError(ErrorCode::OutOfMemory, "DOM traverse stack push failed", 10));
                }
            }
        }
    }

    return Result<void>::Success();
}

// ---- Stack introspection & diagnostics ----

uint32_t UiWindowStack::GetStackDepth() const noexcept { return IsInitialized() ? m_impl->count : 0u; }

StringView UiWindowStack::GetWindowIdAt(uint32_t stackIndex) const noexcept {
    if (!IsInitialized() || stackIndex >= m_impl->count) {
        return StringView();
    }
    const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[stackIndex]];
    return ws != nullptr ? ws->windowId.View() : StringView();
}

StringView UiWindowStack::GetTopWindowId() const noexcept {
    if (!IsInitialized() || m_impl->count == 0u) {
        return StringView();
    }
    const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[m_impl->count - 1u]];
    return ws != nullptr ? ws->windowId.View() : StringView();
}

UiWindowState UiWindowStack::GetWindowState(StringView windowId) const noexcept {
    if (!IsInitialized()) {
        return UiWindowState::Idle;
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx >= 0) {
        return m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]]->state;
    }
    const int32_t prepSlot = m_impl->FindPreparingSlotById(windowId);
    if (prepSlot >= 0) {
        return UiWindowState::Preparing;
    }
    return UiWindowState::Idle;
}

UiWindowState UiWindowStack::GetWindowState(UiWindowHandle handle) const noexcept {
    if (!IsInitialized() || !handle.IsValid() || handle.stackGeneration != m_impl->stackGeneration ||
        handle.slot > kMaxWindowStackDepth) {
        return UiWindowState::Idle;
    }
    const WindowSlot* ws = m_impl->slotPtrs[handle.slot - 1u];
    return (ws != nullptr && ws->generation == handle.generation) ? ws->state : UiWindowState::Idle;
}

bool UiWindowStack::IsWindowAlive(StringView windowId) const noexcept {
    return IsInitialized() && m_impl->FindOrderIndexById(windowId) >= 0;
}

bool UiWindowStack::IsWindowHandleAlive(UiWindowHandle handle) const noexcept {
    return IsInitialized() && m_impl->FindOrderIndexByHandle(handle) >= 0;
}

bool UiWindowStack::IsWindowVisible(StringView windowId) const noexcept {
    if (!IsInitialized()) {
        return false;
    }
    const int32_t idx = m_impl->FindOrderIndexById(windowId);
    if (idx < 0) {
        return false;
    }
    const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(idx)]];
    return ws != nullptr && ws->visible;
}

Result<void> UiWindowStack::GetWindowInfo(StringView windowId, UiWindowInfo& outInfo) const noexcept {
    outInfo = UiWindowInfo{};
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        const int32_t prepSlot = m_impl->FindPreparingSlotById(windowId);
        if (prepSlot >= 0) {
            const WindowSlot& ws = *m_impl->slotPtrs[static_cast<uint32_t>(prepSlot)];
            outInfo.windowId = ws.windowId;
            outInfo.handle =
                UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, ws.generation, m_impl->stackGeneration};
            outInfo.mode = ws.mode;
            outInfo.stackIndex = ws.isHudLayer ? 0u : m_impl->count;
            outInfo.documentGeneration = ws.documentGeneration;
            outInfo.visible = false;
            outInfo.isTop = false;
            outInfo.blockedByModal = ws.isHudLayer && (m_impl->cachedModalBarrierIndex >= 0);
            outInfo.handleBackAction = ws.handleBackAction;
            outInfo.closeOnBackdropClick = ws.closeOnBackdropClick;
            outInfo.savedFocusElementId = ws.savedFocusElementId;
            outInfo.rmlSource = ws.rmlPath;
            outInfo.styleSource = ws.stylePath;
            outInfo.state = UiWindowState::Preparing;
            outInfo.requestSeq = ws.requestSeq;
            outInfo.documentVersion = ws.documentVersion;
            outInfo.targetId = ws.targetId;
            outInfo.acceptingActions = false;
            outInfo.subscriptionsActive = false;
            outInfo.isHudLayer = ws.isHudLayer;
            outInfo.sceneTransitionPolicy = ws.sceneTransitionPolicy;
            outInfo.interruptionPolicy = ws.interruptionPolicy;
            outInfo.hiddenBySceneTransition = ws.hiddenBySceneTransition;
            outInfo.pausedByInterruption = ws.pausedByInterruption;
            outInfo.sceneEpoch = ws.sceneEpoch;
            return Result<void>::Success();
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 2));
    }
    const uint32_t slotIdx = m_impl->order[static_cast<uint32_t>(orderIdx)];
    const WindowSlot& ws = *m_impl->slotPtrs[slotIdx];
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;

    outInfo.windowId = ws.windowId;
    outInfo.handle = UiWindowHandle{slotIdx + 1u, ws.generation, m_impl->stackGeneration};
    outInfo.mode = ws.mode;
    outInfo.stackIndex = static_cast<uint32_t>(orderIdx);
    outInfo.documentGeneration = ws.documentGeneration;
    outInfo.visible = ws.visible;
    outInfo.isTop = (static_cast<uint32_t>(orderIdx) + 1u == m_impl->count);
    outInfo.blockedByModal = (barrierIdx >= 0 && orderIdx < barrierIdx);
    outInfo.handleBackAction = ws.handleBackAction;
    outInfo.closeOnBackdropClick = ws.closeOnBackdropClick;
    outInfo.savedFocusElementId = ws.savedFocusElementId;
    outInfo.rmlSource = ws.rmlPath;
    outInfo.styleSource = ws.stylePath;
    outInfo.state = ws.state;
    outInfo.requestSeq = ws.requestSeq;
    outInfo.documentVersion = ws.documentVersion;
    outInfo.targetId = ws.targetId;
    outInfo.acceptingActions = ws.acceptingActions;
    outInfo.subscriptionsActive = ws.subscriptionsActive;
    outInfo.savedScrollLeft = ws.savedScrollLeft;
    outInfo.savedScrollTop = ws.savedScrollTop;
    outInfo.isHudLayer = ws.isHudLayer;
    outInfo.sceneTransitionPolicy = ws.sceneTransitionPolicy;
    outInfo.interruptionPolicy = ws.interruptionPolicy;
    outInfo.hiddenBySceneTransition = ws.hiddenBySceneTransition;
    outInfo.pausedByInterruption = ws.pausedByInterruption;
    outInfo.sceneEpoch = ws.sceneEpoch;
    return Result<void>::Success();
}

bool UiWindowStack::HasActiveModalBarrier() const noexcept {
    return IsInitialized() && m_impl->cachedModalBarrierIndex >= 0;
}

int32_t UiWindowStack::GetModalBarrierIndex() const noexcept {
    return IsInitialized() ? m_impl->cachedModalBarrierIndex : -1;
}

UiWindowStack* UiWindowStack::GetCurrentlyRenderingStack() noexcept {
    return g_renderingStackDepth > 0u ? g_renderingStacks[g_renderingStackDepth - 1u] : nullptr;
}

bool UiWindowStack::RegisterStackObserver(void* userData, UiWindowStackObserverFn fn) noexcept {
    if (!IsInitialized() || fn == nullptr) {
        return false;
    }
    for (uint32_t i = 0u; i < m_impl->stackObserverCount; ++i) {
        if (m_impl->stackObservers[i].userData == userData && m_impl->stackObservers[i].fn == fn) {
            return true;
        }
    }
    if (m_impl->stackObserverCount >= kMaxStackObservers) {
        return false;
    }
    m_impl->stackObservers[m_impl->stackObserverCount++] = StackObserverEntry{userData, fn};
    return true;
}

void UiWindowStack::UnregisterStackObserver(void* userData, UiWindowStackObserverFn fn) noexcept {
    if (m_impl == nullptr || fn == nullptr) {
        return;
    }
    for (uint32_t i = 0u; i < m_impl->stackObserverCount; ++i) {
        if (m_impl->stackObservers[i].userData == userData && m_impl->stackObservers[i].fn == fn) {
            for (uint32_t j = i; j + 1u < m_impl->stackObserverCount; ++j) {
                m_impl->stackObservers[j] = m_impl->stackObservers[j + 1u];
            }
            --m_impl->stackObserverCount;
            m_impl->stackObservers[m_impl->stackObserverCount] = StackObserverEntry{};
            return;
        }
    }
}

UiWindowHandle UiWindowStack::ResolveRenderingNovaViewWindow(StringView viewKey, float originX, float originY,
                                                             float width, float height, bool interactive) noexcept {
    if (!IsInitialized() || !m_impl->renderNovaViewActive || viewKey.IsEmpty() ||
        m_impl->ResolveLiveRmlContextConst() == nullptr) {
        return UiWindowHandle{};
    }
    auto searchRange = [&](uint32_t startOrder, uint32_t startElem, uint32_t endOrderExclusive,
                           bool advanceCursor) noexcept -> UiWindowHandle {
        for (uint32_t oi = startOrder; oi < endOrderExclusive && oi < m_impl->count; ++oi) {
            const uint32_t slotIdx = m_impl->order[oi];
            const WindowSlot* ws = m_impl->slotPtrs[slotIdx];
            if (ws == nullptr || !ws->visible || ws->hiddenBySceneTransition || ws->document == nullptr ||
                (ws->state != UiWindowState::Active && ws->state != UiWindowState::Closing)) {
                continue;
            }
            uint32_t elemOrdinal = 0u;
            for (Rml::Element* el = ws->document; el != nullptr; el = NextWindowNode(ws->document, el)) {
                if (el->GetTagName() != "nova-view") {
                    continue;
                }
                const uint32_t curOrdinal = elemOrdinal++;
                if (oi == startOrder && curOrdinal < startElem) {
                    continue;
                }
                if (!el->IsVisible(true)) {
                    continue;
                }
                const Rml::String attrKey = el->GetAttribute<Rml::String>("view-key", "");
                if (StringView(attrKey.c_str(), attrKey.size()) != viewKey) {
                    continue;
                }
                const Rml::String im = el->GetAttribute<Rml::String>("input-mode", "none");
                const bool elInteractive = (im == "box" || im == "shape");
                if (elInteractive != interactive) {
                    continue;
                }
                const Rml::Vector2f absOrigin = el->GetAbsoluteOffset(Rml::BoxArea::Content);
                const Rml::Vector2f boxSize = el->GetBox().GetSize(Rml::BoxArea::Content);
                if (fabsf(absOrigin.x - originX) <= 0.5f && fabsf(absOrigin.y - originY) <= 0.5f &&
                    fabsf(boxSize.x - width) <= 0.5f && fabsf(boxSize.y - height) <= 0.5f) {
                    if (advanceCursor) {
                        m_impl->renderNovaViewOrderCursor = oi;
                        m_impl->renderNovaViewElemCursor = curOrdinal + 1u;
                    }
                    return UiWindowHandle{slotIdx + 1u, ws->generation, m_impl->stackGeneration};
                }
            }
        }
        return UiWindowHandle{};
    };

    const UiWindowHandle forward =
        searchRange(m_impl->renderNovaViewOrderCursor, m_impl->renderNovaViewElemCursor, m_impl->count, true);
    if (forward.IsValid()) {
        return forward;
    }
    return searchRange(0u, 0u, m_impl->count, false);
}

bool UiWindowStack::IsWindowInputAllowed(UiWindowHandle handle) const noexcept {
    if (!IsInitialized() || !handle.IsValid()) {
        return false;
    }
    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(handle);
    if (orderIdx < 0) {
        return false;
    }
    const WindowSlot* ws = m_impl->slotPtrs[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws == nullptr || ws->state != UiWindowState::Active || !ws->visible || !ws->acceptingActions ||
        ws->hiddenBySceneTransition || ws->pausedByInterruption) {
        return false;
    }
    if (m_impl->cachedModalBarrierIndex >= 0 && orderIdx < m_impl->cachedModalBarrierIndex) {
        return false;
    }
    return true;
}

bool UiWindowStack::IsWindowBlockedByModal(UiWindowHandle handle) const noexcept {
    if (!IsInitialized() || !handle.IsValid() || m_impl->cachedModalBarrierIndex < 0) {
        return false;
    }
    const int32_t orderIdx = m_impl->FindOrderIndexByHandle(handle);
    return orderIdx >= 0 && orderIdx < m_impl->cachedModalBarrierIndex;
}

uint64_t UiWindowStack::GetInteractionGeneration() const noexcept {
    return IsInitialized() ? m_impl->interactionGeneration : 0u;
}

uint64_t UiWindowStack::GetSurfaceVersion() const noexcept { return IsInitialized() ? m_impl->surfaceVersion : 0u; }

uint64_t UiWindowStack::GetWorldKey() const noexcept { return IsInitialized() ? m_impl->worldKey : 0u; }

uint32_t UiWindowStack::GetLiveRmlDocumentCount() const noexcept {
    if (!IsInitialized()) {
        return 0u;
    }
    const Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContextConst();
    if (rmlCtx == nullptr) {
        return 0u;
    }
    const int n = rmlCtx->GetNumDocuments();
    return n > 0 ? static_cast<uint32_t>(n) : 0u;
}

UiWindowStackStats UiWindowStack::GetStats() const noexcept {
    return IsInitialized() ? m_impl->stats : UiWindowStackStats{};
}

} // namespace nova::ui
