#include "runtime_app_internal.hpp"

#include <float.h>
#include <limits.h>
#include <stdlib.h>

namespace nova::runtime2d {

using namespace internal;

// Prepared window, theme, confirm-dialog, virtualized-list, and binding tokens are owned by one
// transaction until commit or reverse cancellation (strictly zero-STL per ADR-0012).
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
namespace {

constexpr const char* kRuntimeUiCommandModel = "__nova_ui";
constexpr size_t kMaxScriptUiBridgeApps = 16u;
constexpr size_t kMaxScriptVirtualListsPerApp = 8u;
constexpr size_t kMaxScriptChatLogsPerApp = 8u;
constexpr uint32_t kMaxScriptConfirmGuards = 8u;
constexpr size_t kMaxStagedUiTxMeta = 16u;
constexpr float kMaxConfirmArmDelayMs = 60000.0f;
constexpr float kMaxVirtualListMetricPx = 100000.0f;

struct StagedUiTxMeta {
    const StagedUiTransaction* tx = nullptr;
    const Runtime2DAppImpl* owner = nullptr;
    ui::UiWindowStack* stack = nullptr;
    uint64_t targetWorldKey = 0u;
    bool isResetCandidate = false;
    bool hasThemeSwitch = false;
    size_t themeEntryIndex = SIZE_MAX;
};

StagedUiTxMeta g_stagedUiTxMeta[kMaxStagedUiTxMeta]{};

[[nodiscard]] StagedUiTxMeta* FindStagedUiTxMeta(const StagedUiTransaction* tx) noexcept {
    if (tx == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxStagedUiTxMeta; ++i) {
        if (g_stagedUiTxMeta[i].tx == tx) {
            return &g_stagedUiTxMeta[i];
        }
    }
    return nullptr;
}

[[nodiscard]] StagedUiTxMeta* EnsureStagedUiTxMeta(const StagedUiTransaction* tx,
                                                   const Runtime2DAppImpl* owner) noexcept {
    if (tx == nullptr) {
        return nullptr;
    }
    if (StagedUiTxMeta* existing = FindStagedUiTxMeta(tx)) {
        existing->owner = owner;
        return existing;
    }
    for (size_t i = 0u; i < kMaxStagedUiTxMeta; ++i) {
        if (g_stagedUiTxMeta[i].tx == nullptr) {
            g_stagedUiTxMeta[i] = StagedUiTxMeta{};
            g_stagedUiTxMeta[i].tx = tx;
            g_stagedUiTxMeta[i].owner = owner;
            return &g_stagedUiTxMeta[i];
        }
    }
    return nullptr;
}

void ClearStagedUiTxMeta(const StagedUiTransaction* tx) noexcept {
    if (StagedUiTxMeta* existing = FindStagedUiTxMeta(tx)) {
        *existing = StagedUiTxMeta{};
    }
}

void ClearStagedUiTxMetaForOwner(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return;
    }
    for (size_t i = 0u; i < kMaxStagedUiTxMeta; ++i) {
        if (g_stagedUiTxMeta[i].owner == owner) {
            g_stagedUiTxMeta[i] = StagedUiTxMeta{};
        }
    }
}

struct ScriptVirtualListSlot {
    bool active = false;
    uint64_t worldKey = 0u;
    ui::UiFixedText<64> listId{};
    ui::UiVirtualizedListController controller{};
    uint32_t poolCapacity = 0u;

    void ShutdownSlot() noexcept {
        controller.Shutdown();
        active = false;
        worldKey = 0u;
        listId.Clear();
        poolCapacity = 0u;
    }
};

struct ScriptChatLogSlot {
    bool active = false;
    uint64_t worldKey = 0u;
    ui::UiFixedText<64> chatId{};
    ui::UiChatLogController controller{};
    uint32_t poolCapacity = 0u;

    void ShutdownSlot() noexcept {
        controller.Shutdown();
        active = false;
        worldKey = 0u;
        chatId.Clear();
        poolCapacity = 0u;
    }
};

struct ScriptUiBridgeSidecar {
    Runtime2DAppImpl* owner = nullptr;
    const Renderer2D* rendererKey = nullptr;
    FixedArray<ScriptVirtualListSlot, kMaxScriptVirtualListsPerApp> vlists{};
    FixedArray<ScriptChatLogSlot, kMaxScriptChatLogsPerApp> chatLogs{};

    void ShutdownAllVirtualLists() noexcept {
        for (size_t i = 0u; i < vlists.Size(); ++i) {
            if (vlists[i].active) {
                vlists[i].ShutdownSlot();
            }
        }
    }

    void ShutdownAllChatLogs() noexcept {
        for (size_t i = 0u; i < chatLogs.Size(); ++i) {
            if (chatLogs[i].active) {
                chatLogs[i].ShutdownSlot();
            }
        }
    }

    void PruneWorldMismatch(uint64_t liveWorldKey) noexcept {
        for (size_t i = 0u; i < vlists.Size(); ++i) {
            if (vlists[i].active && vlists[i].worldKey != liveWorldKey) {
                vlists[i].ShutdownSlot();
            }
        }
        for (size_t i = 0u; i < chatLogs.Size(); ++i) {
            if (chatLogs[i].active && chatLogs[i].worldKey != liveWorldKey) {
                chatLogs[i].ShutdownSlot();
            }
        }
    }

    void ClearAll() noexcept {
        ShutdownAllVirtualLists();
        ShutdownAllChatLogs();
        owner = nullptr;
        rendererKey = nullptr;
    }
};

ScriptUiBridgeSidecar g_scriptUiSidecars[kMaxScriptUiBridgeApps]{};

[[nodiscard]] ScriptUiBridgeSidecar* FindScriptUiSidecar(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxScriptUiBridgeApps; ++i) {
        if (g_scriptUiSidecars[i].owner == owner) {
            return &g_scriptUiSidecars[i];
        }
    }
    return nullptr;
}

[[nodiscard]] ScriptUiBridgeSidecar* EnsureScriptUiSidecar(Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return nullptr;
    }
    if (ScriptUiBridgeSidecar* existing = FindScriptUiSidecar(owner)) {
        existing->rendererKey = &owner->renderer;
        return existing;
    }
    for (size_t i = 0u; i < kMaxScriptUiBridgeApps; ++i) {
        if (g_scriptUiSidecars[i].owner == nullptr) {
            g_scriptUiSidecars[i].ClearAll();
            g_scriptUiSidecars[i].owner = owner;
            g_scriptUiSidecars[i].rendererKey = &owner->renderer;
            return &g_scriptUiSidecars[i];
        }
    }
    return nullptr;
}

[[nodiscard]] ScriptVirtualListSlot* FindLiveScriptVList(ScriptUiBridgeSidecar* sidecar, uint64_t worldKey,
                                                         StringView listId) noexcept {
    if (sidecar == nullptr || listId.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0u; i < sidecar->vlists.Size(); ++i) {
        ScriptVirtualListSlot& slot = sidecar->vlists[i];
        if (slot.active && slot.worldKey == worldKey && slot.listId.Equals(listId)) {
            return &slot;
        }
    }
    return nullptr;
}

[[nodiscard]] const ScriptVirtualListSlot* FindLiveScriptVListConst(const ScriptUiBridgeSidecar* sidecar,
                                                                    uint64_t worldKey, StringView listId) noexcept {
    if (sidecar == nullptr || listId.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0u; i < sidecar->vlists.Size(); ++i) {
        const ScriptVirtualListSlot& slot = sidecar->vlists[i];
        if (slot.active && slot.worldKey == worldKey && slot.listId.Equals(listId)) {
            return &slot;
        }
    }
    return nullptr;
}

[[nodiscard]] ScriptChatLogSlot* FindLiveScriptChatLog(ScriptUiBridgeSidecar* sidecar, uint64_t worldKey,
                                                       StringView chatId) noexcept {
    if (sidecar == nullptr || chatId.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        ScriptChatLogSlot& slot = sidecar->chatLogs[i];
        if (slot.active && slot.worldKey == worldKey && slot.chatId.Equals(chatId)) {
            return &slot;
        }
    }
    return nullptr;
}

[[nodiscard]] const ScriptChatLogSlot* FindLiveScriptChatLogConst(const ScriptUiBridgeSidecar* sidecar,
                                                                  uint64_t worldKey, StringView chatId) noexcept {
    if (sidecar == nullptr || chatId.IsEmpty()) {
        return nullptr;
    }
    for (size_t i = 0u; i < sidecar->chatLogs.Size(); ++i) {
        const ScriptChatLogSlot& slot = sidecar->chatLogs[i];
        if (slot.active && slot.worldKey == worldKey && slot.chatId.Equals(chatId)) {
            return &slot;
        }
    }
    return nullptr;
}

[[nodiscard]] bool IsValidUiIdentifier(StringView id) noexcept {
    if (id.IsEmpty() || id.Size() > 63u || id.Data() == nullptr || id.ContainsEmbeddedNul()) {
        return false;
    }
    const char first = id.Data()[0];
    const bool firstOk = (first >= 'a' && first <= 'z') || (first >= 'A' && first <= 'Z') ||
                         (first >= '0' && first <= '9') || first == '_';
    if (!firstOk) {
        return false;
    }
    for (size_t i = 0u; i < id.Size(); ++i) {
        const char c = id.Data()[i];
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
                        c == '.' || c == '_' || c == '-';
        if (!ok) {
            return false;
        }
        if (c == '.' && i + 1u < id.Size() && id.Data()[i + 1u] == '.') {
            return false;
        }
    }
    return true;
}

// Strict ASCII decimal float parser: rejects NaN, Inf, hex floats, whitespace, and overflow deterministically.
[[nodiscard]] bool ParseFiniteFloatAscii(StringView s, float& outVal) noexcept {
    if (s.IsEmpty() || s.Size() >= 32u || s.Data() == nullptr) {
        return false;
    }
    size_t i = 0u;
    const char* p = s.Data();
    const size_t n = s.Size();
    if (p[i] == '+' || p[i] == '-') {
        ++i;
    }
    size_t intDigits = 0u;
    while (i < n && p[i] >= '0' && p[i] <= '9') {
        ++i;
        ++intDigits;
    }
    size_t fracDigits = 0u;
    if (i < n && p[i] == '.') {
        ++i;
        while (i < n && p[i] >= '0' && p[i] <= '9') {
            ++i;
            ++fracDigits;
        }
    }
    if (intDigits == 0u && fracDigits == 0u) {
        return false;
    }
    if (i < n && (p[i] == 'e' || p[i] == 'E')) {
        ++i;
        if (i < n && (p[i] == '+' || p[i] == '-')) {
            ++i;
        }
        size_t expDigits = 0u;
        while (i < n && p[i] >= '0' && p[i] <= '9') {
            ++i;
            ++expDigits;
        }
        if (expDigits == 0u) {
            return false;
        }
    }
    if (i != n) {
        return false;
    }
    char buf[32]{};
    memcpy(buf, p, n);
    buf[n] = '\0';
    char* endPtr = nullptr;
    const double parsed = strtod(buf, &endPtr);
    if (endPtr != buf + n || !isfinite(parsed) || fabs(parsed) > static_cast<double>(FLT_MAX)) {
        return false;
    }
    const float fval = static_cast<float>(parsed);
    if (!isfinite(fval)) {
        return false;
    }
    outVal = fval;
    return true;
}

[[nodiscard]] bool ParsePositiveFloatAscii(StringView s, float& outVal, float maxVal = 86400.0f) noexcept {
    float parsed = 0.0f;
    if (!ParseFiniteFloatAscii(s, parsed) || parsed <= 0.0f || parsed > maxVal) {
        return false;
    }
    outVal = parsed;
    return true;
}

[[nodiscard]] bool ParseNonNegativeFloatAscii(StringView s, float maxVal, float& outVal) noexcept {
    float parsed = 0.0f;
    if (!ParseFiniteFloatAscii(s, parsed) || parsed < 0.0f || parsed > maxVal) {
        return false;
    }
    outVal = parsed;
    return true;
}

[[nodiscard]] bool ParseUint32Ascii(StringView s, uint32_t& outVal) noexcept {
    if (s.IsEmpty() || s.Size() > 10u || s.Data() == nullptr) {
        return false;
    }
    uint64_t acc = 0u;
    for (size_t i = 0u; i < s.Size(); ++i) {
        const char c = s.Data()[i];
        if (c < '0' || c > '9') {
            return false;
        }
        acc = acc * 10u + static_cast<uint64_t>(c - '0');
        if (acc > UINT32_MAX) {
            return false;
        }
    }
    outVal = static_cast<uint32_t>(acc);
    return true;
}

[[nodiscard]] bool ParseUint32MaskAscii(StringView s, uint32_t& outVal) noexcept {
    if (s.IsEmpty() || s.Data() == nullptr) {
        return false;
    }
    if (s.Size() > 2u && s.Data()[0] == '0' && (s.Data()[1] == 'x' || s.Data()[1] == 'X')) {
        if (s.Size() > 10u) {
            return false;
        }
        uint64_t acc = 0u;
        for (size_t i = 2u; i < s.Size(); ++i) {
            const char c = s.Data()[i];
            uint32_t digit = 0u;
            if (c >= '0' && c <= '9') {
                digit = static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                digit = 10u + static_cast<uint32_t>(c - 'a');
            } else if (c >= 'A' && c <= 'F') {
                digit = 10u + static_cast<uint32_t>(c - 'A');
            } else {
                return false;
            }
            acc = (acc << 4u) | static_cast<uint64_t>(digit);
            if (acc > UINT32_MAX) {
                return false;
            }
        }
        outVal = static_cast<uint32_t>(acc);
        return true;
    }
    return ParseUint32Ascii(s, outVal);
}

[[nodiscard]] bool ParseUint64Ascii(StringView s, uint64_t& outVal) noexcept {
    if (s.IsEmpty() || s.Size() > 20u || s.Data() == nullptr) {
        return false;
    }
    uint64_t acc = 0u;
    for (size_t i = 0u; i < s.Size(); ++i) {
        const char c = s.Data()[i];
        if (c < '0' || c > '9') {
            return false;
        }
        const uint64_t digit = static_cast<uint64_t>(c - '0');
        if (acc > (UINT64_MAX - digit) / 10u) {
            return false;
        }
        acc = acc * 10u + digit;
    }
    outVal = acc;
    return true;
}

[[nodiscard]] bool ParseInt32Ascii(StringView s, int32_t& outVal) noexcept {
    if (s.IsEmpty() || s.Size() > 11u || s.Data() == nullptr) {
        return false;
    }
    size_t i = 0u;
    bool neg = false;
    if (s.Data()[0] == '-') {
        neg = true;
        i = 1u;
    }
    if (i >= s.Size()) {
        return false;
    }
    uint64_t acc = 0u;
    const uint64_t limit = neg ? (static_cast<uint64_t>(INT32_MAX) + 1u) : static_cast<uint64_t>(INT32_MAX);
    for (; i < s.Size(); ++i) {
        const char c = s.Data()[i];
        if (c < '0' || c > '9') {
            return false;
        }
        acc = acc * 10u + static_cast<uint64_t>(c - '0');
        if (acc > limit) {
            return false;
        }
    }
    if (neg) {
        if (acc == static_cast<uint64_t>(INT32_MAX) + 1u) {
            outVal = INT32_MIN;
        } else {
            outVal = -static_cast<int32_t>(acc);
        }
    } else {
        outVal = static_cast<int32_t>(acc);
    }
    return true;
}

[[nodiscard]] bool ParseToastPriorityField(StringView s, ui::UiToastPriority& outPriority) noexcept {
    if (s.IsEmpty() || s == StringView("normal") || s == StringView("1")) {
        outPriority = ui::UiToastPriority::Normal;
        return true;
    }
    if (s == StringView("low") || s == StringView("0")) {
        outPriority = ui::UiToastPriority::Low;
        return true;
    }
    if (s == StringView("high") || s == StringView("2")) {
        outPriority = ui::UiToastPriority::High;
        return true;
    }
    if (s == StringView("critical") || s == StringView("3")) {
        outPriority = ui::UiToastPriority::Critical;
        return true;
    }
    return false;
}

[[nodiscard]] size_t SplitPipeFields(StringView payload, StringView* outParts, size_t maxParts) noexcept {
    if (maxParts == 0u) {
        return 0u;
    }
    size_t count = 0u;
    size_t start = 0u;
    for (size_t i = 0u; i <= payload.Size(); ++i) {
        if (i == payload.Size() || payload.Data()[i] == '|') {
            if (count < maxParts) {
                outParts[count++] = StringView(payload.Data() + start, i - start);
            } else {
                return maxParts + 1u;
            }
            start = i + 1u;
        }
    }
    return count;
}

// Payload: "title|message" or "title|message|durationSec" or "title|message|durationSec|priority|dedupeKey".
[[nodiscard]] bool ParseStagedToastEnqueue(StringView payload, ui::UiToastDesc& outDesc) noexcept {
    outDesc = ui::UiToastDesc{};
    if (payload.IsEmpty() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[5]{};
    const size_t n = SplitPipeFields(payload, parts, 5u);
    if (n < 2u || n > 5u) {
        return false;
    }
    if (parts[0].Size() >= 64u || parts[1].IsEmpty() || parts[1].Size() >= 256u) {
        return false;
    }
    outDesc.title = parts[0];
    outDesc.message = parts[1];
    outDesc.durationSeconds = 3.0f;
    outDesc.priority = ui::UiToastPriority::Normal;
    if (n >= 3u && !parts[2].IsEmpty()) {
        if (!ParsePositiveFloatAscii(parts[2], outDesc.durationSeconds)) {
            return false;
        }
    }
    if (n >= 4u && !parts[3].IsEmpty()) {
        if (!ParseToastPriorityField(parts[3], outDesc.priority)) {
            return false;
        }
    }
    if (n >= 5u) {
        if (parts[4].Size() >= 64u) {
            return false;
        }
        outDesc.dedupeKey = parts[4];
    }
    return true;
}

// Payload: "windowId|groupId|tabId".
[[nodiscard]] bool ParseStagedTabSelect(StringView payload, StringView& outWinId, StringView& outGroupId,
                                        StringView& outTabId) noexcept {
    if (payload.IsEmpty() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    const size_t n = SplitPipeFields(payload, parts, 3u);
    if (n != 3u || parts[0].IsEmpty() || parts[0].Size() >= 64u || parts[1].IsEmpty() || parts[1].Size() >= 64u ||
        parts[2].IsEmpty() || parts[2].Size() >= 64u) {
        return false;
    }
    outWinId = parts[0];
    outGroupId = parts[1];
    outTabId = parts[2];
    return true;
}

struct ParsedConfirmPush {
    StringView id{};
    StringView title{};
    StringView body{};
    StringView confirmLabel{};
    StringView cancelLabel{};
    float armDelayMs = 0.0f;
    uint64_t requestTag = 0u;
};

// Payload formats:
//   "id|title|body"
//   "id|title|body|armDelayMs"
//   "id|title|body|confirmLabel|cancelLabel"
//   "id|title|body|confirmLabel|cancelLabel|armDelayMs"
//   "id|title|body|confirmLabel|cancelLabel|armDelayMs|requestTag"
[[nodiscard]] bool ParseStagedConfirmPush(StringView payload, ParsedConfirmPush& out) noexcept {
    out = ParsedConfirmPush{};
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[7]{};
    const size_t n = SplitPipeFields(payload, parts, 7u);
    if (n < 3u || n > 7u) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0]) || parts[1].IsEmpty() || parts[1].Size() >= 64u || parts[2].IsEmpty() ||
        parts[2].Size() >= 160u) {
        return false;
    }
    out.id = parts[0];
    out.title = parts[1];
    out.body = parts[2];
    out.confirmLabel = StringView("Confirm");
    out.cancelLabel = StringView("Cancel");
    out.armDelayMs = 0.0f;
    if (n == 4u) {
        if (!parts[3].IsEmpty() && !ParseNonNegativeFloatAscii(parts[3], kMaxConfirmArmDelayMs, out.armDelayMs)) {
            return false;
        }
    } else if (n >= 5u) {
        if (!parts[3].IsEmpty()) {
            if (parts[3].Size() >= 48u) {
                return false;
            }
            out.confirmLabel = parts[3];
        }
        if (!parts[4].IsEmpty()) {
            if (parts[4].Size() >= 48u) {
                return false;
            }
            out.cancelLabel = parts[4];
        }
        if (n >= 6u && !parts[5].IsEmpty()) {
            if (!ParseNonNegativeFloatAscii(parts[5], kMaxConfirmArmDelayMs, out.armDelayMs)) {
                return false;
            }
        }
        if (n == 7u && !parts[6].IsEmpty()) {
            if (!ParseUint64Ascii(parts[6], out.requestTag) || out.requestTag == 0u) {
                return false;
            }
        }
    }
    if (out.requestTag == 0u) {
        const uint64_t h = Hash64(out.id.Data(), out.id.Size(), UINT64_C(0x5549434F4E464952));
        out.requestTag = h != 0u ? h : 1u;
    }
    return true;
}

[[nodiscard]] bool AppendRawText(char* dst, size_t cap, size_t& len, StringView text) noexcept {
    if (len + text.Size() >= cap) {
        return false;
    }
    if (text.Size() > 0u && text.Data() != nullptr) {
        memcpy(dst + len, text.Data(), text.Size());
        len += text.Size();
    }
    dst[len] = '\0';
    return true;
}

[[nodiscard]] bool AppendXmlEscaped(char* dst, size_t cap, size_t& len, StringView text) noexcept {
    for (size_t i = 0u; i < text.Size(); ++i) {
        const char c = text.Data()[i];
        StringView rep{};
        switch (c) {
            case '&': rep = StringView("&amp;"); break;
            case '<': rep = StringView("&lt;"); break;
            case '>': rep = StringView("&gt;"); break;
            case '"': rep = StringView("&quot;"); break;
            case '\'': rep = StringView("&#39;"); break;
            default:
                if (!AppendRawText(dst, cap, len, StringView(&c, 1u))) {
                    return false;
                }
                continue;
        }
        if (!AppendRawText(dst, cap, len, rep)) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool BuildConfirmDialogRml(const ParsedConfirmPush& parsed, uint32_t viewportW, uint32_t viewportH,
                                         char* outBuf, size_t outCap, size_t& outLen) noexcept {
    outLen = 0u;
    if (outBuf == nullptr || outCap < 512u) {
        return false;
    }
    const uint32_t w = viewportW >= 320u ? viewportW : 640u;
    const uint32_t h = viewportH >= 240u ? viewportH : 384u;
    const uint32_t boxW = w >= 400u ? 360u : (w - 40u);
    const uint32_t boxH = h >= 240u ? 190u : (h - 40u);
    const uint32_t boxX = (w - boxW) / 2u;
    const uint32_t boxY = (h - boxH) / 2u;

    char headBuf[320]{};
    const int headLen = snprintf(
        headBuf, sizeof(headBuf),
        "<rml><head><title>Confirm</title></head>"
        "<body style=\"position:absolute;left:0px;top:0px;width:%upx;height:%upx;\">"
        "<div id=\"confirm_box\" style=\"position:absolute;left:%upx;top:%upx;width:%upx;height:%upx;\">"
        "<div id=\"confirm_title\" style=\"display:block;height:28px;\">",
        static_cast<unsigned>(w), static_cast<unsigned>(h), static_cast<unsigned>(boxX), static_cast<unsigned>(boxY),
        static_cast<unsigned>(boxW), static_cast<unsigned>(boxH));
    if (headLen <= 0 || static_cast<size_t>(headLen) >= sizeof(headBuf)) {
        return false;
    }
    if (!AppendRawText(outBuf, outCap, outLen, StringView(headBuf, static_cast<size_t>(headLen))) ||
        !AppendXmlEscaped(outBuf, outCap, outLen, parsed.title) ||
        !AppendRawText(outBuf, outCap, outLen,
                       StringView("</div><div id=\"confirm_body\" style=\"display:block;height:56px;\">")) ||
        !AppendXmlEscaped(outBuf, outCap, outLen, parsed.body) ||
        !AppendRawText(
            outBuf, outCap, outLen,
            StringView("</div><button id=\"btn_confirm\" style=\"display:block;width:140px;height:36px;\">")) ||
        !AppendXmlEscaped(outBuf, outCap, outLen, parsed.confirmLabel) ||
        !AppendRawText(
            outBuf, outCap, outLen,
            StringView("</button><button id=\"btn_cancel\" style=\"display:block;width:140px;height:36px;\">")) ||
        !AppendXmlEscaped(outBuf, outCap, outLen, parsed.cancelLabel) ||
        !AppendRawText(outBuf, outCap, outLen, StringView("</button></div></body></rml>"))) {
        return false;
    }
    return true;
}

struct ParsedVListCreate {
    StringView listId{};
    float viewportHeightPx = 0.0f;
    float itemStridePx = 0.0f;
    uint32_t totalItemCount = 0u;
    uint32_t overscanRows = 2u;
    uint32_t maxPoolRows = 32u;
};

// Payload: "listId|viewportHeightPx|itemStridePx|totalItemCount[|overscanRows[|maxPoolRows]]".
[[nodiscard]] ErrorCode ParseStagedVListCreate(StringView payload, ParsedVListCreate& out) noexcept {
    out = ParsedVListCreate{};
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return ErrorCode::InvalidArgument;
    }
    StringView parts[6]{};
    const size_t n = SplitPipeFields(payload, parts, 6u);
    if (n < 4u || n > 6u) {
        return ErrorCode::InvalidArgument;
    }
    if (!IsValidUiIdentifier(parts[0]) || parts[0] == StringView(kRuntimeUiCommandModel) ||
        parts[0] == StringView("theme")) {
        return ErrorCode::InvalidArgument;
    }
    if (!ParsePositiveFloatAscii(parts[1], out.viewportHeightPx, kMaxVirtualListMetricPx) ||
        !ParsePositiveFloatAscii(parts[2], out.itemStridePx, kMaxVirtualListMetricPx)) {
        return ErrorCode::InvalidArgument;
    }
    if (!ParseUint32Ascii(parts[3], out.totalItemCount)) {
        return ErrorCode::InvalidArgument;
    }
    if (out.totalItemCount > static_cast<uint32_t>(INT32_MAX)) {
        return ErrorCode::OutOfCapacity;
    }
    out.overscanRows = 2u;
    if (n >= 5u && !parts[4].IsEmpty()) {
        if (!ParseUint32Ascii(parts[4], out.overscanRows)) {
            return ErrorCode::InvalidArgument;
        }
        if (out.overscanRows > ui::UiVirtualizedListController::kMaxOverscanRows) {
            return ErrorCode::OutOfCapacity;
        }
    }
    out.maxPoolRows = 32u;
    if (n == 6u && !parts[5].IsEmpty()) {
        if (!ParseUint32Ascii(parts[5], out.maxPoolRows)) {
            return ErrorCode::InvalidArgument;
        }
        if (out.maxPoolRows > ui::UiVirtualizedListController::kMaxBoundPoolRows) {
            return ErrorCode::OutOfCapacity;
        }
    }
    if (out.maxPoolRows == 0u) {
        const double visRows =
            ceil(static_cast<double>(out.viewportHeightPx) / static_cast<double>(out.itemStridePx)) + 1.0;
        const uint64_t desired = static_cast<uint64_t>(visRows) + static_cast<uint64_t>(out.overscanRows) * 2u;
        out.maxPoolRows =
            desired == 0u ? 1u
                          : (desired > ui::UiVirtualizedListController::kMaxBoundPoolRows
                                 ? ui::UiVirtualizedListController::kMaxBoundPoolRows
                                 : static_cast<uint32_t>(desired));
    }
    out.listId = parts[0];
    return ErrorCode::Ok;
}

// Payload: "listId|newTotalItemCount".
[[nodiscard]] ErrorCode ParseStagedVListSetCount(StringView payload, StringView& outListId,
                                                 uint32_t& outTotalCount) noexcept {
    outListId = StringView();
    outTotalCount = 0u;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return ErrorCode::InvalidArgument;
    }
    StringView parts[2]{};
    if (SplitPipeFields(payload, parts, 2u) != 2u || !IsValidUiIdentifier(parts[0])) {
        return ErrorCode::InvalidArgument;
    }
    if (!ParseUint32Ascii(parts[1], outTotalCount)) {
        return ErrorCode::InvalidArgument;
    }
    if (outTotalCount > static_cast<uint32_t>(INT32_MAX)) {
        return ErrorCode::OutOfCapacity;
    }
    outListId = parts[0];
    return ErrorCode::Ok;
}

// Payload: "listId|scrollOffsetPx" or "listId|deltaPx|by" or "listId|scrollOffsetPx|abs".
[[nodiscard]] bool ParseStagedVListScroll(StringView payload, StringView& outListId, float& outValue,
                                          bool& outRelative) noexcept {
    outListId = StringView();
    outValue = 0.0f;
    outRelative = false;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    const size_t n = SplitPipeFields(payload, parts, 3u);
    if (n != 2u && n != 3u) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0]) || !ParseFiniteFloatAscii(parts[1], outValue)) {
        return false;
    }
    if (n == 3u) {
        if (parts[2] == StringView("by")) {
            outRelative = true;
        } else if (parts[2] == StringView("abs") || parts[2].IsEmpty()) {
            outRelative = false;
        } else {
            return false;
        }
    }
    outListId = parts[0];
    return true;
}

// Payload: "listId|itemIndex" or "listId|itemIndex|align" (nearest|top|center|bottom|0..3).
[[nodiscard]] bool ParseStagedVListScrollTo(StringView payload, StringView& outListId, uint32_t& outIndex,
                                            ui::UiVirtualListScrollAlign& outAlign) noexcept {
    outListId = StringView();
    outIndex = 0u;
    outAlign = ui::UiVirtualListScrollAlign::Nearest;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    const size_t n = SplitPipeFields(payload, parts, 3u);
    if (n != 2u && n != 3u) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0]) || !ParseUint32Ascii(parts[1], outIndex)) {
        return false;
    }
    if (n == 3u && !parts[2].IsEmpty()) {
        if (parts[2] == StringView("nearest") || parts[2] == StringView("0")) {
            outAlign = ui::UiVirtualListScrollAlign::Nearest;
        } else if (parts[2] == StringView("top") || parts[2] == StringView("1")) {
            outAlign = ui::UiVirtualListScrollAlign::Top;
        } else if (parts[2] == StringView("center") || parts[2] == StringView("2")) {
            outAlign = ui::UiVirtualListScrollAlign::Center;
        } else if (parts[2] == StringView("bottom") || parts[2] == StringView("3")) {
            outAlign = ui::UiVirtualListScrollAlign::Bottom;
        } else {
            return false;
        }
    }
    outListId = parts[0];
    return true;
}

// Payload: "listId|itemIndex" or "listId|itemIndex|stableKey" (itemIndex == -1 / "none" / "clear" clears selection).
[[nodiscard]] bool ParseStagedVListSelect(StringView payload, StringView& outListId, int32_t& outIndex,
                                          uint64_t& outStableKey) noexcept {
    outListId = StringView();
    outIndex = -1;
    outStableKey = 0u;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    const size_t n = SplitPipeFields(payload, parts, 3u);
    if (n != 2u && n != 3u) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0])) {
        return false;
    }
    if (parts[1] == StringView("none") || parts[1] == StringView("clear")) {
        outIndex = -1;
    } else {
        if (!ParseInt32Ascii(parts[1], outIndex) || outIndex < -1) {
            return false;
        }
    }
    if (n == 3u && !parts[2].IsEmpty()) {
        if (!ParseUint64Ascii(parts[2], outStableKey)) {
            return false;
        }
    }
    outListId = parts[0];
    return true;
}

// Splits payload on the first `prefixPipes` '|' delimiters, returning prefixPipes + 1 views
// where the final view holds the remaining text verbatim (allowing '|' inside chat/rich text).
[[nodiscard]] bool SplitPrefixPipeFields(StringView payload, size_t prefixPipes, StringView* outParts) noexcept {
    if (payload.Data() == nullptr || outParts == nullptr) {
        return false;
    }
    size_t start = 0u;
    for (size_t p = 0u; p < prefixPipes; ++p) {
        size_t found = payload.Size();
        for (size_t i = start; i < payload.Size(); ++i) {
            if (payload.Data()[i] == '|') {
                found = i;
                break;
            }
        }
        if (found == payload.Size()) {
            return false;
        }
        outParts[p] = StringView(payload.Data() + start, found - start);
        start = found + 1u;
    }
    outParts[prefixPipes] = StringView(payload.Data() + start, payload.Size() - start);
    return true;
}

struct ParsedChatCreate {
    StringView chatId{};
    uint32_t maxMessages = 256u;
    float viewportHeightPx = 240.0f;
    float rowStridePx = 24.0f;
    uint32_t maxPoolRows = 32u;
    uint32_t maxInputHistory = 32u;
    uint32_t initialChannelMask = 0xFFFFFFFFu;
    uint32_t overscanRows = 2u;
};

// Payload: "chatId|maxMessages|viewportHeightPx|rowStridePx[|maxPoolRows[|maxInputHistory[|initialChannelMask[|overscanRows]]]]".
[[nodiscard]] ErrorCode ParseStagedChatCreate(StringView payload, ParsedChatCreate& out) noexcept {
    out = ParsedChatCreate{};
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return ErrorCode::InvalidArgument;
    }
    StringView parts[8]{};
    const size_t n = SplitPipeFields(payload, parts, 8u);
    if (n < 4u || n > 8u) {
        return ErrorCode::InvalidArgument;
    }
    if (!IsValidUiIdentifier(parts[0]) || parts[0] == StringView(kRuntimeUiCommandModel) ||
        parts[0] == StringView("theme")) {
        return ErrorCode::InvalidArgument;
    }
    if (!ParseUint32Ascii(parts[1], out.maxMessages) || out.maxMessages == 0u) {
        return ErrorCode::InvalidArgument;
    }
    if (out.maxMessages > ui::UiChatLogController::kMaxMessagesHardLimit) {
        return ErrorCode::OutOfCapacity;
    }
    if (!ParsePositiveFloatAscii(parts[2], out.viewportHeightPx, kMaxVirtualListMetricPx) ||
        !ParsePositiveFloatAscii(parts[3], out.rowStridePx, kMaxVirtualListMetricPx)) {
        return ErrorCode::InvalidArgument;
    }
    out.maxPoolRows = 32u;
    if (n >= 5u && !parts[4].IsEmpty()) {
        if (!ParseUint32Ascii(parts[4], out.maxPoolRows)) {
            return ErrorCode::InvalidArgument;
        }
        if (out.maxPoolRows > ui::UiVirtualizedListController::kMaxBoundPoolRows) {
            return ErrorCode::OutOfCapacity;
        }
    }
    out.maxInputHistory = 32u;
    if (n >= 6u && !parts[5].IsEmpty()) {
        if (!ParseUint32Ascii(parts[5], out.maxInputHistory)) {
            return ErrorCode::InvalidArgument;
        }
        if (out.maxInputHistory > ui::UiChatLogController::kMaxInputHistoryHardLimit) {
            return ErrorCode::OutOfCapacity;
        }
    }
    out.initialChannelMask = 0xFFFFFFFFu;
    if (n >= 7u && !parts[6].IsEmpty()) {
        if (!ParseUint32MaskAscii(parts[6], out.initialChannelMask)) {
            return ErrorCode::InvalidArgument;
        }
    }
    out.overscanRows = 2u;
    if (n == 8u && !parts[7].IsEmpty()) {
        if (!ParseUint32Ascii(parts[7], out.overscanRows)) {
            return ErrorCode::InvalidArgument;
        }
        if (out.overscanRows > ui::UiVirtualizedListController::kMaxOverscanRows) {
            return ErrorCode::OutOfCapacity;
        }
    }
    if (out.maxPoolRows == 0u) {
        const double visRows =
            ceil(static_cast<double>(out.viewportHeightPx) / static_cast<double>(out.rowStridePx)) + 1.0;
        const uint64_t desired = static_cast<uint64_t>(visRows) + static_cast<uint64_t>(out.overscanRows) * 2u;
        out.maxPoolRows =
            desired == 0u ? 1u
                          : (desired > ui::UiVirtualizedListController::kMaxBoundPoolRows
                                 ? ui::UiVirtualizedListController::kMaxBoundPoolRows
                                 : static_cast<uint32_t>(desired));
    }
    out.chatId = parts[0];
    return ErrorCode::Ok;
}

struct ParsedChatPush {
    StringView chatId{};
    uint32_t channelBit = 0u;
    StringView sender{};
    StringView rawText{};
};

// Payload: "chatId|channelBit|sender|rawText" (remainder after 3rd '|' preserved verbatim).
[[nodiscard]] bool ParseStagedChatPush(StringView payload, ParsedChatPush& out) noexcept {
    out = ParsedChatPush{};
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[4]{};
    if (!SplitPrefixPipeFields(payload, 3u, parts)) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0]) || !ParseUint32MaskAscii(parts[1], out.channelBit) || out.channelBit == 0u ||
        parts[2].Size() >= 64u || parts[3].Size() >= 256u) {
        return false;
    }
    out.chatId = parts[0];
    out.sender = parts[2];
    out.rawText = parts[3];
    return true;
}

// Payload: "chatId|channelMask".
[[nodiscard]] bool ParseStagedChatFilter(StringView payload, StringView& outChatId, uint32_t& outMask) noexcept {
    outChatId = StringView();
    outMask = 0u;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[2]{};
    if (SplitPipeFields(payload, parts, 2u) != 2u || !IsValidUiIdentifier(parts[0]) ||
        !ParseUint32MaskAscii(parts[1], outMask)) {
        return false;
    }
    outChatId = parts[0];
    return true;
}

enum class StagedChatScrollMode : uint8_t {
    Absolute = 0u,
    Relative = 1u,
    PinBottom = 2u,
};

// Payload: "chatId|bottom", "chatId|pin", "chatId|offsetPx[|abs]", or "chatId|deltaPx|by".
[[nodiscard]] bool ParseStagedChatScroll(StringView payload, StringView& outChatId, float& outValue,
                                         StagedChatScrollMode& outMode) noexcept {
    outChatId = StringView();
    outValue = 0.0f;
    outMode = StagedChatScrollMode::Absolute;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    const size_t n = SplitPipeFields(payload, parts, 3u);
    if (n != 2u && n != 3u) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0])) {
        return false;
    }
    if (n == 2u && (parts[1] == StringView("bottom") || parts[1] == StringView("pin"))) {
        outChatId = parts[0];
        outMode = StagedChatScrollMode::PinBottom;
        return true;
    }
    if (!ParseFiniteFloatAscii(parts[1], outValue)) {
        return false;
    }
    if (n == 3u) {
        if (parts[2] == StringView("by")) {
            outMode = StagedChatScrollMode::Relative;
        } else if (parts[2] == StringView("abs") || parts[2].IsEmpty()) {
            outMode = StagedChatScrollMode::Absolute;
        } else {
            return false;
        }
    }
    outChatId = parts[0];
    return true;
}

// Payload: "chatId|utf8Text" (remainder after 1st '|' preserved verbatim).
[[nodiscard]] bool ParseStagedChatHistoryPush(StringView payload, StringView& outChatId,
                                              StringView& outText) noexcept {
    outChatId = StringView();
    outText = StringView();
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[2]{};
    if (!SplitPrefixPipeFields(payload, 1u, parts) || !IsValidUiIdentifier(parts[0]) || parts[1].Size() >= 256u) {
        return false;
    }
    outChatId = parts[0];
    outText = parts[1];
    return true;
}

enum class StagedChatClearScope : uint8_t {
    Messages = 0u,
    History = 1u,
    All = 2u,
};

// Payload: "chatId" or "chatId|messages|history|all".
[[nodiscard]] bool ParseStagedChatClear(StringView payload, StringView& outChatId,
                                        StagedChatClearScope& outScope) noexcept {
    outChatId = StringView();
    outScope = StagedChatClearScope::Messages;
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[2]{};
    const size_t n = SplitPipeFields(payload, parts, 2u);
    if ((n != 1u && n != 2u) || !IsValidUiIdentifier(parts[0])) {
        return false;
    }
    if (n == 2u && !parts[1].IsEmpty()) {
        if (parts[1] == StringView("messages")) {
            outScope = StagedChatClearScope::Messages;
        } else if (parts[1] == StringView("history")) {
            outScope = StagedChatClearScope::History;
        } else if (parts[1] == StringView("all")) {
            outScope = StagedChatClearScope::All;
        } else {
            return false;
        }
    }
    outChatId = parts[0];
    return true;
}

// Payload: "windowId|elementId|markupUtf8" (remainder after 2nd '|' preserved verbatim).
[[nodiscard]] bool ParseStagedRichTextSet(StringView payload, StringView& outWindowId, StringView& outElementId,
                                          StringView& outMarkupUtf8) noexcept {
    outWindowId = StringView();
    outElementId = StringView();
    outMarkupUtf8 = StringView();
    if (payload.IsEmpty() || payload.ContainsEmbeddedNul() || !payload.CheckUtf8().IsValid()) {
        return false;
    }
    StringView parts[3]{};
    if (!SplitPrefixPipeFields(payload, 2u, parts)) {
        return false;
    }
    if (!IsValidUiIdentifier(parts[0]) || !IsValidUiIdentifier(parts[1])) {
        return false;
    }
    outWindowId = parts[0];
    outElementId = parts[1];
    outMarkupUtf8 = parts[2];
    return true;
}

void SyncScriptChatLogDataModel(ui::UiWindowStack& stack, const ScriptChatLogSlot& slot) noexcept {
    if (!stack.IsInitialized() || !slot.active || !slot.controller.IsInitialized()) {
        return;
    }
    const StringView model = slot.chatId.View();
    const ui::UiChatLogStats st = slot.controller.GetStats();
    const ui::UiVirtualListRange r = slot.controller.GetVirtualListRange();
    const int32_t totalPushedClamped =
        st.totalPushed > static_cast<uint64_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(st.totalPushed);
    const int32_t evictedClamped =
        st.evictedCount > static_cast<uint64_t>(INT32_MAX) ? INT32_MAX : static_cast<int32_t>(st.evictedCount);

    (void)stack.SetModelInt32(model, StringView("stored_count"), static_cast<int32_t>(st.storedMessageCount));
    (void)stack.SetModelInt32(model, StringView("filtered_count"), static_cast<int32_t>(st.filteredMessageCount));
    (void)stack.SetModelInt32(model, StringView("unread_count"), static_cast<int32_t>(st.unreadCount));
    (void)stack.SetModelInt32(model, StringView("channel_mask"), static_cast<int32_t>(st.channelFilterMask));
    (void)stack.SetModelBool(model, StringView("pinned_to_bottom"), st.pinnedToBottom);
    (void)stack.SetModelInt32(model, StringView("total_pushed"), totalPushedClamped);
    (void)stack.SetModelInt32(model, StringView("evicted_count"), evictedClamped);
    (void)stack.SetModelInt32(model, StringView("history_count"), static_cast<int32_t>(st.inputHistoryCount));
    (void)stack.SetModelInt32(model, StringView("visible_start"), static_cast<int32_t>(r.visibleStart));
    (void)stack.SetModelInt32(model, StringView("visible_end"), static_cast<int32_t>(r.visibleEnd));
    (void)stack.SetModelInt32(model, StringView("active_slots"), static_cast<int32_t>(r.activeSlotCount));
    (void)stack.SetModelFloat32(model, StringView("scroll_offset_px"), r.scrollOffsetPx);
    (void)stack.SetModelFloat32(model, StringView("max_scroll_offset_px"), r.maxScrollOffsetPx);

    const Span<const ui::UiVirtualListRowBinding> pool = slot.controller.GetPoolBindings();
    char fieldBuf[64]{};
    for (size_t s = 0u; s < pool.Size(); ++s) {
        const ui::UiVirtualListRowBinding& b = pool[s];
        const ui::UiChatMessage* msg = b.active ? slot.controller.GetFilteredMessage(b.itemIndex) : nullptr;
        int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), b.active && msg != nullptr);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelInt32(model, StringView(fieldBuf, static_cast<size_t>(n)),
                                      (b.active && msg != nullptr) ? static_cast<int32_t>(b.itemIndex) : -1);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_sender", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelText(model, StringView(fieldBuf, static_cast<size_t>(n)),
                                     msg != nullptr ? msg->sender.View() : StringView());
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_text", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelText(model, StringView(fieldBuf, static_cast<size_t>(n)),
                                     msg != nullptr ? msg->rawText.View() : StringView());
        }
    }
}

void ClearScriptChatLogDataModel(ui::UiWindowStack& stack, const ScriptChatLogSlot& slot) noexcept {
    if (!stack.IsInitialized() || !slot.active) {
        return;
    }
    const StringView model = slot.chatId.View();
    (void)stack.SetModelInt32(model, StringView("stored_count"), 0);
    (void)stack.SetModelInt32(model, StringView("filtered_count"), 0);
    (void)stack.SetModelInt32(model, StringView("unread_count"), 0);
    (void)stack.SetModelInt32(model, StringView("channel_mask"), 0);
    (void)stack.SetModelBool(model, StringView("pinned_to_bottom"), true);
    (void)stack.SetModelInt32(model, StringView("total_pushed"), 0);
    (void)stack.SetModelInt32(model, StringView("evicted_count"), 0);
    (void)stack.SetModelInt32(model, StringView("history_count"), 0);
    (void)stack.SetModelInt32(model, StringView("visible_start"), 0);
    (void)stack.SetModelInt32(model, StringView("visible_end"), 0);
    (void)stack.SetModelInt32(model, StringView("active_slots"), 0);
    (void)stack.SetModelFloat32(model, StringView("scroll_offset_px"), 0.0f);
    (void)stack.SetModelFloat32(model, StringView("max_scroll_offset_px"), 0.0f);

    char fieldBuf[64]{};
    for (uint32_t s = 0u; s < slot.poolCapacity; ++s) {
        int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), false);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelInt32(model, StringView(fieldBuf, static_cast<size_t>(n)), -1);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_sender", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelText(model, StringView(fieldBuf, static_cast<size_t>(n)), StringView());
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_text", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelText(model, StringView(fieldBuf, static_cast<size_t>(n)), StringView());
        }
    }
}

void SyncScriptVirtualListDataModel(ui::UiWindowStack& stack, const ScriptVirtualListSlot& slot) noexcept {
    if (!stack.IsInitialized() || !slot.active || !slot.controller.IsInitialized()) {
        return;
    }
    const StringView model = slot.listId.View();
    const ui::UiVirtualListRange r = slot.controller.GetRange();
    const uint32_t visibleCount = r.visibleEnd >= r.visibleStart ? (r.visibleEnd - r.visibleStart) : 0u;
    (void)stack.SetModelInt32(model, StringView("total_count"), static_cast<int32_t>(r.totalItemCount));
    (void)stack.SetModelInt32(model, StringView("visible_start"), static_cast<int32_t>(r.visibleStart));
    (void)stack.SetModelInt32(model, StringView("visible_end"), static_cast<int32_t>(r.visibleEnd));
    (void)stack.SetModelInt32(model, StringView("visible_count"), static_cast<int32_t>(visibleCount));
    (void)stack.SetModelInt32(model, StringView("render_start"), static_cast<int32_t>(r.renderStart));
    (void)stack.SetModelInt32(model, StringView("render_end"), static_cast<int32_t>(r.renderEnd));
    (void)stack.SetModelInt32(model, StringView("active_slots"), static_cast<int32_t>(r.activeSlotCount));
    (void)stack.SetModelInt32(model, StringView("selected_index"), r.selectedItemIndex);
    (void)stack.SetModelFloat32(model, StringView("scroll_offset_px"), r.scrollOffsetPx);
    (void)stack.SetModelFloat32(model, StringView("max_scroll_offset_px"), r.maxScrollOffsetPx);
    (void)stack.SetModelFloat32(model, StringView("total_height_px"), r.totalHeightPx);
    (void)stack.SetModelFloat32(model, StringView("top_spacer_px"), r.topSpacerPx);
    (void)stack.SetModelFloat32(model, StringView("bottom_spacer_px"), r.bottomSpacerPx);

    const Span<const ui::UiVirtualListRowBinding> pool = slot.controller.GetPoolBindings();
    char fieldBuf[64]{};
    for (size_t s = 0u; s < pool.Size(); ++s) {
        const ui::UiVirtualListRowBinding& b = pool[s];
        int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), b.active);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelInt32(model, StringView(fieldBuf, static_cast<size_t>(n)),
                                      b.active ? static_cast<int32_t>(b.itemIndex) : -1);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_selected", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), b.active && b.selected);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_offset_px", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelFloat32(model, StringView(fieldBuf, static_cast<size_t>(n)),
                                        b.active ? b.offsetPx : 0.0f);
        }
    }
}

void ClearScriptVirtualListDataModel(ui::UiWindowStack& stack, const ScriptVirtualListSlot& slot) noexcept {
    if (!stack.IsInitialized() || !slot.active) {
        return;
    }
    const StringView model = slot.listId.View();
    (void)stack.SetModelInt32(model, StringView("total_count"), 0);
    (void)stack.SetModelInt32(model, StringView("visible_start"), 0);
    (void)stack.SetModelInt32(model, StringView("visible_end"), 0);
    (void)stack.SetModelInt32(model, StringView("visible_count"), 0);
    (void)stack.SetModelInt32(model, StringView("render_start"), 0);
    (void)stack.SetModelInt32(model, StringView("render_end"), 0);
    (void)stack.SetModelInt32(model, StringView("active_slots"), 0);
    (void)stack.SetModelInt32(model, StringView("selected_index"), -1);
    (void)stack.SetModelFloat32(model, StringView("scroll_offset_px"), 0.0f);
    (void)stack.SetModelFloat32(model, StringView("max_scroll_offset_px"), 0.0f);
    (void)stack.SetModelFloat32(model, StringView("total_height_px"), 0.0f);
    (void)stack.SetModelFloat32(model, StringView("top_spacer_px"), 0.0f);
    (void)stack.SetModelFloat32(model, StringView("bottom_spacer_px"), 0.0f);

    char fieldBuf[64]{};
    for (uint32_t s = 0u; s < slot.poolCapacity; ++s) {
        int n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_active", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), false);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_index", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelInt32(model, StringView(fieldBuf, static_cast<size_t>(n)), -1);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_selected", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelBool(model, StringView(fieldBuf, static_cast<size_t>(n)), false);
        }
        n = snprintf(fieldBuf, sizeof(fieldBuf), "slot_%u_offset_px", static_cast<unsigned>(s));
        if (n > 0) {
            (void)stack.SetModelFloat32(model, StringView(fieldBuf, static_cast<size_t>(n)), 0.0f);
        }
    }
}

ui::UiWindowDesc BuildWindowDescFromStagedOp(const StagedUiOp& op) noexcept {
    ui::UiWindowDesc desc{};
    desc.windowId = StringView(op.modelOrWinId);
    desc.mode = static_cast<ui::UiWindowMode>(static_cast<uint8_t>(op.layerMode));
    if (op.inlineRml) {
        desc.rmlContent = StringView(op.fieldOrRml);
    } else {
        desc.rmlPath = StringView(op.fieldOrRml);
    }
    desc.isInlineRml = op.inlineRml;
    if (op.textOrStyle[0] != '\0') {
        desc.stylePathOrContent = StringView(op.textOrStyle);
        desc.applyInitialStyle = true;
        desc.isInlineStyle = op.inlineStyle;
    }
    desc.defaultFocusElementId = StringView(op.focusId);
    desc.backdropElementId = StringView(op.backdropId);
    desc.handleBackAction = op.handleBack;
    desc.closeOnBackdropClick = op.closeOnBackdrop;
    return desc;
}

} // namespace

namespace internal {

void RegisterScriptUiBridgeHost(Runtime2DAppImpl* owner) noexcept {
    (void)EnsureScriptUiSidecar(owner);
}

void UnregisterScriptUiBridgeHost(Runtime2DAppImpl* owner) noexcept {
    ClearStagedUiTxMetaForOwner(owner);
    if (ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(owner)) {
        sidecar->ClearAll();
    }
}

void PruneStaleScriptUiVirtualLists(const Runtime2DAppImpl* owner) noexcept {
    if (owner == nullptr) {
        return;
    }
    if (ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(owner)) {
        sidecar->PruneWorldMismatch(owner->activeWorldKey);
    }
}

Runtime2DAppImpl* LookupScriptUiBridgeHostByRenderer(const Renderer2D* rendererKey) noexcept {
    if (rendererKey == nullptr) {
        return nullptr;
    }
    for (size_t i = 0u; i < kMaxScriptUiBridgeApps; ++i) {
        if (g_scriptUiSidecars[i].owner != nullptr && g_scriptUiSidecars[i].rendererKey == rendererKey) {
            return g_scriptUiSidecars[i].owner;
        }
    }
    return nullptr;
}

void QueryRuntimeUiStateFeedbackInternal(const Runtime2DAppImpl* owner, uint64_t worldKey, bool isResetCandidate,
                                         ScriptUiStateFeedback& outState) noexcept {
    outState = ScriptUiStateFeedback{};
    if (owner == nullptr || !owner->uiEnabled || !owner->uiWindowStack.IsInitialized()) {
        return;
    }
    const ui::UiThemeState themeSt = owner->uiWindowStack.GetThemeState();
    CopyUtf8(outState.activeThemeId, sizeof(outState.activeThemeId), themeSt.activeThemeId.View());
    outState.themeGeneration = themeSt.themeGeneration;
    outState.hasPendingThemeSwitch = themeSt.hasPendingSwitch;

    if (!isResetCandidate) {
        const ui::UiToastStats toastSt = owner->uiWindowStack.GetToastStats();
        outState.activeToastCount = toastSt.activeVisibleCount;
        outState.queuedToastCount = toastSt.queuedCount;

        const ui::UiConfirmDialogResult lastConfirm = owner->uiWindowStack.GetLastConfirmDialogResult();
        if (!lastConfirm.windowId.IsEmpty() || lastConfirm.requestTag != 0u) {
            outState.lastConfirmResult.hasResult = true;
            CopyUtf8(outState.lastConfirmResult.windowId, sizeof(outState.lastConfirmResult.windowId),
                     lastConfirm.windowId.View());
            outState.lastConfirmResult.requestTag = lastConfirm.requestTag;
            outState.lastConfirmResult.outcome =
                static_cast<ScriptUiConfirmOutcome>(static_cast<uint8_t>(lastConfirm.outcome));
            outState.lastConfirmResult.guardBlockedPrematureConfirm = lastConfirm.guardBlockedPrematureConfirm;
            outState.lastConfirmResult.blockedConfirmAttempts = lastConfirm.blockedConfirmAttempts;
            outState.lastConfirmResult.blockedRoutingAttempts = lastConfirm.blockedRoutingAttempts;
        }

        const uint32_t depth = owner->uiWindowStack.GetStackDepth();
        for (uint32_t i = depth; i > 0u; --i) {
            const StringView winId = owner->uiWindowStack.GetWindowIdAt(i - 1u);
            if (winId.IsEmpty()) {
                continue;
            }
            const Result<ui::UiConfirmDialogResult> cRes = owner->uiWindowStack.GetConfirmDialogResult(winId);
            if (cRes.IsOk() && cRes.Value().outcome == ui::UiConfirmOutcome::Pending) {
                outState.hasActiveConfirmDialog = true;
                outState.activeConfirmArmed = owner->uiWindowStack.IsConfirmDialogArmed(winId);
                break;
            }
        }
    }

    if (const ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(owner)) {
        uint32_t activeLists = 0u;
        for (size_t i = 0u; i < sidecar->vlists.Size(); ++i) {
            if (sidecar->vlists[i].active && sidecar->vlists[i].worldKey == worldKey) {
                ++activeLists;
            }
        }
        outState.activeVirtualListCount = activeLists;
    }
}

bool QueryRuntimeUiVirtualListRangeInternal(const Runtime2DAppImpl* owner, uint64_t worldKey, bool /*isResetCandidate*/,
                                            StringView listId, ScriptUiVirtualListRangeFeedback& outRange) noexcept {
    outRange = ScriptUiVirtualListRangeFeedback{};
    if (owner == nullptr || !owner->uiEnabled || !owner->uiWindowStack.IsInitialized() || listId.IsEmpty()) {
        return false;
    }
    const ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(owner);
    const ScriptVirtualListSlot* slot = FindLiveScriptVListConst(sidecar, worldKey, listId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return false;
    }
    const ui::UiVirtualListRange r = slot->controller.GetRange();
    const ui::UiVirtualListStats st = slot->controller.GetStats();
    CopyUtf8(outRange.listId, sizeof(outRange.listId), slot->listId.View());
    outRange.totalItemCount = r.totalItemCount;
    outRange.firstVisible = r.visibleStart;
    outRange.visibleCount = r.visibleEnd >= r.visibleStart ? (r.visibleEnd - r.visibleStart) : 0u;
    outRange.renderStart = r.renderStart;
    outRange.renderCount = r.renderEnd >= r.renderStart ? (r.renderEnd - r.renderStart) : 0u;
    outRange.activeSlotCount = r.activeSlotCount;
    outRange.poolCapacity = r.poolCapacity;
    outRange.selectedItemIndex = r.selectedItemIndex;
    outRange.selectedItemKey = r.selectedItemKey;
    outRange.scrollOffsetPx = r.scrollOffsetPx;
    outRange.maxScrollOffsetPx = r.maxScrollOffsetPx;
    outRange.peakActiveSlots = st.peakActiveSlots;
    outRange.scrollUpdates = st.scrollUpdates;
    outRange.revision = r.revision;
    return true;
}

} // namespace internal
#else
namespace internal {
void RegisterScriptUiBridgeHost(Runtime2DAppImpl*) noexcept {}
void UnregisterScriptUiBridgeHost(Runtime2DAppImpl*) noexcept {}
void PruneStaleScriptUiVirtualLists(const Runtime2DAppImpl*) noexcept {}
Runtime2DAppImpl* LookupScriptUiBridgeHostByRenderer(const Renderer2D*) noexcept { return nullptr; }
void QueryRuntimeUiStateFeedbackInternal(const Runtime2DAppImpl*, uint64_t, bool,
                                         ScriptUiStateFeedback& outState) noexcept {
    outState = ScriptUiStateFeedback{};
}
bool QueryRuntimeUiVirtualListRangeInternal(const Runtime2DAppImpl*, uint64_t, bool, StringView,
                                            ScriptUiVirtualListRangeFeedback& outRange) noexcept {
    outRange = ScriptUiVirtualListRangeFeedback{};
    return false;
}
} // namespace internal
#endif

void Runtime2DAppImpl::CancelStagedUiTransaction(StagedUiTransaction& tx) noexcept {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    if (StagedUiTxMeta* txMeta = FindStagedUiTxMeta(&tx)) {
        if (txMeta->hasThemeSwitch && uiEnabled && uiWindowStack.IsInitialized() && txMeta->stack == &uiWindowStack) {
            uiWindowStack.RollbackThemeSwitch();
        }
        ClearStagedUiTxMeta(&tx);
    }
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        for (size_t i = tx.entries.Size(); i > 0u; --i) {
            PreparedUiOpEntry& entry = tx.entries.Data()[i - 1u];
            if (entry.hasPreparedTicket) {
                (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                entry.hasPreparedTicket = false;
                entry.prepareTicket = ui::UiWindowPrepareTicket{};
            }
        }
    }
#endif
    tx.ClearState();
}

Result<void> Runtime2DAppImpl::PrepareStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                        WorldMetaState& targetMeta,
                                                        StagedUiTransaction& outTx) noexcept {
    CancelStagedUiTransaction(outTx);
    const Span<const StagedUiOp> ops = ctx.StagedUiOps();
    if (ops.IsEmpty()) {
        return Result<void>::Success();
    }
    if (!outTx.entries.GetAllocator().IsValid()) {
        outTx.entries = Array<PreparedUiOpEntry>(allocator);
    }
    if (outTx.entries.Capacity() < ops.Size() && !outTx.entries.Reserve(ops.Size())) {
        return Result<void>::Failure(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI transaction OOM", 19u));
    }

    auto failPrepare = [&](Error err) noexcept -> Result<void> {
        CancelStagedUiTransaction(outTx);
        return Result<void>::Failure(err);
    };

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    const ScriptStepInfo stepInfo = ctx.StepInfo();
    const bool isResetCandidate = (stepInfo.phase == ScriptCallPhase::ResetCandidate);
    const uint64_t targetWorldKey = stepInfo.worldKey != 0u ? stepInfo.worldKey : activeWorldKey;
    if (!isResetCandidate) {
        PruneStaleScriptUiVirtualLists(this);
    }

    StagedUiTxMeta* txMeta = EnsureStagedUiTxMeta(&outTx, this);
    if (txMeta == nullptr) {
        return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity, "staged UI tx meta table full", 18u));
    }
    txMeta->targetWorldKey = targetWorldKey;
    txMeta->isResetCandidate = isResetCandidate;

    struct VirtualWinEntry {
        char id[64]{};
        uint32_t preparedEntryIdx = UINT32_MAX;
        bool isConfirm = false;
    };
    FixedArray<VirtualWinEntry, ui::UiWindowStack::kMaxWindowStackDepth> vstack{};
    uint32_t vcount = 0u;
    uint32_t vconfirmCount = 0u;
    bool reservedHud = false;
    if (uiEnabled && uiWindowStack.IsInitialized()) {
        const uint32_t depth = uiWindowStack.GetStackDepth();
        // The inline host commits its HUD after typed bindings in on_reset.
        // Reserve its base slot now so PopTo, duplicate and capacity checks
        // describe the final stack even before the first visible frame.
        if (inlineHudPending && depth == 0u) {
            reservedHud = true;
            CopyUtf8(vstack[0].id, sizeof(vstack[0].id), StringView("hud"));
            ++vcount;
        }
        for (uint32_t i = 0u; i < depth && vcount < ui::UiWindowStack::kMaxWindowStackDepth; ++i) {
            const StringView winId = uiWindowStack.GetWindowIdAt(i);
            CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), winId);
            vstack[vcount].preparedEntryIdx = UINT32_MAX;
            const Result<ui::UiConfirmDialogResult> cRes = uiWindowStack.GetConfirmDialogResult(winId);
            vstack[vcount].isConfirm = (!isResetCandidate && cRes.IsOk() &&
                                        cRes.Value().outcome == ui::UiConfirmOutcome::Pending);
            if (vstack[vcount].isConfirm) {
                ++vconfirmCount;
            }
            ++vcount;
        }
    }

    auto findVirtualWin = [&](StringView id) noexcept -> int32_t {
        for (uint32_t i = 0u; i < vcount; ++i) {
            if (StringView(vstack[i].id) == id) {
                return static_cast<int32_t>(i);
            }
        }
        return -1;
    };

    struct VirtualVListEntry {
        bool active = false;
        char id[64]{};
        uint32_t totalItemCount = 0u;
        int32_t selectedIndex = -1;
    };
    FixedArray<VirtualVListEntry, kMaxScriptVirtualListsPerApp> vvlists{};
    if (const ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(this)) {
        for (size_t vi = 0u; vi < sidecar->vlists.Size(); ++vi) {
            const ScriptVirtualListSlot& liveSlot = sidecar->vlists[vi];
            if (liveSlot.active && liveSlot.worldKey == targetWorldKey && liveSlot.controller.IsInitialized()) {
                const ui::UiVirtualListRange r = liveSlot.controller.GetRange();
                vvlists[vi].active = true;
                CopyUtf8(vvlists[vi].id, sizeof(vvlists[vi].id), liveSlot.listId.View());
                vvlists[vi].totalItemCount = r.totalItemCount;
                vvlists[vi].selectedIndex = r.selectedItemIndex;
            }
        }
    }

    auto findVirtualVList = [&](StringView listId) noexcept -> int32_t {
        for (size_t vi = 0u; vi < vvlists.Size(); ++vi) {
            if (vvlists[vi].active && StringView(vvlists[vi].id) == listId) {
                return static_cast<int32_t>(vi);
            }
        }
        return -1;
    };

    auto findFreeVirtualVList = [&]() noexcept -> int32_t {
        for (size_t vi = 0u; vi < vvlists.Size(); ++vi) {
            if (!vvlists[vi].active) {
                return static_cast<int32_t>(vi);
            }
        }
        return -1;
    };

    struct VirtualChatEntry {
        bool active = false;
        char id[64]{};
    };
    FixedArray<VirtualChatEntry, kMaxScriptChatLogsPerApp> vchats{};
    if (const ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(this)) {
        for (size_t ci = 0u; ci < sidecar->chatLogs.Size(); ++ci) {
            const ScriptChatLogSlot& liveChat = sidecar->chatLogs[ci];
            if (liveChat.active && liveChat.worldKey == targetWorldKey && liveChat.controller.IsInitialized()) {
                vchats[ci].active = true;
                CopyUtf8(vchats[ci].id, sizeof(vchats[ci].id), liveChat.chatId.View());
            }
        }
    }

    auto findVirtualChat = [&](StringView chatId) noexcept -> int32_t {
        for (size_t ci = 0u; ci < vchats.Size(); ++ci) {
            if (vchats[ci].active && StringView(vchats[ci].id) == chatId) {
                return static_cast<int32_t>(ci);
            }
        }
        return -1;
    };

    auto findFreeVirtualChat = [&]() noexcept -> int32_t {
        for (size_t ci = 0u; ci < vchats.Size(); ++ci) {
            if (!vchats[ci].active) {
                return static_cast<int32_t>(ci);
            }
        }
        return -1;
    };

    struct VirtualFieldEntry {
        char model[64]{};
        char field[64]{};
        StagedUiOpKind kind = StagedUiOpKind::BindInt32;
    };
    Array<VirtualFieldEntry> vfields(allocator);
    if (!vfields.Reserve(ops.Size())) {
        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI field validation OOM", 18u));
    }
#endif

    for (size_t i = 0u; i < ops.Size(); ++i) {
        const StagedUiOp& op = ops[i];
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                const StringView tag(op.modelOrWinId);
                if (tag.IsEmpty() || tag.Size() >= 32u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid locale tag", 20u));
                }
                if (!registeredLocales.IsEmpty()) {
                    bool found = false;
                    for (size_t li = 0u; li < registeredLocales.Size(); ++li) {
                        if (StringView(registeredLocales.Data()[li].localeTag) == tag) {
                            found = true;
                            break;
                        }
                    }
                    if (!found) {
                        return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "unregistered locale tag", 20u));
                    }
                }
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 20u));
                }
                CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), tag);
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            if (headless) continue;
            return failPrepare(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "no runtime UI window stack", 19u));
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
            case StagedUiOpKind::BindFloat32:
            case StagedUiOpKind::BindBool:
            case StagedUiOpKind::BindText: {
                const StringView modelName(op.modelOrWinId);
                const StringView fieldName(op.fieldOrRml);
                if (modelName.IsEmpty() || modelName.Size() >= 64u || fieldName.IsEmpty() || fieldName.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid UI model or field name", 18u));
                }
                // Reserved transactional runtime UI component commands ("__nova_ui").
                if (modelName == StringView(kRuntimeUiCommandModel)) {
                    if (fieldName == StringView("theme.switch")) {
                        if (op.kind != StagedUiOpKind::BindText) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "theme.switch requires text themeId", 18u));
                        }
                        const StringView themeId(op.textOrStyle);
                        if (themeId.IsEmpty() || themeId.Size() >= 64u || !themeId.CheckUtf8().IsValid()) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid staged themeId", 18u));
                        }
                        // Last-wins within a single transaction: replace an earlier staged theme switch cleanly.
                        if (txMeta->hasThemeSwitch) {
                            if (txMeta->themeEntryIndex < outTx.entries.Size()) {
                                outTx.entries.Data()[txMeta->themeEntryIndex].skipOnCommit = true;
                            }
                            uiWindowStack.RollbackThemeSwitch();
                            txMeta->hasThemeSwitch = false;
                            txMeta->stack = nullptr;
                            txMeta->themeEntryIndex = SIZE_MAX;
                        }
                        const Result<void> prepTheme = uiWindowStack.PrepareThemeSwitch(themeId);
                        if (prepTheme.IsErr()) {
                            return failPrepare(prepTheme.GetError());
                        }
                        txMeta->hasThemeSwitch = true;
                        txMeta->stack = &uiWindowStack;
                        txMeta->themeEntryIndex = outTx.entries.Size();
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            uiWindowStack.RollbackThemeSwitch();
                            txMeta->hasThemeSwitch = false;
                            txMeta->stack = nullptr;
                            txMeta->themeEntryIndex = SIZE_MAX;
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("toast.enqueue")) {
                        ui::UiToastDesc toastDesc{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedToastEnqueue(StringView(op.textOrStyle), toastDesc)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid staged toast.enqueue payload", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("toast.dismiss")) {
                        if (op.kind != StagedUiOpKind::BindInt32 || op.i32Val < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid staged toast.dismiss id", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("toast.clear")) {
                        if (op.kind != StagedUiOpKind::BindBool) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "toast.clear requires bool", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("tab.select")) {
                        StringView winId{};
                        StringView groupId{};
                        StringView tabId{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedTabSelect(StringView(op.textOrStyle), winId, groupId, tabId)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid staged tab.select payload", 18u));
                        }
                        const Result<ui::UiTabGroupState> groupState = uiWindowStack.GetTabGroupState(winId, groupId);
                        if (groupState.IsErr()) {
                            return failPrepare(groupState.GetError());
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("confirm.push")) {
                        ParsedConfirmPush parsed{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedConfirmPush(StringView(op.textOrStyle), parsed)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged confirm.push payload", 18u));
                        }
                        if (findVirtualWin(parsed.id) >= 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists,
                                                                "duplicate confirm dialog windowId", 18u));
                        }
                        if (vcount >= ui::UiWindowStack::kMaxWindowStackDepth) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity, "window stack full", 18u));
                        }
                        if (vconfirmCount >= kMaxScriptConfirmGuards) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity,
                                                                "max confirm dialogs reached", 18u));
                        }
                        char rmlBuf[2048]{};
                        size_t rmlLen = 0u;
                        if (!BuildConfirmDialogRml(parsed, width, height, rmlBuf, sizeof(rmlBuf), rmlLen)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity,
                                                                "confirm dialog RML exceeds buffer", 18u));
                        }
                        ui::UiWindowDesc winDesc{};
                        winDesc.windowId = parsed.id;
                        winDesc.mode = ui::UiWindowMode::Modal;
                        winDesc.rmlContent = StringView(rmlBuf, rmlLen);
                        winDesc.isInlineRml = true;
                        winDesc.defaultFocusElementId = StringView("btn_cancel");
                        winDesc.handleBackAction = true;
                        winDesc.closeOnBackdropClick = false;
                        const Result<void> vr = uiWindowStack.ValidateWindowCandidate(winDesc);
                        if (vr.IsErr()) {
                            return failPrepare(vr.GetError());
                        }
                        const uint32_t entryIdx = static_cast<uint32_t>(outTx.entries.Size());
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), parsed.id);
                        vstack[vcount].preparedEntryIdx = entryIdx;
                        vstack[vcount].isConfirm = true;
                        ++vcount;
                        ++vconfirmCount;
                        break;
                    }
                    if (fieldName == StringView("confirm.dismiss")) {
                        int32_t targetIdx = -1;
                        if (op.kind == StagedUiOpKind::BindBool) {
                            if (!op.boolVal) {
                                break; // Explicit false is a valid no-op.
                            }
                            for (uint32_t k = vcount; k > 0u; --k) {
                                if (vstack[k - 1u].isConfirm) {
                                    targetIdx = static_cast<int32_t>(k - 1u);
                                    break;
                                }
                            }
                            if (targetIdx < 0) {
                                return failPrepare(MakeRuntimeError(ErrorCode::NotFound,
                                                                    "no active confirm dialog to dismiss", 18u));
                            }
                        } else if (op.kind == StagedUiOpKind::BindText) {
                            const StringView targetId(op.textOrStyle);
                            if (targetId.IsEmpty()) {
                                for (uint32_t k = vcount; k > 0u; --k) {
                                    if (vstack[k - 1u].isConfirm) {
                                        targetIdx = static_cast<int32_t>(k - 1u);
                                        break;
                                    }
                                }
                                if (targetIdx < 0) {
                                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound,
                                                                        "no active confirm dialog to dismiss", 18u));
                                }
                            } else {
                                if (!IsValidUiIdentifier(targetId)) {
                                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                        "invalid confirm.dismiss windowId", 18u));
                                }
                                targetIdx = findVirtualWin(targetId);
                                if (targetIdx < 0 || !vstack[static_cast<uint32_t>(targetIdx)].isConfirm) {
                                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound,
                                                                        "confirm dialog not found", 18u));
                                }
                            }
                        } else {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "confirm.dismiss requires text or bool", 18u));
                        }
                        const uint32_t uIdx = static_cast<uint32_t>(targetIdx);
                        char resolvedId[64]{};
                        CopyUtf8(resolvedId, sizeof(resolvedId), StringView(vstack[uIdx].id));
                        const uint32_t prepIdx = vstack[uIdx].preparedEntryIdx;
                        for (uint32_t k = uIdx; k + 1u < vcount; ++k) {
                            vstack[k] = vstack[k + 1u];
                        }
                        --vcount;
                        if (vconfirmCount > 0u) {
                            --vconfirmCount;
                        }
                        if (prepIdx != UINT32_MAX) {
                            // Dismissing a confirm dialog staged earlier in the same step cancels both cleanly.
                            outTx.entries.Data()[prepIdx].skipOnCommit = true;
                        } else {
                            PreparedUiOpEntry entry{};
                            entry.op = op;
                            entry.op.kind = StagedUiOpKind::BindText;
                            CopyUtf8(entry.op.textOrStyle, sizeof(entry.op.textOrStyle), StringView(resolvedId));
                            if (!outTx.entries.TryPushBack(entry)) {
                                return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                            }
                        }
                        break;
                    }
                    if (fieldName == StringView("vlist.create")) {
                        ParsedVListCreate parsed{};
                        if (op.kind != StagedUiOpKind::BindText) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "vlist.create requires text payload", 18u));
                        }
                        const ErrorCode parseErr = ParseStagedVListCreate(StringView(op.textOrStyle), parsed);
                        if (parseErr != ErrorCode::Ok) {
                            return failPrepare(MakeRuntimeError(parseErr, "invalid staged vlist.create payload", 18u));
                        }
                        if (findVirtualVList(parsed.listId) >= 0 || findVirtualChat(parsed.listId) >= 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists,
                                                                "duplicate virtual list id", 18u));
                        }
                        const int32_t freeSlot = findFreeVirtualVList();
                        if (freeSlot < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity,
                                                                "script virtual list pool full", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        VirtualVListEntry& vs = vvlists[static_cast<size_t>(freeSlot)];
                        vs.active = true;
                        CopyUtf8(vs.id, sizeof(vs.id), parsed.listId);
                        vs.totalItemCount = parsed.totalItemCount;
                        vs.selectedIndex = -1;
                        break;
                    }
                    if (fieldName == StringView("vlist.set_count")) {
                        StringView listId{};
                        uint32_t newCount = 0u;
                        if (op.kind != StagedUiOpKind::BindText) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "vlist.set_count requires text payload", 18u));
                        }
                        const ErrorCode parseErr = ParseStagedVListSetCount(StringView(op.textOrStyle), listId, newCount);
                        if (parseErr != ErrorCode::Ok) {
                            return failPrepare(MakeRuntimeError(parseErr, "invalid staged vlist.set_count payload", 18u));
                        }
                        const int32_t idx = findVirtualVList(listId);
                        if (idx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        VirtualVListEntry& vs = vvlists[static_cast<size_t>(idx)];
                        vs.totalItemCount = newCount;
                        if (vs.selectedIndex >= 0 && static_cast<uint32_t>(vs.selectedIndex) >= newCount) {
                            vs.selectedIndex = -1;
                        }
                        break;
                    }
                    if (fieldName == StringView("vlist.scroll")) {
                        StringView listId{};
                        float scrollVal = 0.0f;
                        bool relative = false;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedVListScroll(StringView(op.textOrStyle), listId, scrollVal, relative)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid or non-finite staged vlist.scroll payload", 18u));
                        }
                        if (findVirtualVList(listId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("vlist.scroll_to")) {
                        StringView listId{};
                        uint32_t itemIndex = 0u;
                        ui::UiVirtualListScrollAlign align = ui::UiVirtualListScrollAlign::Nearest;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedVListScrollTo(StringView(op.textOrStyle), listId, itemIndex, align)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged vlist.scroll_to payload", 18u));
                        }
                        const int32_t idx = findVirtualVList(listId);
                        if (idx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u));
                        }
                        const VirtualVListEntry& vs = vvlists[static_cast<size_t>(idx)];
                        if (vs.totalItemCount == 0u || itemIndex >= vs.totalItemCount) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "vlist.scroll_to itemIndex out of range", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("vlist.select")) {
                        StringView listId{};
                        int32_t itemIndex = -1;
                        uint64_t stableKey = 0u;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedVListSelect(StringView(op.textOrStyle), listId, itemIndex, stableKey)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged vlist.select payload", 18u));
                        }
                        const int32_t idx = findVirtualVList(listId);
                        if (idx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u));
                        }
                        VirtualVListEntry& vs = vvlists[static_cast<size_t>(idx)];
                        if (itemIndex >= 0 && static_cast<uint32_t>(itemIndex) >= vs.totalItemCount) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "vlist.select itemIndex out of range", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        vs.selectedIndex = itemIndex;
                        break;
                    }
                    if (fieldName == StringView("vlist.destroy")) {
                        const StringView listId(op.textOrStyle);
                        if (op.kind != StagedUiOpKind::BindText || !IsValidUiIdentifier(listId)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged vlist.destroy id", 18u));
                        }
                        const int32_t idx = findVirtualVList(listId);
                        if (idx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        vvlists[static_cast<size_t>(idx)] = VirtualVListEntry{};
                        break;
                    }
                    if (fieldName == StringView("chat.create")) {
                        ParsedChatCreate parsed{};
                        if (op.kind != StagedUiOpKind::BindText) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "chat.create requires text payload", 18u));
                        }
                        const ErrorCode parseErr = ParseStagedChatCreate(StringView(op.textOrStyle), parsed);
                        if (parseErr != ErrorCode::Ok) {
                            return failPrepare(MakeRuntimeError(parseErr, "invalid staged chat.create payload", 18u));
                        }
                        if (findVirtualChat(parsed.chatId) >= 0 || findVirtualVList(parsed.chatId) >= 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists,
                                                                "duplicate chat log id", 18u));
                        }
                        const int32_t freeSlot = findFreeVirtualChat();
                        if (freeSlot < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity,
                                                                "script chat log pool full", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        VirtualChatEntry& vc = vchats[static_cast<size_t>(freeSlot)];
                        vc.active = true;
                        CopyUtf8(vc.id, sizeof(vc.id), parsed.chatId);
                        break;
                    }
                    if (fieldName == StringView("chat.push")) {
                        ParsedChatPush parsed{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedChatPush(StringView(op.textOrStyle), parsed)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged chat.push payload", 18u));
                        }
                        if (findVirtualChat(parsed.chatId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("chat.filter")) {
                        StringView chatId{};
                        uint32_t channelMask = 0u;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedChatFilter(StringView(op.textOrStyle), chatId, channelMask)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged chat.filter payload", 18u));
                        }
                        if (findVirtualChat(chatId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("chat.scroll")) {
                        StringView chatId{};
                        float scrollVal = 0.0f;
                        StagedChatScrollMode mode = StagedChatScrollMode::Absolute;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedChatScroll(StringView(op.textOrStyle), chatId, scrollVal, mode)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid or non-finite staged chat.scroll payload", 18u));
                        }
                        if (findVirtualChat(chatId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("chat.history_push")) {
                        StringView chatId{};
                        StringView historyText{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedChatHistoryPush(StringView(op.textOrStyle), chatId, historyText)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged chat.history_push payload", 18u));
                        }
                        if (findVirtualChat(chatId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("chat.clear")) {
                        StringView chatId{};
                        StagedChatClearScope clearScope = StagedChatClearScope::Messages;
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedChatClear(StringView(op.textOrStyle), chatId, clearScope)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged chat.clear payload", 18u));
                        }
                        if (findVirtualChat(chatId) < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    if (fieldName == StringView("chat.destroy")) {
                        const StringView chatId(op.textOrStyle);
                        if (op.kind != StagedUiOpKind::BindText || !IsValidUiIdentifier(chatId)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged chat.destroy id", 18u));
                        }
                        const int32_t idx = findVirtualChat(chatId);
                        if (idx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u));
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        vchats[static_cast<size_t>(idx)] = VirtualChatEntry{};
                        break;
                    }
                    if (fieldName == StringView("richtext.set")) {
                        StringView winId{};
                        StringView elemId{};
                        StringView markupUtf8{};
                        if (op.kind != StagedUiOpKind::BindText ||
                            !ParseStagedRichTextSet(StringView(op.textOrStyle), winId, elemId, markupUtf8)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument,
                                                                "invalid staged richtext.set payload", 18u));
                        }
                        const int32_t winIdx = findVirtualWin(winId);
                        if (winIdx < 0) {
                            return failPrepare(MakeRuntimeError(ErrorCode::NotFound,
                                                                "richtext.set windowId not found", 18u));
                        }
                        // If window is already active on stack, validate elementId existence during prepare.
                        if (vstack[static_cast<uint32_t>(winIdx)].preparedEntryIdx == UINT32_MAX &&
                            !(reservedHud && winIdx == 0)) {
                            ui::UiFixedText<256> probeText{};
                            const Result<void> elCheck = uiWindowStack.GetWindowElementText(winId, elemId, probeText);
                            if (elCheck.IsErr()) {
                                return failPrepare(elCheck.GetError());
                            }
                        }
                        // Dry-run safe rich-text sanitizer in prepare so invalid markup fails before commit.
                        String sanitizedProbe(uiAllocator);
                        const Result<void> sanRes =
                            ui::RenderRichTextToSafeRml(markupUtf8, uiAllocator, sanitizedProbe, nullptr);
                        if (sanRes.IsErr()) {
                            return failPrepare(sanRes.GetError());
                        }
                        PreparedUiOpEntry entry{};
                        entry.op = op;
                        if (!outTx.entries.TryPushBack(entry)) {
                            return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                        }
                        break;
                    }
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "unknown __nova_ui command", 18u));
                }
                if (op.kind == StagedUiOpKind::BindFloat32 && !isfinite(op.f32Val)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "non-finite UI float bind", 18u));
                }
                if (op.kind == StagedUiOpKind::BindText && !StringView(op.textOrStyle).CheckUtf8().IsValid()) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidEncoding, "invalid UI text UTF-8", 18u));
                }
                for (size_t fi = 0u; fi < vfields.Size(); ++fi) {
                    const VirtualFieldEntry& vf = vfields.Data()[fi];
                    if (StringView(vf.model) == modelName && StringView(vf.field) == fieldName) {
                        if (vf.kind != op.kind) {
                            return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "staged UI field type mismatch", 18u));
                        }
                        break;
                    }
                }
                Result<void> typeCheck = Result<void>::Success();
                if (op.kind == StagedUiOpKind::BindInt32) {
                    int32_t tmp = 0;
                    typeCheck = uiWindowStack.GetModelInt32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindFloat32) {
                    float tmp = 0.0f;
                    typeCheck = uiWindowStack.GetModelFloat32(modelName, fieldName, tmp);
                } else if (op.kind == StagedUiOpKind::BindBool) {
                    bool tmp = false;
                    typeCheck = uiWindowStack.GetModelBool(modelName, fieldName, tmp);
                } else {
                    ui::UiFixedText<256> tmp{};
                    typeCheck = uiWindowStack.GetModelText(modelName, fieldName, tmp);
                }
                if (typeCheck.IsErr() && typeCheck.Code() != ErrorCode::NotFound) {
                    return failPrepare(typeCheck.GetError());
                }
                VirtualFieldEntry vf{};
                CopyUtf8(vf.model, sizeof(vf.model), modelName);
                CopyUtf8(vf.field, sizeof(vf.field), fieldName);
                vf.kind = op.kind;
                (void)vfields.TryPushBack(vf);
                PreparedUiOpEntry entry{};
                entry.op = op;
                if (!outTx.entries.TryPushBack(entry)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 18u));
                }
                break;
            }
            case StagedUiOpKind::PushWindow: {
                const StringView winId(op.modelOrWinId);
                if (winId.IsEmpty() || winId.Size() >= 64u) {
                    return failPrepare(MakeRuntimeError(ErrorCode::InvalidArgument, "invalid windowId", 19u));
                }
                if (findVirtualWin(winId) >= 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate windowId in step transaction", 19u));
                }
                if (vcount >= ui::UiWindowStack::kMaxWindowStackDepth) {
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfCapacity, "window stack full", 19u));
                }
                const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                PreparedUiOpEntry entry{};
                entry.op = op;
                const uint32_t entryIdx = static_cast<uint32_t>(outTx.entries.Size());
                const bool sameStepReopen = uiWindowStack.IsWindowAlive(winId);
                Result<ui::UiWindowPrepareTicket> pr =
                    uiWindowStack.BeginPushWindow(desc, true, /*allowActiveSameId=*/sameStepReopen);
                if (pr.IsOk()) {
                    entry.hasPreparedTicket = true;
                    entry.prepareTicket = pr.Value();
                } else if (sameStepReopen && pr.Code() == ErrorCode::OutOfCapacity) {
                    // All 32 physical slots are live until the earlier same-step close runs at commit;
                    // still validate the candidate RML/CSS/document payload so invalid payloads fail in prepare.
                    Result<void> vr = uiWindowStack.ValidateWindowCandidate(desc);
                    if (vr.IsErr()) {
                        return failPrepare(vr.GetError());
                    }
                } else {
                    return failPrepare(pr.GetError());
                }
                if (!outTx.entries.TryPushBack(entry)) {
                    if (entry.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(entry.prepareTicket);
                    }
                    return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                }
                CopyUtf8(vstack[vcount].id, sizeof(vstack[vcount].id), winId);
                vstack[vcount].preparedEntryIdx = entryIdx;
                vstack[vcount].isConfirm = false;
                ++vcount;
                break;
            }
            case StagedUiOpKind::PopWindow: {
                if (vcount == 0u || (reservedHud && vcount == 1u)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "window stack is empty", 19u));
                }
                --vcount;
                if (vstack[vcount].isConfirm && vconfirmCount > 0u) {
                    --vconfirmCount;
                }
                if (vstack[vcount].preparedEntryIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[vcount].preparedEntryIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::CloseWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0 || (reservedHud && idx == 0)) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "windowId not found", 19u));
                }
                const uint32_t uIdx = static_cast<uint32_t>(idx);
                const uint32_t prepIdx = vstack[uIdx].preparedEntryIdx;
                if (vstack[uIdx].isConfirm && vconfirmCount > 0u) {
                    --vconfirmCount;
                }
                for (uint32_t k = uIdx; k + 1u < vcount; ++k) {
                    vstack[k] = vstack[k + 1u];
                }
                --vcount;
                if (prepIdx != UINT32_MAX) {
                    PreparedUiOpEntry& pe = outTx.entries.Data()[prepIdx];
                    if (pe.hasPreparedTicket) {
                        (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                        pe.hasPreparedTicket = false;
                        pe.prepareTicket = ui::UiWindowPrepareTicket{};
                    }
                    pe.skipOnCommit = true;
                } else {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::PopToWindow: {
                const StringView winId(op.modelOrWinId);
                const int32_t idx = findVirtualWin(winId);
                if (idx < 0) {
                    return failPrepare(MakeRuntimeError(ErrorCode::NotFound, "PopTo target windowId not found", 19u));
                }
                const uint32_t targetU = static_cast<uint32_t>(idx);
                bool hasLiveToPop = false;
                for (uint32_t k = vcount; k > targetU + 1u; --k) {
                    const uint32_t popIdx = k - 1u;
                    if (vstack[popIdx].isConfirm && vconfirmCount > 0u) {
                        --vconfirmCount;
                    }
                    if (vstack[popIdx].preparedEntryIdx != UINT32_MAX) {
                        PreparedUiOpEntry& pe = outTx.entries.Data()[vstack[popIdx].preparedEntryIdx];
                        if (pe.hasPreparedTicket) {
                            (void)uiWindowStack.CancelPreparingWindow(pe.prepareTicket);
                            pe.hasPreparedTicket = false;
                            pe.prepareTicket = ui::UiWindowPrepareTicket{};
                        }
                        pe.skipOnCommit = true;
                    } else {
                        hasLiveToPop = true;
                    }
                }
                vcount = targetU + 1u;
                if (hasLiveToPop) {
                    PreparedUiOpEntry entry{};
                    entry.op = op;
                    if (!outTx.entries.TryPushBack(entry)) {
                        return failPrepare(MakeRuntimeError(ErrorCode::OutOfMemory, "staged UI tx push OOM", 19u));
                    }
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#else
        // The logic-only headless profile consumes facts without a presentation host.
        if (!headless) {
            return failPrepare(MakeRuntimeError(ErrorCode::UnsupportedPlatform, "runtime UI is not built", 19u));
        }
#endif
    }

    outTx.active = !outTx.entries.IsEmpty();
    if (!outTx.active) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        ClearStagedUiTxMeta(&outTx);
#endif
    }
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::CommitStagedUiTransaction(StagedUiTransaction& tx,
                                                         WorldMetaState& targetMeta) noexcept {
    if (!tx.active) {
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        ClearStagedUiTxMeta(&tx);
#endif
        tx.ClearState();
        return Result<void>::Success();
    }
    Result<void> result = Result<void>::Success();
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
    uint64_t commitWorldKey = activeWorldKey;
    if (StagedUiTxMeta* txMeta = FindStagedUiTxMeta(&tx)) {
        commitWorldKey = txMeta->targetWorldKey != 0u ? txMeta->targetWorldKey : activeWorldKey;
        if (ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(this)) {
            sidecar->PruneWorldMismatch(commitWorldKey);
        }
        // Commit any prepared theme switch BEFORE window stack mutations bump stackMutationEpoch,
        // so both CommitThemeSwitch() validates cleanly and windows pushed in the same step inherit the new theme.
        const bool commitTheme = txMeta->hasThemeSwitch;
        const size_t themeIdx = txMeta->themeEntryIndex;
        ClearStagedUiTxMeta(&tx);
        if (commitTheme) {
            if (!uiEnabled || !uiWindowStack.IsInitialized()) {
                result = MakeRuntimeError(ErrorCode::InvalidState, "UI closed after theme preparation", 18u);
            } else {
                result = uiWindowStack.CommitThemeSwitch();
                if (result.IsOk()) {
                    if (themeIdx < tx.entries.Size()) {
                        tx.entries.Data()[themeIdx].skipOnCommit = true;
                    }
                    if (renderer.IsInitialized()) {
                        renderer.InvalidateAllExternalTextureViews();
                    }
                    CancelHudPress();
                }
            }
        }
    } else if (ScriptUiBridgeSidecar* sidecar = FindScriptUiSidecar(this)) {
        sidecar->PruneWorldMismatch(commitWorldKey);
    }
#endif
    for (size_t i = 0u; i < tx.entries.Size() && result.IsOk(); ++i) {
        PreparedUiOpEntry& entry = tx.entries.Data()[i];
        if (entry.skipOnCommit) {
            continue;
        }
        const StagedUiOp& op = entry.op;
        if (op.kind == StagedUiOpKind::LocaleSwitch) {
            if (loc) {
                result = SwitchLocaleTransactional(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    CopyUtf8(targetMeta.activeLocale, sizeof(targetMeta.activeLocale), StringView(op.modelOrWinId));
                    stepLocaleChanged = true;
                }
            }
            continue;
        }
#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
        if (!uiEnabled || !uiWindowStack.IsInitialized()) {
            result = MakeRuntimeError(ErrorCode::InvalidState, "UI closed after window preparation", 19u);
            break;
        }
        if ((op.kind == StagedUiOpKind::BindInt32 || op.kind == StagedUiOpKind::BindFloat32 ||
             op.kind == StagedUiOpKind::BindBool || op.kind == StagedUiOpKind::BindText) &&
            StringView(op.modelOrWinId) == StringView(kRuntimeUiCommandModel)) {
            const StringView fieldName(op.fieldOrRml);
            if (fieldName == StringView("toast.enqueue")) {
                ui::UiToastDesc toastDesc{};
                if (!ParseStagedToastEnqueue(StringView(op.textOrStyle), toastDesc)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid toast.enqueue payload", 18u);
                } else {
                    const Result<uint64_t> enq = uiWindowStack.EnqueueToast(toastDesc);
                    if (enq.IsErr()) {
                        result = enq.GetError();
                    }
                }
            } else if (fieldName == StringView("toast.dismiss")) {
                if (op.i32Val > 0) {
                    (void)uiWindowStack.DismissToast(static_cast<uint64_t>(op.i32Val));
                } else {
                    ui::UiToastEntry first{};
                    if (uiWindowStack.GetVisibleToasts(Span<ui::UiToastEntry>(&first, 1u)) > 0u &&
                        first.toastId != 0u) {
                        (void)uiWindowStack.DismissToast(first.toastId);
                    }
                }
            } else if (fieldName == StringView("toast.clear")) {
                if (op.boolVal) {
                    uiWindowStack.ClearToasts();
                }
            } else if (fieldName == StringView("tab.select")) {
                StringView winId{};
                StringView groupId{};
                StringView tabId{};
                if (!ParseStagedTabSelect(StringView(op.textOrStyle), winId, groupId, tabId)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid tab.select payload", 18u);
                } else {
                    result = uiWindowStack.SelectTabById(winId, groupId, tabId, true);
                }
            } else if (fieldName == StringView("confirm.push")) {
                ParsedConfirmPush parsed{};
                char rmlBuf[2048]{};
                size_t rmlLen = 0u;
                if (!ParseStagedConfirmPush(StringView(op.textOrStyle), parsed) ||
                    !BuildConfirmDialogRml(parsed, width, height, rmlBuf, sizeof(rmlBuf), rmlLen)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid confirm.push payload", 18u);
                } else {
                    ui::UiConfirmDialogDesc confirmDesc{};
                    confirmDesc.windowDesc.windowId = parsed.id;
                    confirmDesc.windowDesc.mode = ui::UiWindowMode::Modal;
                    confirmDesc.windowDesc.rmlContent = StringView(rmlBuf, rmlLen);
                    confirmDesc.windowDesc.isInlineRml = true;
                    confirmDesc.windowDesc.defaultFocusElementId = StringView("btn_cancel");
                    confirmDesc.confirmElementId = StringView("btn_confirm");
                    confirmDesc.cancelElementId = StringView("btn_cancel");
                    confirmDesc.requestTag = parsed.requestTag;
                    confirmDesc.confirmArmDelaySeconds = parsed.armDelayMs * 0.001f;
                    confirmDesc.allowCancelBeforeArmed = true;
                    confirmDesc.allowBackToCancel = true;
                    confirmDesc.allowBackdropToCancel = false;
                    confirmDesc.autoCloseOnDecision = true;
                    const Result<ui::UiWindowHandle> pushed = uiWindowStack.PushConfirmDialog(confirmDesc);
                    if (pushed.IsErr()) {
                        result = pushed.GetError();
                    } else {
                        CancelHudPress();
                        (void)uiWindowStack.Update(0.0);
                    }
                }
            } else if (fieldName == StringView("confirm.dismiss")) {
                const StringView winId(op.textOrStyle);
                if (winId.IsEmpty()) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "missing confirm.dismiss windowId", 18u);
                } else {
                    result = uiWindowStack.CloseWindow(winId);
                    if (result.IsOk()) {
                        if (renderer.IsInitialized()) {
                            renderer.InvalidateAllExternalTextureViews();
                        }
                        CancelHudPress();
                        (void)uiWindowStack.Update(0.0);
                    }
                }
            } else if (fieldName == StringView("vlist.create")) {
                ParsedVListCreate parsed{};
                const ErrorCode parseErr = ParseStagedVListCreate(StringView(op.textOrStyle), parsed);
                if (parseErr != ErrorCode::Ok) {
                    result = MakeRuntimeError(parseErr, "invalid vlist.create payload", 18u);
                } else {
                    ScriptUiBridgeSidecar* sidecar = EnsureScriptUiSidecar(this);
                    if (sidecar == nullptr) {
                        result = MakeRuntimeError(ErrorCode::OutOfCapacity, "script UI sidecar full", 18u);
                    } else if (FindLiveScriptVList(sidecar, commitWorldKey, parsed.listId) != nullptr ||
                               FindLiveScriptChatLog(sidecar, commitWorldKey, parsed.listId) != nullptr) {
                        result = MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate virtual list id", 18u);
                    } else {
                        ScriptVirtualListSlot* freeSlot = nullptr;
                        for (size_t vi = 0u; vi < sidecar->vlists.Size(); ++vi) {
                            if (!sidecar->vlists[vi].active) {
                                freeSlot = &sidecar->vlists[vi];
                                break;
                            }
                        }
                        if (freeSlot == nullptr) {
                            result = MakeRuntimeError(ErrorCode::OutOfCapacity, "script virtual list pool full", 18u);
                        } else {
                            ui::UiVirtualListConfig cfg{};
                            cfg.allocator = uiAllocator;
                            cfg.viewportHeightPx = parsed.viewportHeightPx;
                            cfg.itemStridePx = parsed.itemStridePx;
                            cfg.overscanRows = parsed.overscanRows;
                            cfg.maxPoolRows = parsed.maxPoolRows;
                            cfg.totalItemCount = parsed.totalItemCount;
                            result = freeSlot->controller.Initialize(cfg);
                            if (result.IsOk()) {
                                freeSlot->active = true;
                                freeSlot->worldKey = commitWorldKey;
                                freeSlot->listId.Assign(parsed.listId);
                                freeSlot->poolCapacity = freeSlot->controller.GetRange().poolCapacity;
                                SyncScriptVirtualListDataModel(uiWindowStack, *freeSlot);
                            }
                        }
                    }
                }
            } else if (fieldName == StringView("vlist.set_count")) {
                StringView listId{};
                uint32_t newCount = 0u;
                const ErrorCode parseErr = ParseStagedVListSetCount(StringView(op.textOrStyle), listId, newCount);
                if (parseErr != ErrorCode::Ok) {
                    result = MakeRuntimeError(parseErr, "invalid vlist.set_count payload", 18u);
                } else {
                    ScriptVirtualListSlot* slot = FindLiveScriptVList(FindScriptUiSidecar(this), commitWorldKey, listId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u);
                    } else {
                        result = slot->controller.SetTotalItemCount(newCount);
                        if (result.IsOk()) {
                            SyncScriptVirtualListDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("vlist.scroll")) {
                StringView listId{};
                float scrollVal = 0.0f;
                bool relative = false;
                if (!ParseStagedVListScroll(StringView(op.textOrStyle), listId, scrollVal, relative)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid vlist.scroll payload", 18u);
                } else {
                    ScriptVirtualListSlot* slot = FindLiveScriptVList(FindScriptUiSidecar(this), commitWorldKey, listId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u);
                    } else {
                        result = relative ? slot->controller.ScrollBy(scrollVal)
                                          : slot->controller.SetScrollOffset(scrollVal);
                        if (result.IsOk()) {
                            SyncScriptVirtualListDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("vlist.scroll_to")) {
                StringView listId{};
                uint32_t itemIndex = 0u;
                ui::UiVirtualListScrollAlign align = ui::UiVirtualListScrollAlign::Nearest;
                if (!ParseStagedVListScrollTo(StringView(op.textOrStyle), listId, itemIndex, align)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid vlist.scroll_to payload", 18u);
                } else {
                    ScriptVirtualListSlot* slot = FindLiveScriptVList(FindScriptUiSidecar(this), commitWorldKey, listId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u);
                    } else {
                        result = slot->controller.ScrollToIndex(itemIndex, align);
                        if (result.IsOk()) {
                            SyncScriptVirtualListDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("vlist.select")) {
                StringView listId{};
                int32_t itemIndex = -1;
                uint64_t stableKey = 0u;
                if (!ParseStagedVListSelect(StringView(op.textOrStyle), listId, itemIndex, stableKey)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid vlist.select payload", 18u);
                } else {
                    ScriptVirtualListSlot* slot = FindLiveScriptVList(FindScriptUiSidecar(this), commitWorldKey, listId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u);
                    } else {
                        result = slot->controller.SelectIndex(itemIndex, stableKey);
                        if (result.IsOk()) {
                            SyncScriptVirtualListDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("vlist.destroy")) {
                const StringView listId(op.textOrStyle);
                ScriptVirtualListSlot* slot = FindLiveScriptVList(FindScriptUiSidecar(this), commitWorldKey, listId);
                if (slot == nullptr) {
                    result = MakeRuntimeError(ErrorCode::NotFound, "virtual list not found", 18u);
                } else {
                    ClearScriptVirtualListDataModel(uiWindowStack, *slot);
                    slot->ShutdownSlot();
                }
            } else if (fieldName == StringView("chat.create")) {
                ParsedChatCreate parsed{};
                const ErrorCode parseErr = ParseStagedChatCreate(StringView(op.textOrStyle), parsed);
                if (parseErr != ErrorCode::Ok) {
                    result = MakeRuntimeError(parseErr, "invalid chat.create payload", 18u);
                } else {
                    ScriptUiBridgeSidecar* sidecar = EnsureScriptUiSidecar(this);
                    if (sidecar == nullptr) {
                        result = MakeRuntimeError(ErrorCode::OutOfCapacity, "script UI sidecar full", 18u);
                    } else if (FindLiveScriptChatLog(sidecar, commitWorldKey, parsed.chatId) != nullptr ||
                               FindLiveScriptVList(sidecar, commitWorldKey, parsed.chatId) != nullptr) {
                        result = MakeRuntimeError(ErrorCode::AlreadyExists, "duplicate chat log id", 18u);
                    } else {
                        ScriptChatLogSlot* freeSlot = nullptr;
                        for (size_t ci = 0u; ci < sidecar->chatLogs.Size(); ++ci) {
                            if (!sidecar->chatLogs[ci].active) {
                                freeSlot = &sidecar->chatLogs[ci];
                                break;
                            }
                        }
                        if (freeSlot == nullptr) {
                            result = MakeRuntimeError(ErrorCode::OutOfCapacity, "script chat log pool full", 18u);
                        } else {
                            ui::UiChatLogConfig cfg{};
                            cfg.allocator = uiAllocator;
                            cfg.maxMessages = parsed.maxMessages;
                            cfg.maxInputHistory = parsed.maxInputHistory;
                            cfg.viewportHeightPx = parsed.viewportHeightPx;
                            cfg.rowStridePx = parsed.rowStridePx;
                            cfg.overscanRows = parsed.overscanRows;
                            cfg.maxPoolRows = parsed.maxPoolRows;
                            cfg.initialChannelMask = parsed.initialChannelMask;
                            result = freeSlot->controller.Initialize(cfg);
                            if (result.IsOk()) {
                                freeSlot->active = true;
                                freeSlot->worldKey = commitWorldKey;
                                freeSlot->chatId.Assign(parsed.chatId);
                                freeSlot->poolCapacity = freeSlot->controller.GetVirtualListRange().poolCapacity;
                                SyncScriptChatLogDataModel(uiWindowStack, *freeSlot);
                            }
                        }
                    }
                }
            } else if (fieldName == StringView("chat.push")) {
                ParsedChatPush parsed{};
                if (!ParseStagedChatPush(StringView(op.textOrStyle), parsed)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat.push payload", 18u);
                } else {
                    ScriptChatLogSlot* slot =
                        FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, parsed.chatId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                    } else {
                        const Result<uint64_t> pushed =
                            slot->controller.PushMessage(parsed.channelBit, parsed.sender, parsed.rawText, 0u);
                        if (pushed.IsErr()) {
                            result = pushed.GetError();
                        } else {
                            SyncScriptChatLogDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("chat.filter")) {
                StringView chatId{};
                uint32_t channelMask = 0u;
                if (!ParseStagedChatFilter(StringView(op.textOrStyle), chatId, channelMask)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat.filter payload", 18u);
                } else {
                    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, chatId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                    } else {
                        result = slot->controller.SetChannelFilterMask(channelMask);
                        if (result.IsOk()) {
                            SyncScriptChatLogDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("chat.scroll")) {
                StringView chatId{};
                float scrollVal = 0.0f;
                StagedChatScrollMode mode = StagedChatScrollMode::Absolute;
                if (!ParseStagedChatScroll(StringView(op.textOrStyle), chatId, scrollVal, mode)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat.scroll payload", 18u);
                } else {
                    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, chatId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                    } else {
                        if (mode == StagedChatScrollMode::PinBottom) {
                            result = slot->controller.ScrollToBottom();
                        } else if (mode == StagedChatScrollMode::Relative) {
                            result = slot->controller.ScrollBy(scrollVal);
                        } else {
                            result = slot->controller.SetScrollOffset(scrollVal);
                        }
                        if (result.IsOk()) {
                            SyncScriptChatLogDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("chat.history_push")) {
                StringView chatId{};
                StringView historyText{};
                if (!ParseStagedChatHistoryPush(StringView(op.textOrStyle), chatId, historyText)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat.history_push payload", 18u);
                } else {
                    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, chatId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                    } else {
                        result = slot->controller.PushInputHistory(historyText);
                        if (result.IsOk()) {
                            SyncScriptChatLogDataModel(uiWindowStack, *slot);
                        }
                    }
                }
            } else if (fieldName == StringView("chat.clear")) {
                StringView chatId{};
                StagedChatClearScope clearScope = StagedChatClearScope::Messages;
                if (!ParseStagedChatClear(StringView(op.textOrStyle), chatId, clearScope)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid chat.clear payload", 18u);
                } else {
                    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, chatId);
                    if (slot == nullptr) {
                        result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                    } else {
                        if (clearScope == StagedChatClearScope::Messages || clearScope == StagedChatClearScope::All) {
                            slot->controller.ClearMessages();
                        }
                        if (clearScope == StagedChatClearScope::History || clearScope == StagedChatClearScope::All) {
                            slot->controller.ClearInputHistory();
                        }
                        SyncScriptChatLogDataModel(uiWindowStack, *slot);
                    }
                }
            } else if (fieldName == StringView("chat.destroy")) {
                const StringView chatId(op.textOrStyle);
                ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(this), commitWorldKey, chatId);
                if (slot == nullptr) {
                    result = MakeRuntimeError(ErrorCode::NotFound, "chat log not found", 18u);
                } else {
                    ClearScriptChatLogDataModel(uiWindowStack, *slot);
                    slot->ShutdownSlot();
                }
            } else if (fieldName == StringView("richtext.set")) {
                StringView winId{};
                StringView elemId{};
                StringView markupUtf8{};
                if (!ParseStagedRichTextSet(StringView(op.textOrStyle), winId, elemId, markupUtf8)) {
                    result = MakeRuntimeError(ErrorCode::InvalidArgument, "invalid richtext.set payload", 18u);
                } else {
                    result = uiWindowStack.SetWindowElementRichText(winId, elemId, markupUtf8, nullptr);
                }
            }
            continue;
        }
        switch (op.kind) {
            case StagedUiOpKind::BindInt32:
                result = uiWindowStack.SetModelInt32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.i32Val);
                break;
            case StagedUiOpKind::BindFloat32:
                result = uiWindowStack.SetModelFloat32(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.f32Val);
                break;
            case StagedUiOpKind::BindBool:
                result = uiWindowStack.SetModelBool(StringView(op.modelOrWinId), StringView(op.fieldOrRml), op.boolVal);
                break;
            case StagedUiOpKind::BindText:
                result = uiWindowStack.SetModelText(StringView(op.modelOrWinId), StringView(op.fieldOrRml),
                                                    StringView(op.textOrStyle));
                break;
            case StagedUiOpKind::PushWindow: {
                if (entry.hasPreparedTicket) {
                    const ui::UiWindowPrepareTicket ticket = entry.prepareTicket;
                    entry.hasPreparedTicket = false;
                    entry.prepareTicket = ui::UiWindowPrepareTicket{};
                    Result<ui::UiWindowHandle> cr = uiWindowStack.CompletePushWindow(ticket, nullptr);
                    if (cr.IsErr()) {
                        result = cr.GetError();
                    }
                } else {
                    const ui::UiWindowDesc desc = BuildWindowDescFromStagedOp(op);
                    Result<ui::UiWindowHandle> pr = uiWindowStack.PushWindow(desc);
                    if (pr.IsErr()) {
                        result = pr.GetError();
                    }
                }
                break;
            }
            case StagedUiOpKind::PopWindow:
                result = uiWindowStack.PopWindow();
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::CloseWindow:
                result = uiWindowStack.CloseWindow(StringView(op.modelOrWinId));
                if (result.IsOk()) {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            case StagedUiOpKind::PopToWindow: {
                const auto popped = uiWindowStack.PopTo(StringView(op.modelOrWinId));
                if (popped.IsErr()) {
                    result = popped.GetError();
                } else {
                    renderer.InvalidateAllExternalTextureViews();
                }
                break;
            }
            case StagedUiOpKind::LocaleSwitch:
                break;
        }
#endif
    }
    if (result.IsErr()) {
        CancelStagedUiTransaction(tx);
        return result;
    }
    tx.ClearState();
    return Result<void>::Success();
}

Result<void> Runtime2DAppImpl::ApplyStagedScriptUiOps(const ScriptWorldContextAdapter& ctx,
                                                      WorldMetaState& targetMeta) noexcept {
    StagedUiTransaction localTx(allocator);
    Result<void> prep = PrepareStagedScriptUiOps(ctx, targetMeta, localTx);
    if (prep.IsErr()) {
        return prep;
    }
    return CommitStagedUiTransaction(localTx, targetMeta);
}

#if defined(NOVA_RUNTIME2D_HAS_UI) && (NOVA_RUNTIME2D_HAS_UI == 1)
Result<ui::UiChatLogStats> QueryScriptUiChatLogStats(const Runtime2DApp& app, StringView chatId) noexcept {
    if (!app.IsInitialized() || chatId.IsEmpty()) {
        return Result<ui::UiChatLogStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    Runtime2DAppImpl* owner = LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<ui::UiChatLogStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    PruneStaleScriptUiVirtualLists(owner);
    const ScriptChatLogSlot* slot = FindLiveScriptChatLogConst(FindScriptUiSidecar(owner), owner->activeWorldKey, chatId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return Result<ui::UiChatLogStats>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    return Result<ui::UiChatLogStats>::Success(slot->controller.GetStats());
}

Result<ui::UiVirtualListRange> QueryScriptUiChatLogRange(const Runtime2DApp& app, StringView chatId) noexcept {
    if (!app.IsInitialized() || chatId.IsEmpty()) {
        return Result<ui::UiVirtualListRange>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    Runtime2DAppImpl* owner = LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<ui::UiVirtualListRange>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    PruneStaleScriptUiVirtualLists(owner);
    const ScriptChatLogSlot* slot = FindLiveScriptChatLogConst(FindScriptUiSidecar(owner), owner->activeWorldKey, chatId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return Result<ui::UiVirtualListRange>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    return Result<ui::UiVirtualListRange>::Success(slot->controller.GetVirtualListRange());
}

Result<ui::UiChatMessage> QueryScriptUiChatMessage(const Runtime2DApp& app, StringView chatId,
                                                   uint32_t filteredIndex) noexcept {
    if (!app.IsInitialized() || chatId.IsEmpty()) {
        return Result<ui::UiChatMessage>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    Runtime2DAppImpl* owner = LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<ui::UiChatMessage>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    PruneStaleScriptUiVirtualLists(owner);
    const ScriptChatLogSlot* slot = FindLiveScriptChatLogConst(FindScriptUiSidecar(owner), owner->activeWorldKey, chatId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return Result<ui::UiChatMessage>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    const ui::UiChatMessage* msg = slot->controller.GetFilteredMessage(filteredIndex);
    if (msg == nullptr) {
        return Result<ui::UiChatMessage>::Failure(
            MakeRuntimeError(ErrorCode::NotFound, "script chat message index out of range", 18u));
    }
    return Result<ui::UiChatMessage>::Success(*msg);
}

Result<bool> RecallScriptUiChatHistoryPrev(Runtime2DApp& app, StringView chatId, StringView currentInput,
                                           ui::UiFixedText<256>& outText) noexcept {
    if (!app.IsInitialized() || chatId.IsEmpty()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    Runtime2DAppImpl* owner = LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    PruneStaleScriptUiVirtualLists(owner);
    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(owner), owner->activeWorldKey, chatId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    return Result<bool>::Success(slot->controller.RecallPrevHistory(currentInput, outText));
}

Result<bool> RecallScriptUiChatHistoryNext(Runtime2DApp& app, StringView chatId,
                                           ui::UiFixedText<256>& outText) noexcept {
    if (!app.IsInitialized() || chatId.IsEmpty()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    Runtime2DAppImpl* owner = LookupScriptUiBridgeHostByRenderer(app.Renderer());
    if (owner == nullptr) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    PruneStaleScriptUiVirtualLists(owner);
    ScriptChatLogSlot* slot = FindLiveScriptChatLog(FindScriptUiSidecar(owner), owner->activeWorldKey, chatId);
    if (slot == nullptr || !slot->controller.IsInitialized()) {
        return Result<bool>::Failure(MakeRuntimeError(ErrorCode::NotFound, "script chat log not found", 18u));
    }
    return Result<bool>::Success(slot->controller.RecallNextHistory(outText));
}
#endif

} // namespace nova::runtime2d
