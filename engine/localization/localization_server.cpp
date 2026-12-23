#include "localization_server.hpp"
#include "locale_state.hpp"

#include <string.h>
#include <utility>

namespace nova::i18n {
namespace {

Error ServerError(ErrorCode code, const char* message, uint32_t position = 0) {
    return Error{code, StringView("LocalizationServer"), StringView(message), position};
}

StringView ExtractLanguage(StringView tag) noexcept {
    for (size_t i = 0; i < tag.Size(); ++i) {
        if (tag[i] == '-') {
            return tag.Substr(0, i);
        }
    }
    return tag;
}

bool AppendCString(char* destination, size_t capacity, StringView text) noexcept {
    if (!destination || capacity == 0) {
        return false;
    }
    const size_t length = text.Size() < capacity - 1 ? text.Size() : capacity - 1;
    if (length != 0 && text.Data() != nullptr) {
        memcpy(destination, text.Data(), length);
    }
    destination[length] = '\0';
    return length != 0;
}

Error Describe(LocaleState& state, Error error, StringView key, StringView locale, uint32_t line) noexcept {
    if (!state.quarantined) {
        auto& failure = state.failure;
        failure = {};
        failure.primary = error;
        failure.line = line;
        AppendCString(failure.key, sizeof(failure.key), key);
        AppendCString(failure.locale, sizeof(failure.locale), locale);
    }
    return error;
}

bool AppendHex64(String& out, uint64_t value) noexcept {
    static const char* digits = "0123456789abcdef";
    char buffer[17]{};
    for (int i = 15; i >= 0; --i) {
        buffer[i] = digits[value & 0xFu];
        value >>= 4;
    }
    return out.TryAppend(StringView(buffer, 16));
}

bool ParseHex64(StringView text, uint64_t& out) noexcept {
    if (text.Size() != 16) {
        return false;
    }
    out = 0;
    for (size_t i = 0; i < 16; ++i) {
        const char c = text[i];
        uint64_t digit = 0;
        if (c >= '0' && c <= '9') {
            digit = static_cast<uint64_t>(c - '0');
        } else if (c >= 'a' && c <= 'f') {
            digit = static_cast<uint64_t>(c - 'a' + 10);
        } else if (c >= 'A' && c <= 'F') {
            digit = static_cast<uint64_t>(c - 'A' + 10);
        } else {
            return false;
        }
        out = (out << 4) | digit;
    }
    return true;
}

bool DecodeUtf8(StringView text, size_t& pos, uint32_t& outCodePoint, size_t& outStart) noexcept {
    outStart = pos;
    if (pos >= text.Size()) {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(text[pos]);
    if (first < 0x80) {
        outCodePoint = first;
        ++pos;
        return true;
    }
    size_t length = 0;
    uint32_t value = 0;
    if ((first & 0xE0u) == 0xC0u) {
        length = 2;
        value = first & 0x1Fu;
    } else if ((first & 0xF0u) == 0xE0u) {
        length = 3;
        value = first & 0x0Fu;
    } else if ((first & 0xF8u) == 0xF0u) {
        length = 4;
        value = first & 0x07u;
    } else {
        return false;
    }
    if (length > text.Size() - pos) {
        return false;
    }
    for (size_t i = 1; i < length; ++i) {
        const unsigned char continuation = static_cast<unsigned char>(text[pos + i]);
        if ((continuation & 0xC0u) != 0x80u) {
            return false;
        }
        value = (value << 6) | (continuation & 0x3Fu);
    }
    outCodePoint = value;
    pos += length;
    return true;
}

bool AppendCodePoint(String& out, uint32_t codePoint) noexcept {
    char buffer[4]{};
    size_t length = 0;
    if (codePoint <= 0x7Fu) {
        buffer[0] = static_cast<char>(codePoint);
        length = 1;
    } else if (codePoint <= 0x7FFu) {
        buffer[0] = static_cast<char>(0xC0u | (codePoint >> 6));
        buffer[1] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
        length = 2;
    } else if (codePoint <= 0xFFFFu) {
        buffer[0] = static_cast<char>(0xE0u | (codePoint >> 12));
        buffer[1] = static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu));
        buffer[2] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
        length = 3;
    } else if (codePoint <= 0x10FFFFu) {
        buffer[0] = static_cast<char>(0xF0u | (codePoint >> 18));
        buffer[1] = static_cast<char>(0x80u | ((codePoint >> 12) & 0x3Fu));
        buffer[2] = static_cast<char>(0x80u | ((codePoint >> 6) & 0x3Fu));
        buffer[3] = static_cast<char>(0x80u | (codePoint & 0x3Fu));
        length = 4;
    } else {
        return false;
    }
    return out.TryAppend(StringView(buffer, length));
}

// ASCII letter -> accented UTF-8 variant for pseudo-localization.
const char* AccentAscii(char c, size_t& outLength) noexcept {
    switch (c) {
        case 'a': outLength = 2; return "\xC3\xA5"; // å
        case 'b': outLength = 2; return "\xC6\x80"; // ƀ
        case 'c': outLength = 2; return "\xC3\xA7"; // ç
        case 'd': outLength = 2; return "\xC4\x8F"; // ď
        case 'e': outLength = 2; return "\xC3\xA9"; // é
        case 'f': outLength = 2; return "\xC6\x92"; // ƒ
        case 'g': outLength = 2; return "\xC4\x9F"; // ğ
        case 'h': outLength = 2; return "\xC4\xA5"; // ĥ
        case 'i': outLength = 2; return "\xC3\xAE"; // î
        case 'j': outLength = 2; return "\xC4\xB5"; // ĵ
        case 'k': outLength = 2; return "\xC4\xB7"; // ķ
        case 'l': outLength = 2; return "\xC4\xBA"; // ĺ
        case 'm': outLength = 2; return "\xC9\xB1"; // ɱ
        case 'n': outLength = 2; return "\xC3\xB1"; // ñ
        case 'o': outLength = 2; return "\xC3\xB6"; // ö
        case 'p': outLength = 2; return "\xC3\xBE"; // þ
        case 'q': outLength = 2; return "\xC9\x8B"; // ɋ
        case 'r': outLength = 2; return "\xC5\x95"; // ŕ
        case 's': outLength = 2; return "\xC5\xA1"; // š
        case 't': outLength = 2; return "\xC5\xA3"; // ţ
        case 'u': outLength = 2; return "\xC3\xBC"; // ü
        case 'v': outLength = 3; return "\xE1\xB9\xBD"; // ṽ
        case 'w': outLength = 2; return "\xC5\xB5"; // ŵ
        case 'x': outLength = 3; return "\xE1\xBA\x8B"; // ẋ
        case 'y': outLength = 2; return "\xC3\xBD"; // ý
        case 'z': outLength = 2; return "\xC5\xBE"; // ž
        case 'A': outLength = 2; return "\xC3\x85"; // Å
        case 'B': outLength = 2; return "\xC6\x81"; // Ɓ
        case 'C': outLength = 2; return "\xC3\x87"; // Ç
        case 'D': outLength = 2; return "\xC4\x8E"; // Ď
        case 'E': outLength = 2; return "\xC3\x89"; // É
        case 'F': outLength = 2; return "\xC6\x91"; // Ƒ
        case 'G': outLength = 2; return "\xC4\x9E"; // Ğ
        case 'H': outLength = 2; return "\xC4\xA4"; // Ĥ
        case 'I': outLength = 2; return "\xC3\x8E"; // Î
        case 'J': outLength = 2; return "\xC4\xB4"; // Ĵ
        case 'K': outLength = 2; return "\xC4\xB6"; // Ķ
        case 'L': outLength = 2; return "\xC4\xB9"; // Ĺ
        case 'M': outLength = 2; return "\xC9\xB1"; // Ɓ? reuse ɱ
        case 'N': outLength = 2; return "\xC3\x91"; // Ñ
        case 'O': outLength = 2; return "\xC3\x96"; // Ö
        case 'P': outLength = 2; return "\xC3\x9E"; // Þ
        case 'Q': outLength = 2; return "\xC9\x8A"; // Ɋ
        case 'R': outLength = 2; return "\xC5\x94"; // Ŕ
        case 'S': outLength = 2; return "\xC5\xA0"; // Š
        case 'T': outLength = 2; return "\xC5\xA2"; // Ţ
        case 'U': outLength = 2; return "\xC3\x9C"; // Ü
        case 'V': outLength = 3; return "\xE1\xB9\xBC"; // Ṽ
        case 'W': outLength = 2; return "\xC5\xB4"; // Ŵ
        case 'X': outLength = 3; return "\xE1\xBA\x8A"; // Ẋ
        case 'Y': outLength = 2; return "\xC3\x9D"; // Ý
        case 'Z': outLength = 2; return "\xC5\xBD"; // Ž
        default: outLength = 0; return nullptr;
    }
}

bool ParseSerializedPreferences(StringView persisted, StringView& ui, StringView& voice, StringView& region,
                                const char*& reason) noexcept {
    reason = "malformed";
    if (persisted.Size() < 32 || persisted.Size() > 512) {
        return false;
    }
    const StringView versionPrefix("nova.locale.prefs.");
    if (!persisted.StartsWith(versionPrefix)) {
        return false;
    }
    size_t pos = 0;
    while (pos < persisted.Size() && persisted[pos] != '\n') {
        ++pos;
    }
    if (pos >= persisted.Size()) {
        return false;
    }
    const StringView versionLine = persisted.Substr(0, pos);
    if (versionLine != StringView("nova.locale.prefs.v1")) {
        reason = "version";
        return false;
    }
    const size_t payloadEnd = pos + 1;
    if (persisted[persisted.Size() - 1] != '\n') {
        return false;
    }
    size_t checksumLineStart = persisted.Size() - 1;
    while (checksumLineStart > payloadEnd && persisted[checksumLineStart - 1] != '\n') {
        --checksumLineStart;
    }
    const StringView checksumLine = persisted.Substr(checksumLineStart, persisted.Size() - 1 - checksumLineStart);
    if (!checksumLine.StartsWith(StringView("checksum="))) {
        return false;
    }
    uint64_t declaredChecksum = 0;
    if (!ParseHex64(checksumLine.Substr(9, checksumLine.Size() - 9), declaredChecksum)) {
        return false;
    }
    const StringView payload = persisted.Substr(0, checksumLineStart);
    const uint64_t computedChecksum = Fnv1a64(payload.Data(), payload.Size());
    if (computedChecksum != declaredChecksum) {
        reason = "checksum";
        return false;
    }
    bool hasUi = false;
    bool hasVoice = false;
    bool hasRegion = false;
    size_t cursor = payloadEnd;
    while (cursor < payload.Size()) {
        size_t lineEnd = cursor;
        while (lineEnd < payload.Size() && payload[lineEnd] != '\n') {
            ++lineEnd;
        }
        if (lineEnd >= payload.Size()) {
            return false;
        }
        const StringView line = payload.Substr(cursor, lineEnd - cursor);
        cursor = lineEnd + 1;
        if (line.StartsWith(StringView("ui="))) {
            if (hasUi) return false;
            ui = line.Substr(3, line.Size() - 3);
            hasUi = true;
        } else if (line.StartsWith(StringView("voice="))) {
            if (hasVoice) return false;
            voice = line.Substr(6, line.Size() - 6);
            hasVoice = true;
        } else if (line.StartsWith(StringView("region="))) {
            if (hasRegion) return false;
            region = line.Substr(7, line.Size() - 7);
            hasRegion = true;
        } else {
            return false;
        }
    }
    if (!hasUi || !hasVoice || !hasRegion) {
        return false;
    }
    reason = "none";
    return true;
}

} // namespace

// ---------------------------------------------------------------------------
// LocalePointerGate
// ---------------------------------------------------------------------------
void LocalePointerGate::Reset() noexcept {
    if (m_dispatchBlocked) return;
    m_button.Clear();
    m_clicked.Clear();
    m_active = false;
    m_pointerId = 0;
    m_generation = 0;
    m_currentGeneration = 0;
    m_canceledPointerId = 0;
    m_cancellations = 0;
    m_acceptedClicks = 0;
    m_staleRejects = 0;
    m_canceledReleaseRejects = 0;
}

Result<void> LocalePointerGate::PointerDown(uint32_t pointerId, uint64_t interactionGeneration,
                                            StringView buttonId) noexcept {
    if (m_dispatchBlocked) return ServerError(ErrorCode::InvalidState, "locale dispatch blocked");
    if (m_active) {
        return ServerError(ErrorCode::InvalidState, "pointer press already active");
    }
    if (pointerId == 0 || buttonId.IsEmpty()) {
        return ServerError(ErrorCode::InvalidArgument, "invalid pointer press");
    }
    if (!m_button.TryAssign(buttonId)) {
        return ServerError(ErrorCode::OutOfMemory, "pointer button storage");
    }
    m_active = true;
    m_pointerId = pointerId;
    m_generation = interactionGeneration;
    return Result<void>::Success();
}

PointerReleaseResult LocalePointerGate::PointerUp(uint32_t pointerId, uint64_t interactionGeneration,
                                                  StringView buttonIdAtRelease) noexcept {
    if (m_dispatchBlocked) return PointerReleaseResult::RejectedCanceled;
    (void)buttonIdAtRelease; // captured target owns release routing; stale presses never reroute
    if (m_active) {
        if (pointerId != m_pointerId) {
            ++m_staleRejects;
            return PointerReleaseResult::RejectedPointerMismatch;
        }
        if (interactionGeneration != m_generation) {
            ++m_staleRejects;
            return PointerReleaseResult::RejectedStaleGeneration;
        }
        (void)m_clicked.TryAssign(m_button.View());
        ++m_acceptedClicks;
        m_active = false;
        m_pointerId = 0;
        return PointerReleaseResult::Clicked;
    }
    if (pointerId != 0 && pointerId == m_canceledPointerId) {
        ++m_canceledReleaseRejects;
        return PointerReleaseResult::RejectedCanceled;
    }
    if (interactionGeneration != m_currentGeneration) {
        ++m_staleRejects;
        return PointerReleaseResult::RejectedStaleGeneration;
    }
    return PointerReleaseResult::NoActivePress;
}

bool LocalePointerGate::InvalidateForGeneration(uint64_t newGeneration) noexcept {
    bool canceled = false;
    if (m_active) {
        m_canceledPointerId = m_pointerId;
        m_active = false;
        m_pointerId = 0;
        ++m_cancellations;
        canceled = true;
    }
    m_currentGeneration = newGeneration;
    return canceled;
}

// ---------------------------------------------------------------------------
// LOC-03: pseudo-localization / overflow / complex text capabilities
// ---------------------------------------------------------------------------
Result<String> PseudoLocalize(AllocatorContext allocator, StringView source, const PseudoLocaleConfig& config,
                              PseudoLocalizationReport* outReport) noexcept {
    if (!allocator.IsValid()) {
        return ServerError(ErrorCode::InvalidState, "allocator unavailable");
    }
    if (config.expansionPercent > 100) {
        return ServerError(ErrorCode::InvalidArgument, "pseudo expansion percent out of range");
    }
    constexpr size_t kMaxPseudoSourceBytes = 65536u;
    if (source.Size() > kMaxPseudoSourceBytes) {
        return ServerError(ErrorCode::SizeOverflow, "pseudo source too large");
    }
    if (!ValidateUtf8(source.Data(), source.Size()).IsValid()) {
        return ServerError(ErrorCode::InvalidEncoding, "invalid UTF-8 in pseudo source");
    }
    uint32_t sourceCodePoints = 0;
    {
        size_t pos = 0;
        while (pos < source.Size()) {
            uint32_t codePoint = 0;
            size_t start = 0;
            if (!DecodeUtf8(source, pos, codePoint, start)) {
                return ServerError(ErrorCode::InvalidEncoding, "invalid UTF-8 in pseudo source");
            }
            ++sourceCodePoints;
        }
    }
    const uint64_t scaled = static_cast<uint64_t>(sourceCodePoints) * (100u + config.expansionPercent);
    const uint64_t targetInner = (scaled + 50u) / 100u;
    String output(allocator);
    if (config.brackets && !output.TryAppend(StringView("[!! "))) {
        return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
    }
    uint32_t innerCount = 0;
    size_t pos = 0;
    while (pos < source.Size()) {
        const char c = source[pos];
        if (c == '{') {
            // Preserve placeholder segments verbatim (do not accent/expand inside).
            size_t end = pos + 1;
            uint32_t depth = 1;
            while (end < source.Size() && depth != 0) {
                if (source[end] == '{') {
                    ++depth;
                } else if (source[end] == '}') {
                    --depth;
                }
                ++end;
            }
            if (depth != 0) {
                end = source.Size();
            }
            size_t scan = pos;
            while (scan < end) {
                uint32_t cp = 0;
                size_t start = 0;
                if (!DecodeUtf8(source, scan, cp, start)) {
                    return ServerError(ErrorCode::InvalidEncoding, "invalid UTF-8 in pseudo source");
                }
                ++innerCount;
            }
            if (!output.TryAppend(source.Substr(pos, end - pos))) {
                return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
            }
            pos = end;
            continue;
        }
        uint32_t codePoint = 0;
        size_t start = 0;
        if (!DecodeUtf8(source, pos, codePoint, start)) {
            return ServerError(ErrorCode::InvalidEncoding, "invalid UTF-8 in pseudo source");
        }
        if (codePoint < 0x80u) {
            size_t accentLength = 0;
            const char* accent = AccentAscii(static_cast<char>(codePoint), accentLength);
            if (accent != nullptr) {
                if (!output.TryAppend(StringView(accent, accentLength))) {
                    return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
                }
                ++innerCount;
                continue;
            }
        }
        if (!AppendCodePoint(output, codePoint)) {
            return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
        }
        ++innerCount;
    }
    while (innerCount < targetInner) {
        char pad = config.padChar;
        if (!output.TryAppend(StringView(&pad, 1))) {
            return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
        }
        ++innerCount;
    }
    if (config.pseudoRtl) {
        // Marks pseudo-RTL direction only; real BiDi/shaping is reported separately.
        if (!AppendCodePoint(output, 0x200Fu)) {
            return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
        }
    }
    if (config.brackets && !output.TryAppend(StringView(" !!]"))) {
        return ServerError(ErrorCode::OutOfMemory, "pseudo output allocation");
    }
    if (outReport != nullptr) {
        outReport->sourceCodePoints = sourceCodePoints;
        outReport->innerCodePoints = innerCount;
        outReport->expansionPercent = config.expansionPercent;
        outReport->brackets = config.brackets;
        outReport->pseudoRtl = config.pseudoRtl;
        outReport->outputCodePoints = innerCount + (config.brackets ? 8u : 0u) + (config.pseudoRtl ? 1u : 0u);
    }
    return Result<String>::Success(std::move(output));
}

OverflowReport DetectTextOverflow(Span<const LayoutBound> bounds, Span<const TextMeasurement> measured,
                                  float epsilon) noexcept {
    OverflowReport report{};
    const size_t count = bounds.Size() < measured.Size() ? bounds.Size() : measured.Size();
    report.checked = static_cast<uint32_t>(count);
    for (size_t i = 0; i < count; ++i) {
        const float overflowX = measured[i].width - bounds[i].width;
        const float overflowY = measured[i].height - bounds[i].height;
        if (!(overflowX <= epsilon) || !(overflowY <= epsilon)) {
            if (report.overflowCount < report.issues.Size()) {
                report.issues[report.overflowCount] =
                    OverflowIssue{static_cast<uint32_t>(i), overflowX > 0.0f ? overflowX : 0.0f,
                                  overflowY > 0.0f ? overflowY : 0.0f};
            }
            ++report.overflowCount;
            if (overflowX > report.maxOverflowX) {
                report.maxOverflowX = overflowX;
            }
            if (overflowY > report.maxOverflowY) {
                report.maxOverflowY = overflowY;
            }
        }
    }
    return report;
}

ComplexTextCapabilities ProbeComplexTextCapabilities(const IComplexTextHost* host) noexcept {
    ComplexTextCapabilities caps{};
    caps.shaping = CapabilityStatus::Unavailable;
    caps.bidi = CapabilityStatus::Unavailable;
    caps.rtlMirroring = CapabilityStatus::Unsupported;
    caps.certified = false;
    if (host == nullptr) {
        return caps;
    }
    bool shapingOk = false;
    bool bidiOk = false;
    if (host->HasShaping()) {
        const StringView backend = host->ShapingBackend();
        if (!backend.IsEmpty()) {
            shapingOk = AppendCString(caps.shapingBackend, sizeof(caps.shapingBackend), backend);
        }
    }
    if (host->HasBidi()) {
        const StringView backend = host->BidiBackend();
        if (!backend.IsEmpty()) {
            bidiOk = AppendCString(caps.bidiBackend, sizeof(caps.bidiBackend), backend);
        }
    }
    caps.shaping = shapingOk ? CapabilityStatus::Supported : CapabilityStatus::Unavailable;
    caps.bidi = bidiOk ? CapabilityStatus::Supported : CapabilityStatus::Unavailable;
    // BiDi support alone does not implement UI mirroring. A backend name
    // supplies neither a callable shaping path nor verified render results.
    return caps;
}

Result<String> ShapeText(AllocatorContext allocator, StringView,
                         const ComplexTextCapabilities&) noexcept {
    if (!allocator.IsValid()) {
        return ServerError(ErrorCode::InvalidState, "allocator unavailable");
    }
    // The report is caller-editable metadata. Never forward unshaped text as a result.
    return ServerError(ErrorCode::UnsupportedPlatform, "complex shaping backend not connected");
}

// ---------------------------------------------------------------------------
// LOC-04: preference serialization
// ---------------------------------------------------------------------------
Result<String> SerializeLocalePreferenceTags(AllocatorContext allocator, StringView uiTag, StringView voiceTag,
                                             StringView regionTag) noexcept {
    if (!allocator.IsValid()) {
        return ServerError(ErrorCode::InvalidState, "allocator unavailable");
    }
    auto ui = ParseLocaleId(allocator, uiTag);
    auto voice = ParseLocaleId(allocator, voiceTag);
    auto region = ParseLocaleId(allocator, regionTag);
    if (!ui || !voice || !region) {
        return ServerError(ErrorCode::InvalidArgument, "invalid locale preference tag");
    }
    String payload(allocator);
    if (!payload.TryAppend(StringView("nova.locale.prefs.v1\n")) ||
        !payload.TryAppend(StringView("ui=")) || !payload.TryAppend(ui.Value().Tag()) ||
        !payload.TryAppend(StringView("\nvoice=")) || !payload.TryAppend(voice.Value().Tag()) ||
        !payload.TryAppend(StringView("\nregion=")) || !payload.TryAppend(region.Value().Tag()) ||
        !payload.TryAppend(StringView("\n"))) {
        return ServerError(ErrorCode::OutOfMemory, "preference payload storage");
    }
    const uint64_t checksum = Fnv1a64(payload.View().Data(), payload.View().Size());
    String output(allocator);
    if (!output.TryAppend(payload.View()) ||
        !output.TryAppend(StringView("checksum="))) {
        return ServerError(ErrorCode::OutOfMemory, "preference output storage");
    }
    if (!AppendHex64(output, checksum) || !output.TryAppend(StringView("\n"))) {
        return ServerError(ErrorCode::OutOfMemory, "preference output storage");
    }
    return Result<String>::Success(std::move(output));
}

// ---------------------------------------------------------------------------
// LocalizationServer
// ---------------------------------------------------------------------------
LocalizationServer::LocalizationServer(AllocatorContext allocator) noexcept
    : m_allocator(allocator), m_graph(allocator), m_pointerGate(allocator) {}

Result<void> LocalizationServer::AddLocaleNode(StringView tag) noexcept {
    return m_graph.AddLocale(tag);
}
Result<void> LocalizationServer::AddFallbackEdge(StringView fromTag, StringView toTag) noexcept {
    return m_graph.AddFallback(fromTag, toTag);
}
Result<void> LocalizationServer::BuildProjectFallbackGraph() noexcept {
    // The project's conventional fallback chain is zh-Hant -> zh-Hans -> en-US.
    // Never invent an edge to an arbitrary locale just because it was loaded first.
    StringView simplified;
    StringView english;
    for (uint32_t i = 0; i < m_graph.NodeCount(); ++i) {
        const StringView tag = m_graph.TagAt(i);
        if (tag == StringView("zh-Hans")) simplified = tag;
        if (tag == StringView("en-US")) english = tag;
    }
    for (uint32_t i = 0; i < m_graph.NodeCount(); ++i) {
        const StringView from = m_graph.TagAt(i);
        const StringView to = from == StringView("zh-Hant") && !simplified.IsEmpty() ? simplified : english;
        if (!to.IsEmpty() && from != to) {
            auto edge = AddFallbackEdge(from, to);
            if (edge.IsErr() && edge.Code() != ErrorCode::AlreadyExists) return edge;
        }
    }
    return BuildFallbackGraph();
}

Result<void> LocalizationServer::BuildFallbackGraph() noexcept {
    return m_graph.Build();
}

const LocalizationServer::TableSlot* LocalizationServer::FindTable(StringView canonicalTag) const noexcept {
    for (uint32_t i = 0; i < kMaxTables; ++i) {
        if (m_tables[i].used && m_tables[i].tag.View() == canonicalTag) {
            return &m_tables[i];
        }
    }
    return nullptr;
}
LocalizationServer::TableSlot* LocalizationServer::FindTable(StringView canonicalTag) noexcept {
    for (uint32_t i = 0; i < kMaxTables; ++i) {
        if (m_tables[i].used && m_tables[i].tag.View() == canonicalTag) {
            return &m_tables[i];
        }
    }
    return nullptr;
}

bool LocalizationServer::ChainHasTable(const Array<String>& chain) const noexcept {
    for (size_t i = 0; i < chain.Size(); ++i) {
        if (FindTable(chain.Data()[i].View()) != nullptr) {
            return true;
        }
    }
    return false;
}

Result<void> LocalizationServer::LoadStringTable(StringView localeTag, StringView content,
                                                 StringTableFormat format) noexcept {
    if (!m_allocator.IsValid()) {
        return ServerError(ErrorCode::InvalidState, "allocator unavailable");
    }
    auto parsed = ParseLocaleId(m_allocator, localeTag);
    if (!parsed) {
        return parsed.GetError();
    }
    if (m_switching || IsQuarantined() || Generation() == UINT64_MAX) {
        return ServerError(ErrorCode::InvalidState, "table publication blocked");
    }
    TableDiagnostic detail{};
    auto candidate = StringTable::ParseDetailed(m_allocator, content, format, detail);
    if (!candidate) {
        auto* state = EnsureState();
        if (state) return Describe(*state, candidate.GetError(), detail.key, parsed.Value().Tag(), detail.line);
        return candidate.GetError();
    }
    if (FindTable(parsed.Value().Tag()) != nullptr) {
        return ServerError(ErrorCode::AlreadyExists, "string table already committed for locale");
    }
    uint32_t slotIndex = kMaxTables;
    for (uint32_t i = 0; i < kMaxTables; ++i) {
        if (!m_tables[i].used) {
            slotIndex = i;
            break;
        }
    }
    if (slotIndex == kMaxTables) {
        return ServerError(ErrorCode::OutOfCapacity, "string table slot capacity");
    }
    TableSlot& slot = m_tables[slotIndex];
    slot.tag = String(m_allocator);
    if (!slot.tag.TryAssign(parsed.Value().Tag())) {
        return ServerError(ErrorCode::OutOfMemory, "string table locale storage");
    }
    if (slotIndex == 0) {
        if (!State() && !candidate.Value().EnsureState()) {
            return ServerError(ErrorCode::OutOfMemory, "locale state allocation");
        }
        slot.table.TransferStateTo(candidate.Value());
    }
    slot.table = std::move(candidate.Value());
    // Tables added later must never shadow the chain of an already issued snapshot.
    State()->visibleFrom[slotIndex] = Generation() + 1;
    slot.used = true;
    ++m_tableCount;
    return Result<void>::Success();
}

bool LocalizationServer::HasStringTable(StringView localeTag) const noexcept {
    auto parsed = ParseLocaleId(m_allocator, localeTag);
    if (!parsed) {
        return false;
    }
    return FindTable(parsed.Value().Tag()) != nullptr;
}

Result<void> LocalizationServer::FillSnapshot(LocaleSnapshot& snapshot, StringView uiTag, StringView voiceTag,
                                              StringView regionTag) noexcept {
    if (!m_graph.IsBuilt()) {
        return ServerError(ErrorCode::InvalidState, "fallback graph not built");
    }
    auto ui = ParseLocaleId(m_allocator, uiTag);
    auto voice = ParseLocaleId(m_allocator, voiceTag);
    auto region = ParseLocaleId(m_allocator, regionTag);
    if (!ui || !voice || !region) {
        return ServerError(ErrorCode::InvalidArgument, "invalid locale tag");
    }
    if (!m_graph.Contains(ui.Value().Tag()) || !m_graph.Contains(voice.Value().Tag()) ||
        !m_graph.Contains(region.Value().Tag())) {
        return ServerError(ErrorCode::NotFound, "locale not registered in fallback graph");
    }
    Array<String> uiChain(m_allocator);
    auto resolved = m_graph.ResolveChain(ui.Value().Tag(), uiChain);
    if (!resolved) {
        return resolved.GetError();
    }
    if (uiChain.Size() > snapshot.uiFallbackChain.Size()) {
        return ServerError(ErrorCode::OutOfCapacity, "fallback chain exceeds snapshot capacity");
    }
    if (!ChainHasTable(uiChain)) {
        return ServerError(ErrorCode::NotFound, "no string table available for locale chain");
    }
    Array<String> voiceChain(m_allocator);
    auto voiceResolved = m_graph.ResolveChain(voice.Value().Tag(), voiceChain);
    if (!voiceResolved) {
        return voiceResolved.GetError();
    }
    Array<String> regionChain(m_allocator);
    auto regionResolved = m_graph.ResolveChain(region.Value().Tag(), regionChain);
    if (!regionResolved) {
        return regionResolved.GetError();
    }
    snapshot.generation = m_current ? m_current->generation + 1 : 1;
    if (m_current && snapshot.generation == 0) {
        return ServerError(ErrorCode::Overflow, "locale generation overflow");
    }
    snapshot.uiFallbackCount = 0;
    for (size_t i = 0; i < uiChain.Size(); ++i) {
        snapshot.uiFallbackChain[snapshot.uiFallbackCount++] = std::move(uiChain.Data()[i]);
    }
    snapshot.uiLocale = std::move(ui.Value());
    snapshot.voiceLocale = std::move(voice.Value());
    snapshot.regionLocale = std::move(region.Value());
    return Result<void>::Success();
}

LocaleState* LocalizationServer::State() const noexcept {
    return m_tables[0].table.State();
}

LocaleState* LocalizationServer::EnsureState() noexcept {
    StringTable& anchor = m_tables[0].table;
    if (!anchor.Allocator().IsValid()) {
        anchor = StringTable(m_allocator);
    }
    return anchor.EnsureState() ? anchor.State() : nullptr;
}

uint64_t LocalizationServer::RequestSequence() const noexcept {
    return State() ? State()->sequence : 0;
}
bool LocalizationServer::IsQuarantined() const noexcept {
    return State() && State()->quarantined;
}
LocaleFailure LocalizationServer::LastFailure() const noexcept {
    return State() ? State()->failure : LocaleFailure{};
}
LocaleCosts LocalizationServer::Costs() const noexcept {
    return State() ? State()->costs : LocaleCosts{};
}

Result<void> LocalizationServer::PublishSnapshot(Shared<const LocaleSnapshot> candidate, uint64_t seq) noexcept {
    LocaleState& state = *State();
    Shared<const LocaleSnapshot> previous = m_current;
    const LocaleSnapshot& oldRef = previous ? *previous : *candidate;
    m_switching = true;
    m_pointerGate.m_dispatchBlocked = 1;
    state.invalidated = false;
    uint32_t prepared = 0;
    uint64_t applied[kMaxConsumers]{};
    for (uint32_t i = 0; i < m_consumerCount; ++i) {
        applied[i] = m_consumers[i].consumer->AppliedGeneration();
    }

    auto abort = [&](Error primary, uint32_t failed) -> Result<void> {
        LocaleFailure failure = state.failure;
        failure.primary = primary;
        failure.owner = failed < m_consumerCount ? m_consumers[failed].owner : 0;
        auto checkRecovery = [&](uint32_t i) {
            auto* checked = state.checked[i];
            Error recovery = checked ? checked->RecoveryError() : Error{};
            if (recovery.IsOk() && m_consumers[i].consumer->AppliedGeneration() != applied[i]) {
                recovery = ServerError(ErrorCode::VersionMismatch, "consumer did not restore generation");
            }
            if (!recovery.IsOk() && failure.recovery.IsOk()) {
                failure.recovery = recovery;
                failure.recoveryOwner = m_consumers[i].owner;
            }
        };
        // A failed Prepare cleans itself up. A failed validation is already
        // in the prepared prefix, including when it is the last participant.
        if (failed == prepared && failed < m_consumerCount) {
            checkRecovery(failed);
        }
        while (prepared != 0) {
            --prepared;
            m_consumers[prepared].consumer->RollbackLocale(oldRef);
            checkRecovery(prepared);
        }
        state.failure = failure;
        state.quarantined = !failure.recovery.IsOk();
        if (state.quarantined) {
            (void)m_pointerGate.InvalidateForGeneration(m_interactionGeneration);
        }
        ++m_rollbackCount;
        m_switching = false;
        m_pointerGate.m_dispatchBlocked = state.quarantined;
        if (state.invalidated) NotifyLayoutRotation();
        return primary;
    };

    for (; prepared < m_consumerCount; ++prepared) {
        auto result = m_consumers[prepared].consumer->PrepareLocale(*candidate, oldRef);
        if (!result) {
            return abort(result.GetError(), prepared);
        }
    }
    for (uint32_t i = 0; i < prepared; ++i) {
        if (state.checked[i]) {
            auto valid = state.checked[i]->ValidateBeforeCommit(*candidate);
            if (!valid) {
                return abort(valid.GetError(), i);
            }
        }
    }
    if (state.sequence != seq || state.invalidated) {
        return abort(ServerError(ErrorCode::Canceled, "stale locale request or surface"), kMaxConsumers);
    }

    // Frozen UI barrier. No allocation, fallible operation or notification
    // between the first consumer exchange and publication of the whole set.
    for (uint32_t i = 0; i < prepared; ++i) {
        m_consumers[i].consumer->CommitLocale(*candidate);
    }
    m_current = std::move(candidate);
    ++m_switchCount;
    ++m_interactionGeneration;
    ++m_layoutRevision;
    (void)m_pointerGate.InvalidateForGeneration(m_interactionGeneration);
    for (uint32_t i = 0; i < kMaxSubscriptions; ++i) {
        SubscriptionSlot& slot = m_subscriptions[i];
        if (slot.active && slot.callback.IsValid()) {
            slot.callback.Invoke(oldRef, *m_current);
        }
    }
    m_pointerGate.m_dispatchBlocked = 0;
    m_switching = false;
    if (state.invalidated) NotifyLayoutRotation();
    return Result<void>::Success();
}

Result<uint64_t> LocalizationServer::BeginLocaleRequest() noexcept {
    if (!m_allocator.IsValid() || m_switching || IsQuarantined()) {
        return ServerError(ErrorCode::InvalidState, "locale publication blocked");
    }
    auto* state = EnsureState();
    if (!state) {
        return ServerError(ErrorCode::OutOfMemory, "locale state allocation");
    }
    if (state->sequence == UINT64_MAX) {
        return ServerError(ErrorCode::Overflow, "locale sequence overflow");
    }
    state->failure = {};
    state->pending = true;
    return ++state->sequence;
}

Result<void> LocalizationServer::CompleteLocales(uint64_t seq, StringView ui, StringView voice,
                                                  StringView region) noexcept {
    if (m_switching || IsQuarantined()) {
        return ServerError(ErrorCode::InvalidState, "locale publication blocked");
    }
    auto* state = State();
    if (!state || !state->pending || state->sequence != seq) {
        return ServerError(ErrorCode::Canceled, "stale locale request");
    }
    state->pending = false;
    if (m_interactionGeneration == UINT64_MAX || m_layoutRevision == UINT64_MAX) {
        return ServerError(ErrorCode::Overflow, "locale revision overflow");
    }
    LocaleSnapshot staging(m_allocator);
    auto filled = FillSnapshot(staging, ui, voice, region);
    if (!filled) {
        state->failure.primary = filled.GetError();
        AppendCString(state->failure.locale, sizeof(state->failure.locale), ui);
        return filled;
    }
    auto candidate = MakeShared<const LocaleSnapshot>(m_allocator, std::move(staging));
    if (!candidate) {
        return ServerError(ErrorCode::OutOfMemory, "snapshot allocation");
    }
    return PublishSnapshot(std::move(candidate), seq);
}

Result<void> LocalizationServer::CompleteLocaleRequest(uint64_t seq, StringView tag,
                                                        const LocaleChangeOptions& options) noexcept {
    return CompleteLocales(seq, tag, m_current && !options.preloadVoicePack ? m_current->voiceLocale.Tag() : tag,
                           m_current ? m_current->regionLocale.Tag() : tag);
}

Result<void> LocalizationServer::SetActiveLocales(StringView ui, StringView voice, StringView region,
                                                  const LocaleChangeOptions&) noexcept {
    auto seq = BeginLocaleRequest();
    if (!seq) return seq.GetError();
    return CompleteLocales(seq.Value(), ui, voice, region);
}

Result<void> LocalizationServer::SetActiveLocale(StringView tag, const LocaleChangeOptions& options) noexcept {
    auto seq = BeginLocaleRequest();
    if (!seq) return seq.GetError();
    return CompleteLocaleRequest(seq.Value(), tag, options);
}

const LocaleId& LocalizationServer::ActiveLocale() const noexcept {
    static const LocaleId empty;
    return m_current ? m_current->uiLocale : empty;
}

uint64_t LocalizationServer::Generation() const noexcept {
    return m_current ? m_current->generation : 0;
}

namespace {
// Canonical typed arguments for a process-local cache only. Length prefixes
// distinguish embedded separators. Oversize values simply bypass this cache.
struct ArgumentKey {
    char bytes[256]{};
    size_t size = 0;
    bool fits = true;

    void Add(const void* data, size_t count) noexcept {
        if (count > sizeof(bytes) - size) {
            fits = false;
        } else if (count) {
            memcpy(bytes + size, data, count);
            size += count;
        }
    }
    void StringPart(StringView text) noexcept {
        const size_t length = text.Size();
        Add(&length, sizeof(length));
        Add(text.Data(), length);
    }

    Result<void> Build(const ArgSchema& schema, Span<const LocArg> args) noexcept {
        if (args.Size() > ArgSchema::kMaxArgs) {
            return ServerError(ErrorCode::OutOfCapacity, "too many arguments");
        }
        const LocArg* sorted[ArgSchema::kMaxArgs]{};
        for (size_t i = 0; i < args.Size(); ++i) {
            const auto& arg = args[i];
            const auto* decl = schema.Find(arg.key);
            const auto type = decl ? decl->type : ArgumentType::Any;
            const bool text = arg.kind == LocArgKind::String;
            if (arg.key.IsEmpty() || arg.kind > LocArgKind::Float64 ||
                (type == ArgumentType::String && !text) || (type == ArgumentType::Number && text) ||
                (type == ArgumentType::Int64 && arg.kind != LocArgKind::Int64) ||
                (type == ArgumentType::Float64 && arg.kind != LocArgKind::Float64) ||
                (arg.kind == LocArgKind::Float64 && !(arg.doubleValue >= -9e15 && arg.doubleValue <= 9e15))) {
                return ServerError(ErrorCode::InvalidArgument, "invalid typed argument", static_cast<uint32_t>(i));
            }
            if (!ValidateUtf8(arg.key.Data(), arg.key.Size()).IsValid() ||
                (text && !ValidateUtf8(arg.text.Data(), arg.text.Size()).IsValid())) {
                return ServerError(ErrorCode::InvalidEncoding, "invalid argument encoding", static_cast<uint32_t>(i));
            }
            size_t j = i;
            while (j > 0) {
                const StringView prior = sorted[j - 1]->key;
                if (prior == arg.key) {
                    return ServerError(ErrorCode::InvalidArgument, "duplicate argument name", static_cast<uint32_t>(i));
                }
                if (prior.Size() < arg.key.Size() ||
                    (prior.Size() == arg.key.Size() && memcmp(prior.Data(), arg.key.Data(), prior.Size()) < 0)) {
                    break;
                }
                sorted[j] = sorted[j - 1];
                --j;
            }
            sorted[j] = &arg;
        }
        for (size_t i = 0; i < args.Size(); ++i) {
            const auto& arg = *sorted[i];
            StringPart(arg.key);
            Add(&arg.kind, sizeof(arg.kind));
            switch (arg.kind) {
                case LocArgKind::String: StringPart(arg.text); break;
                case LocArgKind::Int64: Add(&arg.intValue, sizeof(arg.intValue)); break;
                case LocArgKind::Float64: Add(&arg.doubleValue, sizeof(arg.doubleValue)); break;
            }
        }
        return Result<void>::Success();
    }
};
} // namespace

Result<LocaleMatch> LocalizationServer::Lookup(LocKey key, const LocaleSnapshot* snapshot) const noexcept {
    const LocaleSnapshot* active = snapshot ? snapshot : m_current.Get();
    auto* state = State();
    if (!active || !state || state->quarantined) {
        return ServerError(ErrorCode::InvalidState, "no trusted locale snapshot");
    }
    if (active->uiFallbackCount > active->uiFallbackChain.Size() || key.Size() > StringTable::kMaxKeyBytes) {
        return ServerError(ErrorCode::OutOfCapacity, "locale chain or key exceeds capacity");
    }
    if (key.IsEmpty() || !ValidateUtf8(key.Data(), key.Size()).IsValid()) {
        return ServerError(ErrorCode::InvalidArgument, "invalid lookup key");
    }
    for (uint32_t i = 0; i < active->uiFallbackCount; ++i) {
        const TableSlot* slot = FindTable(active->uiFallbackChain[i].View());
        if (!slot || active->generation < state->visibleFrom[slot - m_tables.Data()]) {
            continue;
        }
        ++state->costs.tableLookups;
        if (auto* entry = slot->table.Find(key)) {
            return LocaleMatch{entry, slot->tag.View(), slot->table.Generation()};
        }
    }
    return ServerError(ErrorCode::NotFound, "missing translation");
}

Result<LocaleMatch> LocalizationServer::ResolveRequired(LocKey key, const LocaleSnapshot* snapshot) const noexcept {
    const auto* active = snapshot ? snapshot : m_current.Get();
    auto match = Lookup(key, active);
    if (!match && State()) {
        return Describe(*State(), match.GetError(), key, active ? active->uiLocale.Tag() : StringView(), 0);
    }
    return match;
}

Result<String> LocalizationServer::FormatMatch(LocaleMatch match, Span<const LocArg> args,
                                               const LocaleSnapshot& snapshot) const noexcept {
    auto& state = *State();
    const auto& entry = *match.entry;
    auto fail = [&](Error error) {
        return Describe(state, error, entry.key.View(), match.locale, entry.sourceLine);
    };
    ArgumentKey encoded;
    auto valid = encoded.Build(entry.schema, args);
    if (!valid) return fail(valid.GetError());
    const StringView ui = snapshot.uiLocale.Tag();
    const StringView region = snapshot.regionLocale.Tag();
    const bool cacheable = encoded.fits && ui.Size() < sizeof(LocaleState::Output::ui) &&
                           region.Size() < sizeof(LocaleState::Output::region);
    // Entries are never replaced in a server. The address is a local token
    // for the exact (source locale, table, full key) found by byte comparison.
    if (cacheable) {
        for (size_t i = 0; i < state.outputs.Size(); ++i) {
            const auto& cached = state.outputs[i];
            if (cached.entry == &entry && cached.version == match.tableVersion &&
                cached.generation == snapshot.generation && StringView(cached.ui) == ui &&
                StringView(cached.region) == region && cached.length == encoded.size &&
                memcmp(cached.arguments, encoded.bytes, encoded.size) == 0) {
                String copy(m_allocator);
                if (!copy.TryAssign(cached.text.View())) {
                    return fail(ServerError(ErrorCode::OutOfMemory, "formatted result copy"));
                }
                ++state.costs.resultHits;
                return Result<String>::Success(std::move(copy));
            }
        }
    }

    const CompiledMessage* program = nullptr;
    for (size_t i = 0; i < state.programs.Size(); ++i) {
        const auto& cached = state.programs[i];
        if (cached.entry == &entry && cached.version == match.tableVersion) {
            ++state.costs.compiledHits;
            program = cached.message.Get();
            break;
        }
    }
    if (!program) {
        ++state.costs.compilations;
        auto compiled = CompiledMessage::Compile(m_allocator, entry.text.View(), &entry.schema);
        if (!compiled) return fail(compiled.GetError());
        auto owned = MakeUnique<CompiledMessage>(m_allocator, std::move(compiled.Value()));
        if (!owned) return fail(ServerError(ErrorCode::OutOfMemory, "compiled message storage"));
        auto& target = state.programs[state.nextProgram++ % state.programs.Size()];
        if (target.entry) ++state.costs.compiledEvictions;
        target = {&entry, match.tableVersion, std::move(owned)};
        program = target.message.Get();
    }
    auto formatted = program->FormatLanguage(ExtractLanguage(match.locale), args, m_allocator);
    if (!formatted) return fail(formatted.GetError());
    if (cacheable && formatted.Value().Size() <= StringTable::kMaxTextBytes) {
        String copy(m_allocator);
        if (copy.TryAssign(formatted.Value().View())) {
            auto& target = state.outputs[state.nextOutput++ % state.outputs.Size()];
            if (target.entry) ++state.costs.resultEvictions;
            target.entry = &entry;
            target.version = match.tableVersion;
            target.generation = snapshot.generation;
            AppendCString(target.ui, sizeof(target.ui), ui);
            AppendCString(target.region, sizeof(target.region), region);
            target.length = encoded.size;
            memcpy(target.arguments, encoded.bytes, encoded.size);
            target.text = std::move(copy);
        }
    }
    return formatted;
}

Result<String> LocalizationServer::FormatRequired(LocKey key, Span<const LocArg> args,
                                                  const LocaleSnapshot* snapshot) const noexcept {
    auto match = ResolveRequired(key, snapshot);
    if (!match) return match.GetError();
    return FormatMatch(match.Value(), args, snapshot ? *snapshot : *m_current);
}

Result<String> LocalizationServer::Format(LocKey key, Span<const LocArg> args,
                                          const LocaleSnapshot* snapshot) const noexcept {
    auto match = Lookup(key, snapshot);
    if (match) return FormatMatch(match.Value(), args, snapshot ? *snapshot : *m_current);
    if (match.Code() != ErrorCode::NotFound) {
        const auto* active = snapshot ? snapshot : m_current.Get();
        if (State()) return Describe(*State(), match.GetError(), key, active ? active->uiLocale.Tag() : StringView(), 0);
        return match.GetError();
    }
    RecordMissingKey(key);
    String result(m_allocator);
    if (m_developmentMode) {
        if (!result.TryAppend(StringView("[MISSING:")) || !result.TryAppend(key) ||
            !result.TryAppend(StringView("]"))) {
            return ServerError(ErrorCode::OutOfMemory, "missing key marker storage");
        }
    } else if (!result.TryAppend(StringView("[MISSING]"))) {
        return ServerError(ErrorCode::OutOfMemory, "missing key marker storage");
    }
    return Result<String>::Success(std::move(result));
}

StringView LocalizationServer::Get(LocKey key, const LocaleSnapshot* snapshot) const noexcept {
    auto match = Lookup(key, snapshot);
    return match ? match.Value().entry->text.View() : StringView();
}

void LocalizationServer::RecordMissingKey(StringView key) const noexcept {
    ++m_missingKeyCount;
    for (uint32_t i = 0; i < m_missingKeySlots; ++i) {
        if (m_missingKeys[i].View() == key) {
            return;
        }
    }
    if (m_missingKeySlots < m_missingKeys.Size()) {
        String& slot = m_missingKeys[m_missingKeySlots];
        slot = String(m_allocator);
        if (!slot.TryAssign(key)) {
            return;
        }
        ++m_missingKeySlots;
        ++m_distinctMissingKeyCount;
    }
}

Result<void> LocalizationServer::AttachConsumer(uint64_t ownerHandle, ILocaleConsumer* consumer) noexcept {
    if (m_switching || IsQuarantined()) {
        return ServerError(ErrorCode::InvalidState, "consumer roster frozen");
    }
    if (ownerHandle == 0 || consumer == nullptr) {
        return ServerError(ErrorCode::InvalidArgument, "invalid locale consumer");
    }
    uint32_t freeIndex = kMaxConsumers;
    for (uint32_t i = 0; i < kMaxConsumers; ++i) {
        if (m_consumers[i].consumer != nullptr &&
            (m_consumers[i].owner == ownerHandle || m_consumers[i].consumer == consumer)) {
            return ServerError(ErrorCode::AlreadyExists, "locale consumer already attached");
        }
        if (m_consumers[i].consumer == nullptr && freeIndex == kMaxConsumers) {
            freeIndex = i;
        }
    }
    if (freeIndex == kMaxConsumers) {
        return ServerError(ErrorCode::OutOfCapacity, "locale consumer capacity");
    }
    m_consumers[freeIndex].owner = ownerHandle;
    m_consumers[freeIndex].consumer = consumer;
    ++m_consumerCount;
    return Result<void>::Success();
}

Result<void> LocalizationServer::AttachCheckedConsumer(uint64_t owner, ICheckedLocaleConsumer* consumer) noexcept {
    if (!EnsureState()) return ServerError(ErrorCode::OutOfMemory, "locale state allocation");
    auto result = AttachConsumer(owner, consumer);
    if (result) State()->checked[m_consumerCount - 1] = consumer;
    return result;
}

void LocalizationServer::DetachConsumer(uint64_t ownerHandle) noexcept {
    if (m_switching) return;
    auto* state = State();
    for (uint32_t i = 0; i < m_consumerCount; ++i) {
        if (m_consumers[i].owner != ownerHandle) continue;
        // Keep registration order even if a hole is followed by a re-attach.
        for (uint32_t j = i + 1; j < m_consumerCount; ++j) {
            m_consumers[j - 1] = m_consumers[j];
            if (state) state->checked[j - 1] = state->checked[j];
        }
        m_consumers[--m_consumerCount] = {};
        if (state) state->checked[m_consumerCount] = nullptr;
        return;
    }
}

SubscriptionHandle LocalizationServer::Subscribe(
    uint64_t ownerHandle, Callback<void(const LocaleSnapshot&, const LocaleSnapshot&)> callback) noexcept {
    if (m_switching || IsQuarantined() || ownerHandle == 0 || !callback.IsValid()) {
        return SubscriptionHandle{};
    }
    for (uint32_t i = 0; i < kMaxSubscriptions; ++i) {
        SubscriptionSlot& slot = m_subscriptions[i];
        if (!slot.active) {
            slot.owner = ownerHandle;
            slot.generation = ++m_subscriptionGeneration;
            if (slot.generation == 0) {
                slot.generation = ++m_subscriptionGeneration;
            }
            slot.callback = std::move(callback);
            slot.active = true;
            SubscriptionHandle handle{};
            handle.index = i;
            handle.generation = slot.generation;
            return handle;
        }
    }
    return SubscriptionHandle{};
}

Result<void> LocalizationServer::Unsubscribe(SubscriptionHandle handle) noexcept {
    if (m_switching) return ServerError(ErrorCode::InvalidState, "subscription roster frozen");
    if (!handle.IsValid() || handle.index >= kMaxSubscriptions) {
        return ServerError(ErrorCode::InvalidHandle, "invalid subscription handle");
    }
    SubscriptionSlot& slot = m_subscriptions[handle.index];
    if (!slot.active || slot.generation != handle.generation) {
        return ServerError(ErrorCode::NotFound, "subscription not found");
    }
    slot.active = false;
    slot.owner = 0;
    slot.callback.Reset();
    return Result<void>::Success();
}

void LocalizationServer::NotifyLayoutRotation() noexcept {
    if (m_switching) {
        State()->invalidated = true;
        return;
    }
    if (IsQuarantined()) return;
    ++m_layoutRevision;
    ++m_interactionGeneration;
    ++m_layoutRotationCount;
    (void)m_pointerGate.InvalidateForGeneration(m_interactionGeneration);
}

Result<String> LocalizationServer::SaveLocalePreferences() const noexcept {
    if (!m_current) {
        return ServerError(ErrorCode::InvalidState, "no active locale snapshot");
    }
    return SerializeLocalePreferenceTags(m_allocator, m_current->uiLocale.Tag(), m_current->voiceLocale.Tag(),
                                         m_current->regionLocale.Tag());
}

Result<void> LocalizationServer::ApplyFallbackLocale(StringView fallbackLocaleTag,
                                                     LocaleRestoreReport& report) noexcept {
    auto tryTag = [&](StringView tag) noexcept -> bool {
        auto parsed = ParseLocaleId(m_allocator, tag);
        if (!parsed) {
            return false;
        }
        if (!m_graph.IsBuilt() || !m_graph.Contains(parsed.Value().Tag())) {
            return false;
        }
        Array<String> chain(m_allocator);
        if (!m_graph.ResolveChain(parsed.Value().Tag(), chain) || !ChainHasTable(chain)) {
            return false;
        }
        auto status = SetActiveLocales(parsed.Value().Tag(), parsed.Value().Tag(), parsed.Value().Tag(), {});
        return status.IsOk();
    };
    if (tryTag(fallbackLocaleTag)) {
        report.fallbackUsed = true;
        report.generation = Generation();
        return Result<void>::Success();
    }
    for (uint32_t i = 0; i < kMaxTables; ++i) {
        if (m_tables[i].used && tryTag(m_tables[i].tag.View())) {
            report.fallbackUsed = true;
            report.generation = Generation();
            return Result<void>::Success();
        }
    }
    return ServerError(ErrorCode::NotFound, "no available locale for fallback");
}

Result<LocaleRestoreReport> LocalizationServer::RestoreLocalePreferences(StringView persisted,
                                                                         StringView fallbackLocaleTag) noexcept {
    if (!m_allocator.IsValid()) {
        return ServerError(ErrorCode::InvalidState, "allocator unavailable");
    }
    LocaleRestoreReport report{};
    StringView uiTag;
    StringView voiceTag;
    StringView regionTag;
    const char* reason = "malformed";
    bool parsed = ParseSerializedPreferences(persisted, uiTag, voiceTag, regionTag, reason);
    if (parsed) {
        auto ui = ParseLocaleId(m_allocator, uiTag);
        auto voice = ParseLocaleId(m_allocator, voiceTag);
        auto region = ParseLocaleId(m_allocator, regionTag);
        if (!ui || !voice || !region) {
            reason = "invalid-locale";
        } else if (!m_graph.IsBuilt() || !m_graph.Contains(ui.Value().Tag()) ||
                   !m_graph.Contains(voice.Value().Tag()) || !m_graph.Contains(region.Value().Tag())) {
            reason = "unknown-locale";
        } else {
            report.preferredCount = 3;
            Array<String> chain(m_allocator);
            if (!m_graph.ResolveChain(ui.Value().Tag(), chain) || !ChainHasTable(chain)) {
                reason = "unknown-locale";
            } else {
                auto published = SetActiveLocales(ui.Value().Tag(), voice.Value().Tag(), region.Value().Tag(), {});
                if (published.IsOk()) {
                    report.restored = true;
                    report.fallbackUsed = false;
                    report.reason = "none";
                    report.generation = Generation();
                    return Result<LocaleRestoreReport>::Success(std::move(report));
                }
                reason = "publish-failed";
            }
        }
    }
    report.restored = false;
    report.fallbackUsed = true;
    report.reason = reason;
    auto fallback = ApplyFallbackLocale(fallbackLocaleTag, report);
    if (!fallback) {
        return fallback.GetError();
    }
    report.fallbackUsed = true;
    report.generation = Generation();
    return Result<LocaleRestoreReport>::Success(std::move(report));
}

} // namespace nova::i18n
