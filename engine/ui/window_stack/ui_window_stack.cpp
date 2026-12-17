#include "ui_window_stack.hpp"

#include <new>
#include <stdio.h>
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

[[nodiscard]] Error MakeStackError(ErrorCode code, const char* message, uint32_t position = 0u) noexcept {
    return Error{code, StringView("UI.WindowStack"), StringView(message), position};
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
    return doc->GetElementById(Rml::String(id.Data(), id.Size()));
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

void FormatZIndex(int32_t value, char (&buf)[16]) noexcept {
    (void)snprintf(buf, sizeof(buf), "%d", static_cast<int>(value));
}

// Verifies an element in a live or isolated candidate document with full IsHitTarget semantics:
// visible ancestor chain, opacity > 0, pointer-events != none, non-empty border rect,
// unclipped center inside viewport & ancestor overflow clips, and actual GetElementAtPoint hit.
[[nodiscard]] bool VerifyElementHitTargetInDoc(Rml::Context* rmlCtx, Rml::ElementDocument* doc, Rml::Element* el,
                                               int32_t vpW, int32_t vpH) noexcept {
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
    uint32_t pointerId = 0u;
    uint64_t downInteractionGen = 0u;
    uint64_t downSurfaceVersion = 0u;
    uint64_t downWorldKey = 0u;
};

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
    bool handleBackAction = true;
    bool closeOnBackdropClick = false;
    bool visible = false;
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
    WindowSlot() noexcept = default;
};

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
    StagedRefreshSlot() noexcept = default;
};

} // namespace

struct UiWindowStackImpl {
    AllocatorContext allocator{};
    UiSystem* ui = nullptr;
    UiContextHandle context{};
    UiWindowStackCallbacks callbacks{};
    bool initialized = false;
    uint32_t stackGeneration = 1u;
    uint64_t interactionGeneration = 1u;
    uint64_t surfaceVersion = 1u;
    uint64_t worldKey = 1u;
    uint64_t stackMutationEpoch = 1u;
    uint64_t nextRequestSeq = 0u;
    uint64_t nextCloseRequestSeq = 0u;
    uint64_t nextDocumentVersion = 0u;

    FixedArray<WindowSlot, UiWindowStack::kMaxWindowStackDepth> slots{};
    FixedArray<uint32_t, UiWindowStack::kMaxWindowStackDepth> order{};
    uint32_t count = 0u;

    // Cached modal/exclusive indices: recomputed ONLY when visible layers or window modes change!
    int32_t cachedModalBarrierIndex = -1;
    int32_t cachedExclusiveBaseIndex = 0;

    // Bounded pending reopen queue (indices into slots[] that are Preparing & waitingForOldClose).
    FixedArray<uint32_t, UiWindowStack::kMaxPendingRequests> pendingReopenSlots{};
    uint32_t pendingReopenCount = 0u;

    UiFixedText<64> focusedWindowId{};
    UiFixedText<64> focusedElementId{};
    bool focusedOnRoot = false;

    // Single-active-pointer primary press capture state.
    bool captureActive = false;
    bool captureCanceled = false;
    bool captureIsBackdrop = false;
    bool captureClickEligible = false;
    uint32_t capturedPointerId = 0u;
    uint32_t canceledPointerId = 0u;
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

    // Active locale metadata & staged checked transaction state.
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
    FixedArray<StagedRefreshSlot, UiWindowStack::kMaxWindowStackDepth> staged{};
    uint32_t stagedCount = 0u;

    UiWindowStackStats stats{};

    explicit UiWindowStackImpl(AllocatorContext alloc) noexcept : allocator(alloc) {
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            slots[i].inlineRml = String(alloc);
            slots[i].inlineStyle = String(alloc);
            staged[i].newInlineRml = String(alloc);
            staged[i].newInlineStyle = String(alloc);
        }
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

    void UpdateResourcePeaks() noexcept {
        uint32_t activeDocs = 0u;
        uint32_t activeSubs = 0u;
        uint32_t pendingReqs = 0u;
        uint32_t inFlightCand = 0u;
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            const WindowSlot& ws = slots[i];
            if (ws.state == UiWindowState::Active || ws.state == UiWindowState::Closing) {
                if (ws.document != nullptr) {
                    ++activeDocs;
                }
            }
            if (ws.state == UiWindowState::Active && ws.subscriptionsActive) {
                ++activeSubs;
            }
            if (ws.state == UiWindowState::Preparing || ws.state == UiWindowState::Closing) {
                ++pendingReqs;
            }
            if (ws.state == UiWindowState::Preparing && ws.candidateDocument != nullptr) {
                ++inFlightCand;
            }
        }
        if (hasPendingRefresh && !stagedInvalidated) {
            for (uint32_t i = 0; i < stagedCount; ++i) {
                if (staged[i].active && staged[i].candidateDoc != nullptr) {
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
            const WindowSlot& ws = slots[order[static_cast<uint32_t>(i)]];
            if (ws.state != UiWindowState::Active && ws.state != UiWindowState::Closing) {
                continue;
            }
            if (newBarrier < 0 && (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive)) {
                newBarrier = i;
            }
            if (ws.mode == UiWindowMode::Exclusive) {
                newExclusive = i;
                break;
            }
        }
        cachedModalBarrierIndex = newBarrier;
        cachedExclusiveBaseIndex = newExclusive;
        ++stats.barrierRecomputeCount;
        if (oldBarrier != newBarrier && callbacks.onModalBarrierChanged != nullptr) {
            callbacks.onModalBarrierChanged(callbacks.userData, newBarrier >= 0, newBarrier);
        }
    }

    [[nodiscard]] int32_t FindOrderIndexById(StringView windowId) const noexcept {
        if (windowId.IsEmpty()) {
            return -1;
        }
        for (uint32_t i = 0; i < count; ++i) {
            const WindowSlot& ws = slots[order[i]];
            if ((ws.state == UiWindowState::Active || ws.state == UiWindowState::Closing) &&
                ws.windowId.Equals(windowId)) {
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
            if (slots[i].state == UiWindowState::Preparing && slots[i].windowId.Equals(windowId)) {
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
        const WindowSlot& ws = slots[slotIdx];
        if ((ws.state != UiWindowState::Active && ws.state != UiWindowState::Closing) ||
            ws.generation != handle.generation) {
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
        const WindowSlot& ws = slots[slotIdx];
        if (ws.state == UiWindowState::Preparing && ws.generation == handle.generation) {
            return static_cast<int32_t>(slotIdx);
        }
        return -1;
    }

    [[nodiscard]] uint32_t FindFreeSlot() const noexcept {
        for (uint32_t i = 0; i < UiWindowStack::kMaxWindowStackDepth; ++i) {
            if (slots[i].state == UiWindowState::Idle) {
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

    void ClearWindowSlotToIdle(WindowSlot& ws, Rml::Context* rmlCtx) noexcept {
        if (ws.candidateDocument != nullptr) {
            if (rmlCtx != nullptr) {
                rmlCtx->UnfocusDocument(ws.candidateDocument);
                ws.candidateDocument->Close();
            }
            ws.candidateDocument = nullptr;
        }
        ws.candidateSheet.reset();
        if (ws.document != nullptr) {
            if (rmlCtx != nullptr) {
                rmlCtx->UnfocusDocument(ws.document);
                ws.document->Close();
            }
            ws.document = nullptr;
        }
        ws.state = UiWindowState::Idle;
        ws.visible = false;
        ws.acceptingActions = false;
        ws.subscriptionsActive = false;
        ws.waitingForOldClose = false;
        ws.autoActivateOnOldClose = false;
        ws.payloadReady = false;
        ws.waitCloseSlot = 0u;
        ws.waitCloseGen = 0u;
        ws.generation = BumpGen(ws.generation);
        ws.documentGeneration = BumpGen(ws.documentGeneration);
        ws.requestSeq = 0u;
        ws.closeRequestSeq = 0u;
        ws.documentVersion = 0u;
        ws.targetId = 0u;
        ws.windowId.Clear();
        ws.rmlPath.Clear();
        ws.inlineRml.Release();
        ws.stylePath.Clear();
        ws.inlineStyle.Release();
        ws.defaultFocusElementId.Clear();
        ws.backdropElementId.Clear();
        ws.savedFocusElementId.Clear();
        ws.savedFocusWasRoot = false;
        ws.requiredHitCount = 0u;
        for (uint32_t k = 0; k < kMaxRequiredHitTargets; ++k) {
            ws.requiredHitIds[k].Clear();
        }
        ws.savedScrollLeft = 0.0f;
        ws.savedScrollTop = 0.0f;
        for (uint32_t k = 0; k < kMaxScrollEntriesPerWindow; ++k) {
            ws.trackedScrolls[k] = ScrollRecord{};
        }
    }

    void MarkBackgroundPointersCanceled() noexcept {
        for (uint32_t i = 0; i < kMaxTrackedPointers; ++i) {
            if (bgPointers[i].active) {
                bgPointers[i].canceled = true;
            }
        }
    }

    void RecordBackgroundPointerDown(uint32_t pointerId) noexcept {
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

    [[nodiscard]] bool ConsumeBackgroundPointerUp(uint32_t pointerId, bool& outWasCanceled) noexcept {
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
            Rml::Factory::InstanceStyleSheetString(Rml::String(cssView.Data(), cssView.Size()));
        if (!sheet || UiWindowStackBridge::GetSystemErrorCount(*ui) > errBefore) {
            UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
            return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Failure(
                MakeStackError(ErrorCode::CompileFailed, "RmlUi rejected RCSS stylesheet", 3));
        }
        return Result<Rml::SharedPtr<Rml::StyleSheetContainer>>::Success(std::move(sheet));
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

        const Result<void> cssValid = UiWindowStackBridge::ValidateRmlStylesheets(*ui, context, rmlView);
        if (cssValid.IsErr()) {
            return Result<Rml::ElementDocument*>::Failure(cssValid.GetError());
        }

        Rml::Factory::ClearStyleSheetCache();
        const uint64_t errBefore = UiWindowStackBridge::GetSystemErrorCount(*ui);
        Rml::ElementDocument* doc = rmlCtx->LoadDocumentFromMemory(
            Rml::String(rmlView.Data(), rmlView.Size()), Rml::String(sourceUrl.Data(), sourceUrl.Size()));
        if (doc == nullptr || UiWindowStackBridge::GetSystemErrorCount(*ui) > errBefore) {
            if (doc != nullptr) {
                doc->Close();
            }
            UiWindowStackBridge::RecordMalformedStyleRejection(*ui, context);
            return Result<Rml::ElementDocument*>::Failure(
                MakeStackError(ErrorCode::CompileFailed, "failed to load RML document cleanly", 4));
        }
        // Keep candidate strictly hidden until Preparing -> Active or locale commit.
        doc->SetProperty(Rml::PropertyId::Visibility, Rml::Property(Rml::Style::Visibility::Hidden));
        doc->UpdateDocument();
        ++stats.documentRebuildCount;
        return Result<Rml::ElementDocument*>::Success(doc);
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
            const uint32_t prevPtrId = capturedPointerId;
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
            WindowSlot& ws = slots[order[i]];
            if ((ws.state != UiWindowState::Active && ws.state != UiWindowState::Closing) || ws.document == nullptr) {
                continue;
            }
            const bool shouldShow = static_cast<int32_t>(i) >= exclusiveBase;
            ws.visible = shouldShow;
            char zBuf[16]{};
            FormatZIndex(100 + static_cast<int32_t>(i) * 10, zBuf);
            ws.document->SetProperty("z-index", Rml::String(zBuf));
            if (shouldShow) {
                const bool rmlModal =
                    (barrierIdx >= 0 && static_cast<int32_t>(i) == barrierIdx && i + 1u == count);
                ws.document->Show(rmlModal ? Rml::ModalFlag::Modal : Rml::ModalFlag::None, Rml::FocusFlag::None);
                ws.document->PullToFront();
            } else {
                ws.document->Hide();
            }
        }
    }

    void SyncUiSystemContext(Rml::Context* rmlCtx, bool markDirty) noexcept {
        if (ui == nullptr || !ui->IsInitialized()) {
            return;
        }
        if (count == 0u) {
            focusedWindowId.Clear();
            focusedElementId.Clear();
            focusedOnRoot = false;
            UiWindowStackBridge::SyncContextState(*ui, context, nullptr, false, StringView(), nullptr, markDirty, false);
            return;
        }
        const WindowSlot& topWs = slots[order[count - 1u]];
        const int32_t barrierIdx = cachedModalBarrierIndex;
        StringView backdropId{};
        if (barrierIdx >= 0) {
            backdropId = slots[order[static_cast<uint32_t>(barrierIdx)]].backdropElementId.View();
        }
        Rml::Element* liveFocus = rmlCtx != nullptr ? rmlCtx->GetFocusElement() : nullptr;
        UiWindowStackBridge::SyncContextState(*ui, context, topWs.document, barrierIdx >= 0, backdropId, liveFocus,
                                              markDirty, true);
    }

    [[nodiscard]] FocusResolution ResolveFocusTarget(WindowSlot& ws, bool preferSaved) noexcept {
        FocusResolution res{};
        if (ws.document == nullptr || !ws.visible || ws.state != UiWindowState::Active) {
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
            WindowSlot& cur = slots[order[i]];
            if ((cur.state == UiWindowState::Active || cur.state == UiWindowState::Closing) && cur.visible &&
                cur.document != nullptr) {
                cur.document->PullToFront();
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
        for (int32_t i = static_cast<int32_t>(count) - 1; i >= 0; --i) {
            WindowSlot& ws = slots[order[static_cast<uint32_t>(i)]];
            if (ws.state == UiWindowState::Active && ws.visible && ws.document != nullptr) {
                const FocusResolution res = ResolveFocusTarget(ws, preferSaved);
                if (res.element != nullptr) {
                    ApplyFocusToWindow(rmlCtx, ws, res.element, res.kind, preferSaved);
                    return;
                }
            }
        }
        focusedWindowId.Clear();
        focusedElementId.Clear();
        focusedOnRoot = false;
    }

    struct HitTestOutcome {
        int32_t orderIndex = -1;
        Rml::Element* element = nullptr;
        bool blockedByModal = false;
        bool hitBackdrop = false;
        bool clippedOut = false;
        uint64_t targetId = 0u;
    };

    [[nodiscard]] HitTestOutcome HitTestAllowed(Rml::Context* rmlCtx, int32_t x, int32_t y) noexcept {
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
            WindowSlot& ws = slots[order[static_cast<uint32_t>(i)]];
            if ((ws.state != UiWindowState::Active && ws.state != UiWindowState::Closing) || !ws.visible ||
                ws.document == nullptr) {
                continue;
            }
            // Closing windows stop accepting new actions while keeping their modal barrier!
            if (ws.state == UiWindowState::Closing || !ws.acceptingActions) {
                if (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive) {
                    out.orderIndex = i;
                    out.element = nullptr;
                    out.blockedByModal = true;
                    out.hitBackdrop = true;
                    out.targetId = ws.targetId;
                    return out;
                }
                continue;
            }

            Rml::Element* hit =
                rmlCtx->GetElementAtPoint(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y)), nullptr, ws.document);
            if (hit != nullptr && !IsElementVisibleAndInteractiveChain(hit)) {
                UiWindowStackBridge::RecordHiddenClickRejection(*ui, context);
                hit = nullptr;
            }
            if (hit != nullptr && hit != ws.document && IsPointClippedByAncestorsOrViewport(hit, x, y, vpW, vpH)) {
                ++stats.clippedHitRejections;
                out.clippedOut = true;
                hit = nullptr;
            }
            const bool isBackdrop =
                hit != nullptr && !ws.backdropElementId.IsEmpty() &&
                StringView(hit->GetId().c_str(), hit->GetId().size()) == ws.backdropElementId.View();

            if (ws.mode == UiWindowMode::Overlay) {
                if (hit != nullptr && hit != ws.document && !isBackdrop) {
                    out.orderIndex = i;
                    out.element = hit;
                    out.targetId = ws.targetId;
                    return out;
                }
                if (isBackdrop) {
                    out.orderIndex = i;
                    out.element = hit;
                    out.hitBackdrop = true;
                    out.targetId = ws.targetId;
                    return out;
                }
                continue;
            }

            // Modal or Exclusive barrier reached: NEVER search below this index!
            if (hit != nullptr && hit != ws.document && !isBackdrop) {
                out.orderIndex = i;
                out.element = hit;
                out.targetId = ws.targetId;
                return out;
            }
            out.orderIndex = i;
            out.element = isBackdrop ? hit : nullptr;
            out.blockedByModal = true;
            out.hitBackdrop = true;
            out.targetId = ws.targetId;
            return out;
        }

        if (barrierIdx >= 0) {
            out.orderIndex = barrierIdx;
            out.blockedByModal = true;
            out.hitBackdrop = true;
            out.targetId = slots[order[static_cast<uint32_t>(barrierIdx)]].targetId;
        }
        return out;
    }

    // Invalidates a staged locale refresh when a control event (close / blur / surface / world change) arrives
    // mid-preparation, per docs/ui.md §5.2 ("候选准备期间到达的关窗和失焦先使候选失效，再处理控制事件").
    void InvalidatePendingLocaleRefresh(Rml::Context* rmlCtx) noexcept {
        if (!hasPendingRefresh || stagedInvalidated) {
            return;
        }
        for (uint32_t i = 0; i < stagedCount; ++i) {
            if (staged[i].candidateDoc != nullptr) {
                if (rmlCtx != nullptr) {
                    staged[i].candidateDoc->Close();
                }
                staged[i].candidateDoc = nullptr;
            }
            staged[i].candidateSheet.reset();
            staged[i].newInlineRml.Release();
            staged[i].newInlineStyle.Release();
            staged[i].newRmlPath.Clear();
            staged[i].newStylePath.Clear();
            staged[i].requiredHitCount = 0u;
            staged[i].active = false;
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
                                                           bool verifyDefaultFocus) noexcept {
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
            if (el == nullptr || !VerifyElementHitTargetInDoc(rmlCtx, doc, el, vpW, vpH)) {
                ++stats.hiddenCandidateHitRejections;
                return Result<void>::Failure(MakeStackError(
                    ErrorCode::IncompatibleContent, "candidate required interactive element failed IsHitTarget", 10));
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
        WindowSlot& ws = slots[slotIdx];
        if (ws.state != UiWindowState::Preparing) {
            return Result<UiWindowHandle>::Failure(MakeStackError(ErrorCode::InvalidState, "slot is not Preparing", 1));
        }

        // Apply optional payload overrides into slot before loading.
        if (payload != nullptr) {
            if (payload->useOverrideRml) {
                ws.isInlineRml = payload->isInlineRml;
                ws.rmlPath.Assign(payload->rmlPath);
                if (payload->isInlineRml) {
                    if (!ws.inlineRml.TryAssign(payload->rmlContent)) {
                        ClearWindowSlotToIdle(ws, rmlCtx);
                        UpdateResourcePeaks();
                        return Result<UiWindowHandle>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "payload inline RML OOM", 2));
                    }
                } else {
                    ws.inlineRml.Release();
                }
            }
            if (payload->applyStyle) {
                ws.hasCustomStyle = true;
                ws.isInlineStyle = payload->isInlineStyle;
                if (payload->isInlineStyle) {
                    ws.stylePath.Clear();
                    if (!ws.inlineStyle.TryAssign(payload->stylePathOrContent)) {
                        ClearWindowSlotToIdle(ws, rmlCtx);
                        UpdateResourcePeaks();
                        return Result<UiWindowHandle>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "payload inline style OOM", 3));
                    }
                } else {
                    ws.stylePath.Assign(payload->stylePathOrContent);
                    ws.inlineStyle.Release();
                }
            }
            if (!payload->requiredHitElementIds.IsEmpty()) {
                ws.requiredHitCount = 0u;
                const size_t n = payload->requiredHitElementIds.Size() < kMaxRequiredHitTargets
                                     ? payload->requiredHitElementIds.Size()
                                     : kMaxRequiredHitTargets;
                for (size_t k = 0; k < n; ++k) {
                    ws.requiredHitIds[ws.requiredHitCount++].Assign(payload->requiredHitElementIds[k]);
                }
            }
        }

        // Parse stylesheet if needed.
        Rml::SharedPtr<Rml::StyleSheetContainer> sheet = ws.candidateSheet;
        if (ws.hasCustomStyle && !sheet) {
            const StringView styleSrc = ws.isInlineStyle ? ws.inlineStyle.View() : ws.stylePath.View();
            Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes = ParseStyleSheet(styleSrc, ws.isInlineStyle);
            if (sRes.IsErr()) {
                ClearWindowSlotToIdle(ws, rmlCtx);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(sRes.GetError());
            }
            sheet = std::move(sRes.Value());
        }

        // Load candidate document if not preloaded.
        Rml::ElementDocument* doc = ws.candidateDocument;
        ws.candidateDocument = nullptr;
        ws.candidateSheet.reset();
        if (doc == nullptr) {
            Result<Rml::ElementDocument*> docRes =
                LoadCandidateDocument(rmlCtx, ws.rmlPath.View(), ws.inlineRml.View(), ws.isInlineRml);
            if (docRes.IsErr()) {
                ClearWindowSlotToIdle(ws, rmlCtx);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(docRes.GetError());
            }
            doc = docRes.Value();
        }
        if (sheet) {
            doc->SetStyleSheetContainer(sheet);
            doc->UpdateDocument();
        }

        // Verify first layout & required hit targets before touching live stack!
        if (ws.requiredHitCount > 0u) {
            Result<void> hitCheck = ValidateCandidateHitTargets(rmlCtx, doc, ws.requiredHitIds, ws.requiredHitCount,
                                                                ws.defaultFocusElementId.View(), false);
            if (hitCheck.IsErr()) {
                doc->Close();
                ClearWindowSlotToIdle(ws, rmlCtx);
                UiWindowStackBridge::FlushContextUpdate(*ui, context);
                UpdateResourcePeaks();
                return Result<UiWindowHandle>::Failure(hitCheck.GetError());
            }
        }

        // Save previous top window's focus & scroll before publishing the new active layer.
        if (count > 0u) {
            WindowSlot& prevTop = slots[order[count - 1u]];
            if (prevTop.state == UiWindowState::Active) {
                SaveCurrentWindowFocus(rmlCtx, prevTop);
            }
        }

        // Cancel active pointer capture preempted by stack activation.
        CancelActivePointerCapture(true, true);

        const bool hadBarrier = cachedModalBarrierIndex >= 0;

        ws.document = doc;
        ws.documentGeneration = BumpGen(ws.documentGeneration);
        ws.state = UiWindowState::Active;
        ws.visible = true;
        ws.acceptingActions = true;
        ws.subscriptionsActive = true;
        ws.waitingForOldClose = false;
        ws.autoActivateOnOldClose = false;
        ws.payloadReady = false;
        ws.savedFocusElementId.Clear();
        ws.savedFocusWasRoot = false;

        order[count++] = slotIdx;
        ++stackMutationEpoch;
        ++stats.pushCount;
        ++stats.prepareCompletedCount;

        RecomputeBarrierCache();
        const bool hasBarrierNow = cachedModalBarrierIndex >= 0;
        if (hasBarrierNow && (!hadBarrier || ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive)) {
            UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*ui, context);
        }

        SyncVisibilityAndZOrder();
        const FocusResolution focusRes = ResolveFocusTarget(ws, false);
        if (focusRes.element != nullptr) {
            ApplyFocusToWindow(rmlCtx, ws, focusRes.element, focusRes.kind, false);
        }
        SyncUiSystemContext(rmlCtx, true);
        UpdateResourcePeaks();

        return Result<UiWindowHandle>::Success(UiWindowHandle{slotIdx + 1u, ws.generation, stackGeneration});
    }

    // Active -> Closing transition: revokes capture/subscriptions/actions, preserves modal barrier!
    [[nodiscard]] UiWindowCloseTicket TransitionActiveToClosing(Rml::Context* /*rmlCtx*/, uint32_t orderIdx) noexcept {
        const uint32_t slotIdx = order[orderIdx];
        WindowSlot& ws = slots[slotIdx];
        if (ws.state == UiWindowState::Closing) {
            ++stats.duplicateCloseConsumed;
            UiWindowCloseTicket existing{};
            existing.handle = UiWindowHandle{slotIdx + 1u, ws.generation, stackGeneration};
            existing.closeRequestSeq = ws.closeRequestSeq;
            existing.documentVersion = ws.documentVersion;
            existing.windowId = ws.windowId;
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
            ++interactionGeneration;
            MarkBackgroundPointersCanceled();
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
        return ticket;
    }

    // Closing -> Idle transition: exactly-once cleanup, focus restoration / middle-layer chain repair,
    // and queued same-ID reopen promotion!
    void FinishClosingAtOrderIndex(Rml::Context* rmlCtx, uint32_t orderIdx, bool flushUpdate) noexcept {
        const uint32_t slotIdx = order[orderIdx];
        WindowSlot& ws = slots[slotIdx];
        const bool wasTop = (orderIdx + 1u == count);
        const bool wasBarrier = (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive);
        const bool closedHadFocus = focusedWindowId.Equals(ws.windowId.View());
        const uint32_t closedGen = ws.generation;
        const UiFixedText<64> closedWinId = ws.windowId;

        if (captureActive && capturedSlotIndex == slotIdx) {
            CancelActivePointerCapture(true, true);
        } else {
            ++interactionGeneration;
            MarkBackgroundPointersCanceled();
        }

        ClearWindowSlotToIdle(ws, rmlCtx);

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
        if (wasTop || closedHadFocus) {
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

        // Check pending same-ID reopen queue for any Preparing window waiting on this closed instance!
        for (uint32_t i = 0; i < pendingReopenCount; ++i) {
            const uint32_t queuedSlotIdx = pendingReopenSlots[i];
            WindowSlot& qws = slots[queuedSlotIdx];
            if (qws.state == UiWindowState::Preparing && qws.waitingForOldClose &&
                ((qws.waitCloseSlot == slotIdx && qws.waitCloseGen == closedGen) ||
                 qws.windowId.Equals(closedWinId.View()))) {
                RemovePendingReopenEntry(queuedSlotIdx);
                qws.waitingForOldClose = false;
                if (rmlCtx != nullptr && (qws.autoActivateOnOldClose || qws.payloadReady)) {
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
        for (uint32_t i = 0; i < stagedCount; ++i) {
            if (staged[i].candidateDoc != nullptr) {
                if (rmlCtx != nullptr) {
                    staged[i].candidateDoc->Close();
                }
                staged[i].candidateDoc = nullptr;
            }
            staged[i].candidateSheet.reset();
            staged[i].newInlineRml.Release();
            staged[i].newInlineStyle.Release();
            staged[i].newRmlPath.Clear();
            staged[i].newStylePath.Clear();
            staged[i].requiredHitCount = 0u;
            staged[i].active = false;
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
                    WindowSlot& ws = slots[order[static_cast<uint32_t>(fIdx)]];
                    Rml::Element* curFocus =
                        focusedOnRoot ? static_cast<Rml::Element*>(ws.document)
                                      : FindElementByIdSafe(ws.document, focusedElementId.View());
                    if (curFocus != nullptr && rmlCtx->GetFocusElement() != curFocus) {
                        (void)curFocus->Focus();
                    }
                }
            }
            SyncUiSystemContext(rmlCtx, false);
        }
        UpdateResourcePeaks();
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
    impl->ui = config.uiSystem;
    impl->context = config.context;
    impl->callbacks = config.callbacks;
    impl->initialized = true;
    impl->activeLocaleTag.Assign(config.initialLocaleTag.IsEmpty() ? StringView("en-US") : config.initialLocaleTag);
    impl->activeLocaleGeneration = config.initialLocaleGeneration;
    impl->surfaceVersion = config.initialSurfaceVersion == 0u ? 1u : config.initialSurfaceVersion;
    impl->worldKey = config.initialWorldKey == 0u ? 1u : config.initialWorldKey;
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
        if (impl->hasPendingRefresh) {
            impl->CleanupStagedRefresh(rmlCtx, rmlCtx != nullptr);
        }
        impl->CancelActivePointerCapture(false, true, true);
        for (uint32_t i = 0; i < kMaxWindowStackDepth; ++i) {
            if (impl->slots[i].state != UiWindowState::Idle) {
                impl->ClearWindowSlotToIdle(impl->slots[i], rmlCtx);
            }
        }
        impl->count = 0u;
        impl->pendingReopenCount = 0u;
        impl->cachedModalBarrierIndex = -1;
        impl->cachedExclusiveBaseIndex = 0;
        if (rmlCtx != nullptr) {
            UiWindowStackBridge::FlushContextUpdate(*impl->ui, impl->context);
            impl->SyncUiSystemContext(rmlCtx, true);
        }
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

Result<UiWindowPrepareTicket> UiWindowStack::BeginPushWindow(const UiWindowDesc& desc, bool preloadCandidate) noexcept {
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
    if (desc.windowId.IsEmpty()) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::InvalidArgument, "windowId cannot be empty", 4));
    }
    if (m_impl->FindPreparingSlotById(desc.windowId) >= 0) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::AlreadyExists, "windowId already preparing", 5));
    }

    bool queuedBehindClosing = false;
    uint32_t waitCloseSlot = 0u;
    uint32_t waitCloseGen = 0u;
    const int32_t existingOrderIdx = m_impl->FindOrderIndexById(desc.windowId);
    if (existingOrderIdx >= 0) {
        const uint32_t existSlot = m_impl->order[static_cast<uint32_t>(existingOrderIdx)];
        const WindowSlot& ews = m_impl->slots[existSlot];
        if (ews.state == UiWindowState::Closing) {
            if (m_impl->pendingReopenCount >= kMaxPendingRequests) {
                return Result<UiWindowPrepareTicket>::Failure(
                    MakeStackError(ErrorCode::OutOfCapacity, "pending reopen queue exhausted", 6));
            }
            queuedBehindClosing = true;
            waitCloseSlot = existSlot;
            waitCloseGen = ews.generation;
        } else {
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::AlreadyExists, "duplicate active windowId", 5));
        }
    }

    if (m_impl->count >= kMaxWindowStackDepth) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "window stack full", 7));
    }
    const uint32_t freeSlot = m_impl->FindFreeSlot();
    if (freeSlot >= kMaxWindowStackDepth) {
        return Result<UiWindowPrepareTicket>::Failure(
            MakeStackError(ErrorCode::OutOfCapacity, "no free window slot", 8));
    }

    WindowSlot& ws = m_impl->slots[freeSlot];
    if (desc.isInlineRml) {
        if (!ws.inlineRml.TryAssign(desc.rmlContent)) {
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::OutOfMemory, "inline RML copy OOM", 9));
        }
    } else {
        ws.inlineRml.Release();
    }
    if (desc.applyInitialStyle && desc.isInlineStyle) {
        if (!ws.inlineStyle.TryAssign(desc.stylePathOrContent)) {
            ws.inlineRml.Release();
            return Result<UiWindowPrepareTicket>::Failure(
                MakeStackError(ErrorCode::OutOfMemory, "inline style copy OOM", 10));
        }
    } else {
        ws.inlineStyle.Release();
    }

    // Optional early preload of candidate stylesheet + hidden document (isolated from input & focus!).
    Rml::SharedPtr<Rml::StyleSheetContainer> preSheet{};
    Rml::ElementDocument* preDoc = nullptr;
    if (preloadCandidate) {
        if (desc.applyInitialStyle) {
            Result<Rml::SharedPtr<Rml::StyleSheetContainer>> sRes =
                m_impl->ParseStyleSheet(desc.stylePathOrContent, desc.isInlineStyle);
            if (sRes.IsErr()) {
                ws.inlineRml.Release();
                ws.inlineStyle.Release();
                return Result<UiWindowPrepareTicket>::Failure(sRes.GetError());
            }
            preSheet = std::move(sRes.Value());
        }
        Result<Rml::ElementDocument*> dRes =
            m_impl->LoadCandidateDocument(rmlCtx, desc.rmlPath, desc.rmlContent, desc.isInlineRml);
        if (dRes.IsErr()) {
            ws.inlineRml.Release();
            ws.inlineStyle.Release();
            return Result<UiWindowPrepareTicket>::Failure(dRes.GetError());
        }
        preDoc = dRes.Value();
        if (preSheet) {
            preDoc->SetStyleSheetContainer(preSheet);
            preDoc->UpdateDocument();
        }
    }

    ws.state = UiWindowState::Preparing;
    ws.requestSeq = ++m_impl->nextRequestSeq;
    ws.closeRequestSeq = 0u;
    ws.documentVersion = ++m_impl->nextDocumentVersion;
    ws.targetId = EncodeWindowTargetId(m_impl->stackGeneration, freeSlot, ws.generation);
    ws.windowId.Assign(desc.windowId);
    ws.mode = desc.mode;
    ws.handleBackAction = desc.handleBackAction;
    ws.closeOnBackdropClick = desc.closeOnBackdropClick;
    ws.visible = false;
    ws.acceptingActions = false;
    ws.subscriptionsActive = false;
    ws.waitingForOldClose = queuedBehindClosing;
    ws.autoActivateOnOldClose = false;
    ws.payloadReady = false;
    ws.waitCloseSlot = waitCloseSlot;
    ws.waitCloseGen = waitCloseGen;
    ws.isInlineRml = desc.isInlineRml;
    ws.rmlPath.Assign(desc.rmlPath);
    ws.hasCustomStyle = desc.applyInitialStyle;
    ws.isInlineStyle = desc.isInlineStyle;
    if (desc.applyInitialStyle && !desc.isInlineStyle) {
        ws.stylePath.Assign(desc.stylePathOrContent);
    } else {
        ws.stylePath.Clear();
    }
    ws.defaultFocusElementId.Assign(desc.defaultFocusElementId);
    ws.backdropElementId.Assign(desc.backdropElementId);
    ws.savedFocusElementId.Clear();
    ws.savedFocusWasRoot = false;
    ws.requiredHitCount = 0u;
    const size_t nReq = desc.requiredHitElementIds.Size() < kMaxRequiredHitTargets ? desc.requiredHitElementIds.Size()
                                                                                   : kMaxRequiredHitTargets;
    for (size_t k = 0; k < nReq; ++k) {
        ws.requiredHitIds[ws.requiredHitCount++].Assign(desc.requiredHitElementIds[k]);
    }
    ws.document = nullptr;
    ws.candidateDocument = preDoc;
    ws.candidateSheet = std::move(preSheet);

    if (queuedBehindClosing) {
        m_impl->pendingReopenSlots[m_impl->pendingReopenCount++] = freeSlot;
        ++m_impl->stats.reopenQueuedCount;
    }
    ++m_impl->stats.prepareStartedCount;
    m_impl->UpdateResourcePeaks();

    UiWindowPrepareTicket ticket{};
    ticket.handle = UiWindowHandle{freeSlot + 1u, ws.generation, m_impl->stackGeneration};
    ticket.requestSeq = ws.requestSeq;
    ticket.documentVersion = ws.documentVersion;
    ticket.windowId = ws.windowId;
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
    // 4-tuple async callback verification: stackGeneration, slot+windowGeneration, requestSeq, documentVersion.
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::StaleLease, "stale prepare ticket (stack/slot)", 3));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    WindowSlot& ws = m_impl->slots[slotIdx];
    if (ws.state != UiWindowState::Preparing || ws.generation != ticket.handle.generation ||
        ws.requestSeq != ticket.requestSeq || ws.documentVersion != ticket.documentVersion) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        return Result<UiWindowHandle>::Failure(
            MakeStackError(ErrorCode::StaleLease, "stale prepare ticket (gen/req/docVer)", 4));
    }

    if (ws.waitingForOldClose) {
        // Store payload if supplied and defer activation until old Closing instance reaches Idle.
        if (payload != nullptr) {
            if (payload->useOverrideRml) {
                ws.isInlineRml = payload->isInlineRml;
                ws.rmlPath.Assign(payload->rmlPath);
                if (payload->isInlineRml) {
                    if (!ws.inlineRml.TryAssign(payload->rmlContent)) {
                        return Result<UiWindowHandle>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "deferred payload RML OOM", 5));
                    }
                } else {
                    ws.inlineRml.Release();
                }
            }
            if (payload->applyStyle) {
                ws.hasCustomStyle = true;
                ws.isInlineStyle = payload->isInlineStyle;
                if (payload->isInlineStyle) {
                    ws.stylePath.Clear();
                    if (!ws.inlineStyle.TryAssign(payload->stylePathOrContent)) {
                        return Result<UiWindowHandle>::Failure(
                            MakeStackError(ErrorCode::OutOfMemory, "deferred payload style OOM", 6));
                    }
                } else {
                    ws.stylePath.Assign(payload->stylePathOrContent);
                    ws.inlineStyle.Release();
                }
            }
        }
        ws.payloadReady = true;
        return Result<UiWindowHandle>::Success(ticket.handle);
    }

    return m_impl->ActivatePreparingSlot(rmlCtx, slotIdx, payload);
}

Result<void> UiWindowStack::CancelPreparingWindow(UiWindowPrepareTicket ticket) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "UiWindowStack not initialized", 1));
    }
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale prepare ticket", 2));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    WindowSlot& ws = m_impl->slots[slotIdx];
    if (ws.state != UiWindowState::Preparing || ws.generation != ticket.handle.generation ||
        ws.requestSeq != ticket.requestSeq || ws.documentVersion != ticket.documentVersion) {
        ++m_impl->stats.staleAsyncCompletionsRejected;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale prepare ticket", 3));
    }

    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->RemovePendingReopenEntry(slotIdx);
    m_impl->ClearWindowSlotToIdle(ws, rmlCtx);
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
    if (m_impl->slots[slotIdx].waitingForOldClose) {
        m_impl->slots[slotIdx].autoActivateOnOldClose = true;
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
        WindowSlot& pws = m_impl->slots[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, pws.generation, m_impl->stackGeneration};
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
        (void)CancelPreparingWindow(pt);
        UiWindowCloseTicket doneTicket{};
        doneTicket.handle = pt.handle;
        doneTicket.closeRequestSeq = ++m_impl->nextCloseRequestSeq;
        doneTicket.documentVersion = pt.documentVersion;
        doneTicket.windowId = pt.windowId;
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
        WindowSlot& pws = m_impl->slots[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = handle;
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
        (void)CancelPreparingWindow(pt);
        UiWindowCloseTicket doneTicket{};
        doneTicket.handle = handle;
        doneTicket.closeRequestSeq = ++m_impl->nextCloseRequestSeq;
        doneTicket.documentVersion = pt.documentVersion;
        doneTicket.windowId = pt.windowId;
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
    if (!ticket.IsValid() || ticket.handle.stackGeneration != m_impl->stackGeneration ||
        ticket.handle.slot > kMaxWindowStackDepth) {
        ++m_impl->stats.staleCloseCompletionsRejected;
        return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "stale close ticket", 3));
    }
    const uint32_t slotIdx = ticket.handle.slot - 1u;
    const WindowSlot& ws = m_impl->slots[slotIdx];
    if (ws.state != UiWindowState::Closing || ws.generation != ticket.handle.generation ||
        ws.closeRequestSeq != ticket.closeRequestSeq || ws.documentVersion != ticket.documentVersion) {
        ++m_impl->stats.staleCloseCompletionsRejected;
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
    const uint32_t toPop = m_impl->count - 1u - targetU;
    if (toPop == 0u) {
        return Result<uint32_t>::Success(0u);
    }

    m_impl->CancelActivePointerCapture(true, true);
    bool crossedBarrier = false;
    for (uint32_t k = 0; k < toPop; ++k) {
        const uint32_t topOrderIdx = m_impl->count - 1u;
        const uint32_t slotIdx = m_impl->order[topOrderIdx];
        WindowSlot& ws = m_impl->slots[slotIdx];
        if (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive) {
            crossedBarrier = true;
        }
        ++m_impl->stats.closeStartedCount;
        m_impl->ClearWindowSlotToIdle(ws, rmlCtx);
        --m_impl->count;
        ++m_impl->stats.popCount;
        ++m_impl->stats.closeCompletedCount;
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
            WindowSlot& pws = m_impl->slots[static_cast<uint32_t>(prepSlot)];
            UiWindowPrepareTicket pt{};
            pt.handle = UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, pws.generation, m_impl->stackGeneration};
            pt.requestSeq = pws.requestSeq;
            pt.documentVersion = pws.documentVersion;
            pt.windowId = pws.windowId;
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
        WindowSlot& pws = m_impl->slots[static_cast<uint32_t>(prepSlot)];
        UiWindowPrepareTicket pt{};
        pt.handle = handle;
        pt.requestSeq = pws.requestSeq;
        pt.documentVersion = pws.documentVersion;
        pt.windowId = pws.windowId;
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
    const bool hadBarrier = m_impl->cachedModalBarrierIndex >= 0;
    m_impl->CancelActivePointerCapture(true, true, true);

    for (uint32_t i = 0; i < kMaxWindowStackDepth; ++i) {
        if (m_impl->slots[i].state != UiWindowState::Idle) {
            m_impl->ClearWindowSlotToIdle(m_impl->slots[i], rmlCtx);
        }
    }
    m_impl->count = 0u;
    m_impl->pendingReopenCount = 0u;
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
    WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    if (ws.state != UiWindowState::Active || !ws.visible || ws.document == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "window is hidden or closing", 5));
    }
    Rml::Element* target =
        elementId.IsEmpty() ? static_cast<Rml::Element*>(ws.document) : FindElementByIdSafe(ws.document, elementId);
    if (target == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "focus target element not found", 6));
    }
    if (!IsElementFocusable(target)) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidState, "target element is not focusable", 7));
    }
    m_impl->ApplyFocusToWindow(rmlCtx, ws, target, FocusCandidateKind::Default, false);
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

Result<UiInputRouteResult> UiWindowStack::ProcessPointerMove(uint32_t pointerId, int32_t x, int32_t y,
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
            res.hitWindowId = m_impl->slots[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]].windowId;
        }
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    if (hit.orderIndex >= 0 && hit.element != nullptr) {
        (void)rmlCtx->ProcessMouseMove(x, y, 0);
        res.consumed = true;
        res.hitBackdrop = hit.hitBackdrop;
        res.hitWindowId = m_impl->slots[m_impl->order[static_cast<uint32_t>(hit.orderIndex)]].windowId;
        AssignElementId(hit.element, res.hitElementId);
        return Result<UiInputRouteResult>::Success(res);
    }

    (void)rmlCtx->ProcessMouseLeave();
    return Result<UiInputRouteResult>::Success(res);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerDown(uint32_t pointerId, int32_t x, int32_t y,
                                                             uint64_t sequence) noexcept {
    return ProcessPointerDown(pointerId, UiPointerButton::Primary, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerDown(uint32_t pointerId, UiPointerButton button, int32_t x,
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
            res.hitWindowId = m_impl->slots[m_impl->order[static_cast<uint32_t>(secHit.orderIndex)]].windowId;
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

    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y);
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
            const WindowSlot& ws = m_impl->slots[slotIdx];
            res.hitWindowId = ws.windowId;
            if (ws.state == UiWindowState::Active && ws.acceptingActions && ws.closeOnBackdropClick) {
                m_impl->captureActive = true;
                m_impl->captureIsBackdrop = true;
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
                m_impl->capturedElementId = ws.backdropElementId;
                m_impl->capturedElementPtr = nullptr;
                res.captureStarted = true;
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
    WindowSlot& ws = m_impl->slots[slotIdx];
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

Result<UiInputRouteResult> UiWindowStack::ProcessPointerUp(uint32_t pointerId, int32_t x, int32_t y,
                                                           uint64_t sequence) noexcept {
    return ProcessPointerUp(pointerId, UiPointerButton::Primary, x, y, sequence);
}

Result<UiInputRouteResult> UiWindowStack::ProcessPointerUp(uint32_t pointerId, UiPointerButton button, int32_t x,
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
    const bool identityValid = (capOrderIdx >= 0) &&
                               (m_impl->order[static_cast<uint32_t>(capOrderIdx)] == capSlot) &&
                               (m_impl->slots[capSlot].state == UiWindowState::Active) &&
                               (m_impl->slots[capSlot].acceptingActions) &&
                               (m_impl->slots[capSlot].generation == capGen) &&
                               (m_impl->slots[capSlot].documentGeneration == capDocGen) &&
                               (m_impl->slots[capSlot].documentVersion == capDocVer) &&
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

    const UiWindowStackImpl::HitTestOutcome hit = m_impl->HitTestAllowed(rmlCtx, x, y);
    res.clippedOut = hit.clippedOut;
    res.hitTargetId = hit.targetId;

    if (wasBackdrop) {
        res.consumed = true;
        res.hitBackdrop = true;
        res.blockedByModal = modalActive;
        res.hitWindowId = capWinId;
        if (wasClickEligible && hit.orderIndex == capOrderIdx && hit.hitBackdrop &&
            m_impl->slots[capSlot].closeOnBackdropClick) {
            ++m_impl->stats.popCount;
            m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(capOrderIdx), true);
            res.backdropClosedWindow = true;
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
            sameTarget =
                (hit.element == capElPtr) && IsElementInDocumentFast(m_impl->slots[capSlot].document, capElPtr);
        }
    }

    if (sameTarget) {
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

Result<UiInputRouteResult> UiWindowStack::ProcessPointerCancel(uint32_t pointerId, uint64_t sequence) noexcept {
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
    m_impl->CancelActivePointerCapture(true, true, true);
    if (rmlCtx != nullptr) {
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
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    m_impl->InvalidatePendingLocaleRefresh(rmlCtx);
    m_impl->CancelActivePointerCapture(true, true, true);
    if (rmlCtx != nullptr) {
        UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(*m_impl->ui, m_impl->context);
    }
}

bool UiWindowStack::IsPointerCaptureActive() const noexcept { return IsInitialized() && m_impl->captureActive; }

uint32_t UiWindowStack::GetCapturedPointerId() const noexcept {
    return (IsInitialized() && m_impl->captureActive) ? m_impl->capturedPointerId : 0u;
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

    UiKeyRouteResult res{};
    const int32_t barrierIdx = m_impl->cachedModalBarrierIndex;
    const bool modalBarrier = barrierIdx >= 0;

    res.gameplayKeyEdge =
        UiWindowStackBridge::ProcessKeyCapture(*m_impl->ui, m_impl->context, keyCode, pressed, modalBarrier);
    res.focusedElementId = m_impl->focusedElementId;

    if (modalBarrier) {
        res.consumedByUi = true;
        res.blockedByModal = true;
        res.gameplayKeyEdge = false;
        if (m_impl->count > 0u) {
            res.targetWindowId = m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId;
        }
        ++m_impl->stats.modalBlockedKeys;
        return Result<UiKeyRouteResult>::Success(res);
    }

    if (m_impl->count > 0u) {
        res.targetWindowId = m_impl->focusedWindowId.IsEmpty()
                                 ? m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId
                                 : m_impl->focusedWindowId;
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
        const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(i)]];
        if (ws.state == UiWindowState::Closing) {
            res.handled = true;
            res.consumedWhileClosing = true;
            res.closedWindow = false;
            res.blockedByModal = (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive);
            res.handledByWindowId = ws.windowId;
            res.newTopWindowId = m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId;
            res.restoredFocusElementId = m_impl->focusedElementId;
            ++m_impl->stats.duplicateCloseConsumed;
            ++m_impl->stats.backActionsHandled;
            return Result<UiBackActionResult>::Success(res);
        }
        if (ws.state != UiWindowState::Active || !ws.visible) {
            continue;
        }
        if (ws.handleBackAction) {
            res.handled = true;
            res.closedWindow = true;
            res.handledByWindowId = ws.windowId;
            res.closedWindowId = ws.windowId;
            if (static_cast<uint32_t>(i) + 1u < m_impl->count) {
                ++m_impl->stats.closeMiddleCount;
            } else {
                ++m_impl->stats.popCount;
            }
            ++m_impl->stats.backActionsHandled;
            m_impl->CloseWindowAtOrderIndex(rmlCtx, static_cast<uint32_t>(i), true);
            if (m_impl->count > 0u) {
                res.newTopWindowId = m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId;
            }
            res.restoredFocusElementId = m_impl->focusedElementId;
            return Result<UiBackActionResult>::Success(res);
        }
        if (ws.mode == UiWindowMode::Modal || ws.mode == UiWindowMode::Exclusive) {
            res.handled = true;
            res.blockedByModal = true;
            res.closedWindow = false;
            res.handledByWindowId = ws.windowId;
            res.newTopWindowId = m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId;
            res.restoredFocusElementId = m_impl->focusedElementId;
            ++m_impl->stats.modalBlockedBackActions;
            ++m_impl->stats.backActionsHandled;
            return Result<UiBackActionResult>::Success(res);
        }
    }

    if (barrierIdx >= 0) {
        res.handled = true;
        res.blockedByModal = true;
        res.handledByWindowId = m_impl->slots[m_impl->order[static_cast<uint32_t>(barrierIdx)]].windowId;
        res.newTopWindowId = m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId;
        res.restoredFocusElementId = m_impl->focusedElementId;
        ++m_impl->stats.modalBlockedBackActions;
        ++m_impl->stats.backActionsHandled;
    }
    return Result<UiBackActionResult>::Success(res);
}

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

    // Verify all overrides refer to live Active windows before staging anything.
    for (size_t k = 0; k < request.overrides.Size(); ++k) {
        const int32_t idx = m_impl->FindOrderIndexById(request.overrides[k].windowId);
        if (idx < 0 || m_impl->slots[m_impl->order[static_cast<uint32_t>(idx)]].state != UiWindowState::Active) {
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
        WindowSlot& ws = m_impl->slots[slotIdx];
        m_impl->SaveScrollState(ws);

        StagedRefreshSlot& st = m_impl->staged[i];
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
            if (willBeVisible && (st.requiredHitCount > 0u || request.verifyCriticalHitTargets)) {
                Result<void> hitValid = m_impl->ValidateCandidateHitTargets(
                    rmlCtx, st.candidateDoc, st.requiredHitIds, st.requiredHitCount, ws.defaultFocusElementId.View(),
                    request.verifyCriticalHitTargets);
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
        const StagedRefreshSlot& st = m_impl->staged[i];
        if (!st.active || m_impl->order[i] != st.slotIndex) {
            m_impl->stagedValidated = false;
            return Result<void>::Failure(MakeStackError(ErrorCode::StaleLease, "window order changed before commit", 8));
        }
        const WindowSlot& ws = m_impl->slots[st.slotIndex];
        if (ws.state != UiWindowState::Active || ws.generation != st.expectedWindowGen ||
            ws.documentGeneration != st.expectedDocGen || ws.documentVersion != st.expectedDocVersion) {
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
                    rmlCtx, st.candidateDoc, st.requiredHitIds, st.requiredHitCount, ws.defaultFocusElementId.View(),
                    m_impl->stagedVerifyHitTargets);
                if (hitRes.IsErr()) {
                    m_impl->stagedValidated = false;
                    return hitRes;
                }
            }
        } else if (ws.document == nullptr) {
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
    for (uint32_t i = 0; i < m_impl->count; ++i) {
        m_impl->SaveScrollState(m_impl->slots[m_impl->order[i]]);
    }
    if (m_impl->count > 0u) {
        const int32_t focusOrderIdx = m_impl->FindOrderIndexById(m_impl->focusedWindowId.View());
        if (focusOrderIdx >= 0) {
            m_impl->SaveCurrentWindowFocus(rmlCtx, m_impl->slots[m_impl->order[static_cast<uint32_t>(focusOrderIdx)]]);
        }
    }

    // Cancel old press/capture so stale pointer Up can NEVER fire on post-locale-switch layout!
    m_impl->CancelActivePointerCapture(true, true, true);

    for (uint32_t i = 0; i < m_impl->stagedCount; ++i) {
        StagedRefreshSlot& st = m_impl->staged[i];
        if (!st.active) {
            continue;
        }
        WindowSlot& ws = m_impl->slots[st.slotIndex];
        if (st.replaceDocument && st.candidateDoc != nullptr) {
            if (ws.document != nullptr) {
                rmlCtx->UnfocusDocument(ws.document);
                ws.document->Close();
            }
            ws.document = st.candidateDoc;
            st.candidateDoc = nullptr;
            ws.documentGeneration = BumpGen(ws.documentGeneration);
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
    m_impl->RestoreFocusToTopVisible(rmlCtx, true);
    for (uint32_t i = 0; i < m_impl->count; ++i) {
        m_impl->RestoreScrollState(m_impl->slots[m_impl->order[i]]);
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
    const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    el->SetInnerRML(Rml::String(utf8Text.Data(), utf8Text.Size()));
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
    WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    el->SetProperty("display", visible ? "block" : "none");
    ws.document->UpdateDocument();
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
    const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
    Rml::Element* el = FindElementByIdSafe(ws.document, elementId);
    if (el == nullptr) {
        return Result<UiRectI>::Failure(MakeStackError(ErrorCode::NotFound, "elementId not found", 4));
    }
    return Result<UiRectI>::Success(UiWindowStackBridge::ReadElementBorderRect(el));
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
    const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
    Rml::Context* rmlCtx = m_impl->ResolveLiveRmlContext();
    if (rmlCtx == nullptr) {
        return Result<void>::Failure(MakeStackError(ErrorCode::InvalidHandle, "UI context is no longer alive", 2));
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx < 0) {
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 3));
    }
    WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
    const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
    WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
    const WindowSlot& ws = m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]];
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
        node.overflowsViewport = node.visible &&
                                 (node.hitRect.x < 0 || node.hitRect.y < 0 ||
                                  (node.hitRect.x + node.hitRect.width) > vpW ||
                                  (node.hitRect.y + node.hitRect.height) > vpH);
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
                    (void)stack.Reserve(stack.Capacity() * 2u + 32u);
                }
                (void)stack.TryPushBack(child);
            }
        }
    }

    return Result<void>::Success();
}

uint32_t UiWindowStack::GetStackDepth() const noexcept { return IsInitialized() ? m_impl->count : 0u; }

StringView UiWindowStack::GetWindowIdAt(uint32_t stackIndex) const noexcept {
    if (!IsInitialized() || stackIndex >= m_impl->count) {
        return StringView();
    }
    return m_impl->slots[m_impl->order[stackIndex]].windowId.View();
}

StringView UiWindowStack::GetTopWindowId() const noexcept {
    if (!IsInitialized() || m_impl->count == 0u) {
        return StringView();
    }
    return m_impl->slots[m_impl->order[m_impl->count - 1u]].windowId.View();
}

UiWindowState UiWindowStack::GetWindowState(StringView windowId) const noexcept {
    if (!IsInitialized()) {
        return UiWindowState::Idle;
    }
    const int32_t orderIdx = m_impl->FindOrderIndexById(windowId);
    if (orderIdx >= 0) {
        return m_impl->slots[m_impl->order[static_cast<uint32_t>(orderIdx)]].state;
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
    const WindowSlot& ws = m_impl->slots[handle.slot - 1u];
    return (ws.generation == handle.generation) ? ws.state : UiWindowState::Idle;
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
    return m_impl->slots[m_impl->order[static_cast<uint32_t>(idx)]].visible;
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
            const WindowSlot& ws = m_impl->slots[static_cast<uint32_t>(prepSlot)];
            outInfo.windowId = ws.windowId;
            outInfo.handle =
                UiWindowHandle{static_cast<uint32_t>(prepSlot) + 1u, ws.generation, m_impl->stackGeneration};
            outInfo.mode = ws.mode;
            outInfo.stackIndex = m_impl->count;
            outInfo.documentGeneration = ws.documentGeneration;
            outInfo.visible = false;
            outInfo.isTop = false;
            outInfo.blockedByModal = false;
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
            return Result<void>::Success();
        }
        return Result<void>::Failure(MakeStackError(ErrorCode::NotFound, "windowId not found", 2));
    }
    const uint32_t slotIdx = m_impl->order[static_cast<uint32_t>(orderIdx)];
    const WindowSlot& ws = m_impl->slots[slotIdx];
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
    return Result<void>::Success();
}

bool UiWindowStack::HasActiveModalBarrier() const noexcept {
    return IsInitialized() && m_impl->cachedModalBarrierIndex >= 0;
}

int32_t UiWindowStack::GetModalBarrierIndex() const noexcept {
    return IsInitialized() ? m_impl->cachedModalBarrierIndex : -1;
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
