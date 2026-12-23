#define NOVA_UI_INTERNAL_BRIDGE 1
#include "rmlui_bridge_private.h"

namespace nova::ui {

namespace detail {

#if defined(NOVA_SHIPPING) && NOVA_SHIPPING
Error MakeUiErrorCode(ErrorCode code, uint32_t position) noexcept {
    return Error{code, StringView{}, StringView{}, position};
}
#else
Error MakeUiError(ErrorCode code, const char* message, uint32_t position) noexcept {
    return Error{code, StringView("UI.System"), StringView(message), position};
}
#endif

uint64_t EncodeBridgeHandle(uint32_t slotIndex, uint32_t generation) noexcept {
    return (static_cast<uint64_t>(generation & kHandleGenMask) << kHandleGenShift) |
           static_cast<uint64_t>((slotIndex + 1u) & kHandleSlotMask);
}

bool DecodeBridgeHandle(uintptr_t handle, uint32_t maxSlots, uint32_t& outSlotIndex,
                        uint32_t& outGeneration) noexcept {
    const uint64_t raw = static_cast<uint64_t>(handle);
    if (raw == 0u || raw > 0xFFFFFFFFu) {
        return false;
    }
    const uint32_t oneBasedSlot = static_cast<uint32_t>(raw) & kHandleSlotMask;
    const uint32_t gen = (static_cast<uint32_t>(raw) >> kHandleGenShift) & kHandleGenMask;
    if (oneBasedSlot == 0u || oneBasedSlot > maxSlots || gen == 0u) {
        return false;
    }
    outSlotIndex = oneBasedSlot - 1u;
    outGeneration = gen;
    return true;
}

uint32_t BumpGen20(uint32_t gen) noexcept {
    const uint32_t next = (gen + 1u) & kHandleGenMask;
    return next == 0u ? 1u : next;
}

uint32_t HashStringView32(StringView view) noexcept {
    if (view.IsEmpty()) {
        return 1u;
    }
    const uint32_t h = static_cast<uint32_t>(Hash64(view.Data(), view.Size(), UINT64_C(0x55495354)));
    return h == 0u ? 1u : h;
}

int32_t RoundToInt32(float v) noexcept {
    if (!std::isfinite(v)) {
        return 0;
    }
    if (v >= 2147483520.0f) {
        return 2147483520;
    }
    if (v <= -2147483520.0f) {
        return -2147483520;
    }
    return static_cast<int32_t>(floorf(v + 0.5f));
}

uint64_t AlignUpU64(uint64_t value, uint64_t alignment) noexcept {
    if (alignment <= 1u) {
        return value;
    }
    const uint64_t mask = alignment - 1u;
    if (value > UINT64_MAX - mask) {
        return UINT64_MAX & ~mask;
    }
    return (value + mask) & ~mask;
}

Rml::String ToRmlStringSafe(StringView view) {
    if (view.Data() == nullptr || view.Size() == 0u) {
        return Rml::String();
    }
    return Rml::String(view.Data(), view.Size());
}

bool ResizeBytes(Array<uint8_t>& arr, size_t count) noexcept {
    if (!arr.Reserve(count)) {
        return false;
    }
    while (arr.Size() > count) {
        arr.PopBack();
    }
    while (arr.Size() < count) {
        if (!arr.TryPushBack(0u)) {
            return false;
        }
    }
    return true;
}

namespace {

[[nodiscard]] char ToLowerAscii(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

[[nodiscard]] bool StartsWithAsciiCi(const char* data, size_t len, size_t pos, const char* lit, size_t litLen) noexcept {
    if (pos > len || len - pos < litLen) {
        return false;
    }
    for (size_t i = 0u; i < litLen; ++i) {
        if (ToLowerAscii(data[pos + i]) != lit[i]) {
            return false;
        }
    }
    return true;
}

[[nodiscard]] bool IsTagBoundaryChar(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '/' || c == '>';
}

[[nodiscard]] bool FindTagCloseQuoteAware(const char* data, size_t len, size_t start, size_t& outEnd) noexcept {
    bool inQuote = false;
    char qChar = '\0';
    for (size_t i = start; i < len; ++i) {
        const char c = data[i];
        if (inQuote) {
            if (c == qChar) {
                inQuote = false;
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            inQuote = true;
            qChar = c;
            continue;
        }
        if (c == '>') {
            outEnd = i;
            return true;
        }
    }
    return false;
}

[[nodiscard]] bool HasPathTraversalSegment(StringView p) noexcept {
    size_t pos = 0u;
    while (pos < p.Size()) {
        size_t next = pos;
        while (next < p.Size() && p.Data()[next] != '/' && p.Data()[next] != '\\') {
            ++next;
        }
        if (next - pos == 2u && p.Data()[pos] == '.' && p.Data()[pos + 1u] == '.') {
            return true;
        }
        pos = next + 1u;
    }
    return false;
}

} // namespace

// Strict structural RCSS validator used before replacing live documents or themes (UI-02, FONT-06).
bool ValidateRcssSyntax(StringView rcss) noexcept {
    if (rcss.IsEmpty()) {
        return false;
    }
    int32_t braceDepth = 0;
    bool inComment = false;
    bool inQuote = false;
    char quoteChar = '\0';
    bool hasRule = false;
    bool sawColonInDecl = false;
    bool sawTokenInDecl = false;

    const char* data = rcss.Data();
    const size_t len = rcss.Size();
    for (size_t i = 0; i < len; ++i) {
        const char c = data[i];
        if (inComment) {
            if (c == '*' && i + 1u < len && data[i + 1u] == '/') {
                inComment = false;
                ++i;
            }
            continue;
        }
        if (inQuote) {
            if (c == '\\' && i + 1u < len) {
                ++i;
                continue;
            }
            if (c == quoteChar) {
                inQuote = false;
            }
            continue;
        }
        if (c == '/' && i + 1u < len && data[i + 1u] == '*') {
            inComment = true;
            ++i;
            continue;
        }
        if (c == '"' || c == '\'') {
            inQuote = true;
            quoteChar = c;
            if (braceDepth > 0) {
                sawTokenInDecl = true;
            }
            continue;
        }
        if (c == '{') {
            ++braceDepth;
            hasRule = true;
            sawColonInDecl = false;
            sawTokenInDecl = false;
        } else if (c == '}') {
            if (braceDepth <= 0) {
                return false;
            }
            if (sawTokenInDecl && !sawColonInDecl) {
                return false;
            }
            --braceDepth;
            sawColonInDecl = false;
            sawTokenInDecl = false;
        } else if (braceDepth > 0) {
            if (c == ':') {
                sawColonInDecl = true;
            } else if (c == ';') {
                if (sawTokenInDecl && !sawColonInDecl) {
                    return false;
                }
                sawColonInDecl = false;
                sawTokenInDecl = false;
            } else if (c != ' ' && c != '\t' && c != '\r' && c != '\n') {
                sawTokenInDecl = true;
            }
        }
    }
    return !inComment && !inQuote && braceDepth == 0 && hasRule;
}

bool ExtractLinkedRcssHrefs(StringView rml, Array<UiFixedText<128>>& outHrefs) noexcept {
    const char* data = rml.Data();
    const size_t len = rml.Size();
    size_t pos = 0u;
    while (pos + 5u < len) {
        if (data[pos] == '<' && StartsWithAsciiCi(data, len, pos, "<link", 5u) &&
            IsTagBoundaryChar(data[pos + 5u])) {
            size_t end = 0u;
            if (!FindTagCloseQuoteAware(data, len, pos + 5u, end)) {
                return false;
            }
            const StringView tag(data + pos, end - pos + 1u);
            bool inQuote = false;
            char qChar = '\0';
            for (size_t k = 5u; k < tag.Size(); ++k) {
                const char c = tag.Data()[k];
                if (inQuote) {
                    if (c == qChar) {
                        inQuote = false;
                    }
                    continue;
                }
                if (c == '"' || c == '\'') {
                    inQuote = true;
                    qChar = c;
                    continue;
                }
                if (StartsWithAsciiCi(tag.Data(), tag.Size(), k, "href=", 5u) &&
                    (k == 5u || IsTagBoundaryChar(tag.Data()[k - 1u]))) {
                    if (k + 6u >= tag.Size()) {
                        return false;
                    }
                    const char q = tag.Data()[k + 5u];
                    if (q == '"' || q == '\'') {
                        const size_t valStart = k + 6u;
                        size_t valEnd = valStart;
                        while (valEnd < tag.Size() && tag.Data()[valEnd] != q) {
                            ++valEnd;
                        }
                        if (valEnd >= tag.Size()) {
                            return false;
                        }
                        const size_t hrefLen = valEnd - valStart;
                        if (hrefLen > 0u) {
                            if (hrefLen >= 128u) {
                                return false;
                            }
                            UiFixedText<128> href;
                            href.Assign(StringView(tag.Data() + valStart, hrefLen));
                            if (outHrefs.Size() >= outHrefs.Capacity()) {
                                if (!outHrefs.Reserve(outHrefs.Capacity() * 2u + 8u)) {
                                    return false;
                                }
                            }
                            if (!outHrefs.TryPushBack(href)) {
                                return false;
                            }
                        }
                        k = valEnd;
                    }
                }
            }
            pos = end + 1u;
        } else {
            ++pos;
        }
    }
    return true;
}

bool ValidateInlineStyleBlocks(StringView rml) noexcept {
    const char* data = rml.Data();
    const size_t len = rml.Size();
    size_t pos = 0u;
    while (pos + 6u < len) {
        if (data[pos] == '<' && StartsWithAsciiCi(data, len, pos, "<style", 6u) &&
            IsTagBoundaryChar(data[pos + 6u])) {
            size_t openEnd = 0u;
            if (!FindTagCloseQuoteAware(data, len, pos + 6u, openEnd)) {
                return false;
            }
            const size_t bodyStart = openEnd + 1u;
            size_t closePos = bodyStart;
            bool foundClose = false;
            while (closePos + 8u <= len) {
                if (StartsWithAsciiCi(data, len, closePos, "</style>", 8u)) {
                    foundClose = true;
                    break;
                }
                ++closePos;
            }
            if (!foundClose) {
                return false;
            }
            const StringView cssBody(data + bodyStart, closePos - bodyStart);
            if (!ValidateRcssSyntax(cssBody)) {
                return false;
            }
            pos = closePos + 8u;
        } else {
            ++pos;
        }
    }
    return true;
}

bool IsElementVisibleChain(Rml::Element* element) noexcept {
    Rml::Element* cur = element;
    while (cur != nullptr) {
        if (cur->GetDisplay() == Rml::Style::Display::None) {
            return false;
        }
        const Rml::Property* vis = cur->GetProperty(Rml::PropertyId::Visibility);
        if (vis != nullptr && vis->Get<Rml::Style::Visibility>() != Rml::Style::Visibility::Visible) {
            return false;
        }
        cur = cur->GetParentNode();
    }
    return true;
}

UiRectI ReadElementBorderRect(Rml::Element* element) noexcept {
    UiRectI rect{};
    if (element == nullptr) {
        return rect;
    }
    const Rml::Vector2f pos = element->GetAbsoluteOffset(Rml::BoxArea::Border);
    const Rml::Vector2f size = element->GetBox().GetSize(Rml::BoxArea::Border);
    rect.x = RoundToInt32(pos.x);
    rect.y = RoundToInt32(pos.y);
    rect.width = RoundToInt32(size.x);
    rect.height = RoundToInt32(size.y);
    return rect;
}

void ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept {
    outText.Clear();
    if (element == nullptr) {
        return;
    }
    const int childCount = element->GetNumChildren(false);
    for (int i = 0; i < childCount; ++i) {
        const Rml::Element* child = element->GetChild(i);
        if (child != nullptr && child->GetTagName() == "#text") {
            const Rml::ElementText* textNode = rmlui_dynamic_cast<const Rml::ElementText*>(child);
            if (textNode != nullptr) {
                const Rml::String& t = textNode->GetText();
                outText.Append(StringView(t.c_str(), t.size()));
            }
        }
    }
    if (outText.IsEmpty()) {
        const Rml::String valAttr = element->GetAttribute<Rml::String>("value", "");
        if (!valAttr.empty()) {
            outText.Assign(StringView(valAttr.c_str(), valAttr.size()));
        }
    }
}

// Safely replaces an element's text content via Rml::ElementText nodes (ZERO RML/HTML injection!).
// Returns true iff the element's text actually changed.
bool SetElementPlainTextSafe(Rml::Element* element, StringView utf8Text) noexcept {
    if (element == nullptr) {
        return false;
    }
    const int childCount = element->GetNumChildren(false);
    if (childCount == 0 && utf8Text.IsEmpty()) {
        return false;
    }
    if (childCount == 1) {
        Rml::Element* child = element->GetChild(0);
        if (child != nullptr && child->GetTagName() == "#text") {
            Rml::ElementText* textNode = rmlui_dynamic_cast<Rml::ElementText*>(child);
            if (textNode != nullptr) {
                const Rml::String& cur = textNode->GetText();
                if (StringView(cur.c_str(), cur.size()) == utf8Text) {
                    return false;
                }
                textNode->SetText(ToRmlStringSafe(utf8Text));
                return true;
            }
        }
    }

    while (element->GetNumChildren(false) > 0) {
        element->RemoveChild(element->GetChild(0));
    }
    if (utf8Text.IsEmpty()) {
        return true;
    }
    if (Rml::ElementDocument* doc = element->GetOwnerDocument(); doc != nullptr) {
        Rml::ElementPtr textEl = doc->CreateTextNode(ToRmlStringSafe(utf8Text));
        if (textEl) {
            element->AppendChild(std::move(textEl));
            return true;
        }
    }
    // Fallback if detached from document: escape XML entities so RML tags can never be injected.
    Rml::String escaped;
    escaped.reserve(utf8Text.Size());
    for (size_t i = 0u; i < utf8Text.Size(); ++i) {
        const char c = utf8Text.Data()[i];
        if (c == '&') {
            escaped += "&amp;";
        } else if (c == '<') {
            escaped += "&lt;";
        } else if (c == '>') {
            escaped += "&gt;";
        } else if (c == '"') {
            escaped += "&quot;";
        } else {
            escaped.push_back(c);
        }
    }
    element->SetInnerRML(escaped);
    return true;
}

bool IsDocumentAliveInContext(Rml::Context* rmlCtx, const Rml::ElementDocument* doc) noexcept {
    if (rmlCtx == nullptr || doc == nullptr) {
        return false;
    }
    const int numDocs = rmlCtx->GetNumDocuments();
    for (int i = 0; i < numDocs; ++i) {
        if (rmlCtx->GetDocument(i) == doc) {
            return true;
        }
    }
    return false;
}

Rml::ElementDocument* FindTopLiveDocument(Rml::Context* rmlCtx, const Rml::ElementDocument* excludeDoc) noexcept {
    if (rmlCtx == nullptr) {
        return nullptr;
    }
    Rml::ElementDocument* fallbackDoc = nullptr;
    const int numDocs = rmlCtx->GetNumDocuments();
    for (int i = numDocs - 1; i >= 0; --i) {
        Rml::ElementDocument* doc = rmlCtx->GetDocument(i);
        if (doc == nullptr || doc == excludeDoc) {
            continue;
        }
        if (doc->IsVisible()) {
            return doc;
        }
        if (fallbackDoc == nullptr) {
            fallbackDoc = doc;
        }
    }
    return fallbackDoc;
}

Rml::Input::KeyIdentifier TranslateKeyCodeToRml(uint32_t keyCode) noexcept {
    using K = Rml::Input::KeyIdentifier;
    // The host sends physical key identifiers. Lower-case text reaches
    // ProcessTextInput separately. Its ASCII range overlaps Numpad1..F11.
    if (keyCode >= 'A' && keyCode <= 'Z') {
        return static_cast<K>(K::KI_A + (keyCode - 'A'));
    }
    if (keyCode >= '0' && keyCode <= '9') {
        return static_cast<K>(K::KI_0 + (keyCode - '0'));
    }
    if (keyCode >= 96u && keyCode <= 105u) {
        return static_cast<K>(K::KI_NUMPAD0 + (keyCode - 96u));
    }
    if (keyCode >= 112u && keyCode <= 135u) {
        return static_cast<K>(K::KI_F1 + (keyCode - 112u));
    }
    switch (keyCode) {
        case 8u: return K::KI_BACK;
        case 9u: return K::KI_TAB;
        case 13u: return K::KI_RETURN;
        case 16u: return K::KI_LSHIFT;
        case 17u: return K::KI_LCONTROL;
        case 18u: return K::KI_LMENU;
        case 19u: return K::KI_PAUSE;
        case 20u: return K::KI_CAPITAL;
        case 27u: return K::KI_ESCAPE;
        case 32u: return K::KI_SPACE;
        case 33u: return K::KI_PRIOR;
        case 34u: return K::KI_NEXT;
        case 35u: return K::KI_END;
        case 36u: return K::KI_HOME;
        case 37u: return K::KI_LEFT;
        case 38u: return K::KI_UP;
        case 39u: return K::KI_RIGHT;
        case 40u: return K::KI_DOWN;
        case 44u: return K::KI_SNAPSHOT;
        case 45u: return K::KI_INSERT;
        case 46u: return K::KI_DELETE;
        case 106u: return K::KI_MULTIPLY;
        case 107u: return K::KI_ADD;
        case 109u: return K::KI_SUBTRACT;
        case 110u: return K::KI_DECIMAL;
        case 111u: return K::KI_DIVIDE;
        case 136u: return K::KI_NUMPADENTER;
        case 137u: return K::KI_OEM_NEC_EQUAL;
        case 138u: return K::KI_SEPARATOR;
        case 144u: return K::KI_NUMLOCK;
        case 145u: return K::KI_SCROLL;
        case 146u: return K::KI_APPS;
        case 160u: return K::KI_LSHIFT;
        case 161u: return K::KI_RSHIFT;
        case 162u: return K::KI_LCONTROL;
        case 163u: return K::KI_RCONTROL;
        case 164u: return K::KI_LMENU;
        case 165u: return K::KI_RMENU;
        case 166u: return K::KI_LMETA;
        case 167u: return K::KI_RMETA;
        case 186u: return K::KI_OEM_1;
        case 187u: return K::KI_OEM_PLUS;
        case 188u: return K::KI_OEM_COMMA;
        case 189u: return K::KI_OEM_MINUS;
        case 190u: return K::KI_OEM_PERIOD;
        case 191u: return K::KI_OEM_2;
        case 192u: return K::KI_OEM_3;
        case 219u: return K::KI_OEM_4;
        case 220u: return K::KI_OEM_5;
        case 221u: return K::KI_OEM_6;
        case 222u: return K::KI_OEM_7;
        case 226u: return K::KI_OEM_102;
        default: return K::KI_UNKNOWN;
    }
}

int TranslateModifiersToRml(uint32_t modifiers) noexcept {
    int rmlMods = 0;
    if ((modifiers & static_cast<uint32_t>(UiKeyModifier::Ctrl)) != 0u) {
        rmlMods |= Rml::Input::KM_CTRL;
    }
    if ((modifiers & static_cast<uint32_t>(UiKeyModifier::Shift)) != 0u) {
        rmlMods |= Rml::Input::KM_SHIFT;
    }
    if ((modifiers & static_cast<uint32_t>(UiKeyModifier::Alt)) != 0u) {
        rmlMods |= Rml::Input::KM_ALT;
    }
    if ((modifiers & static_cast<uint32_t>(UiKeyModifier::Meta)) != 0u) {
        rmlMods |= Rml::Input::KM_META;
    }
    return rmlMods;
}

// ---- NovaRmlFileInterface ----

Result<void> NovaRmlFileInterface::SetFile(StringView path, StringView contentUtf8) noexcept {
    if (path.IsEmpty()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "virtual file path is empty", 1));
    }
    for (size_t i = 0; i < m_files.Size(); ++i) {
        if (m_files.Data()[i].path.Equals(path)) {
            if (!m_files.Data()[i].content.TryAssign(contentUtf8)) {
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file update OOM", 2));
            }
            m_files.Data()[i].removed = false;
            return Result<void>::Success();
        }
    }
    VirtualFile entry;
    entry.path.Assign(path);
    entry.content = String(m_allocator);
    if (!entry.content.TryAssign(contentUtf8)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file content OOM", 3));
    }
    if (m_files.Size() >= m_files.Capacity()) {
        if (!m_files.Reserve(m_files.Capacity() * 2u + 16u)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "virtual file table OOM", 4));
        }
    }
    if (!m_files.TryPushBack(std::move(entry))) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "virtual file push failed", 5));
    }
    return Result<void>::Success();
}

void NovaRmlFileInterface::RemoveFile(StringView path) noexcept {
    for (size_t i = 0; i < m_files.Size(); ++i) {
        if (m_files.Data()[i].path.Equals(path)) {
            m_files.Data()[i].removed = true;
            m_files.Data()[i].content.Clear();
            return;
        }
    }
}

void NovaRmlFileInterface::SetPathFailure(StringView path, bool shouldFail) noexcept {
    for (size_t i = 0; i < m_files.Size(); ++i) {
        if (m_files.Data()[i].path.Equals(path)) {
            m_files.Data()[i].failOnOpen = shouldFail;
            return;
        }
    }
    if (shouldFail) {
        VirtualFile entry;
        entry.path.Assign(path);
        entry.content = String(m_allocator);
        entry.failOnOpen = true;
        entry.removed = true;
        if (m_files.Size() >= m_files.Capacity()) {
            (void)m_files.Reserve(m_files.Capacity() * 2u + 16u);
        }
        (void)m_files.TryPushBack(std::move(entry));
    }
}

const String* NovaRmlFileInterface::TryReadFile(StringView path, bool* outFailed) noexcept {
    if (outFailed != nullptr) {
        *outFailed = false;
    }
    const int32_t idx = FindFileIndex(path);
    if (idx < 0) {
        if (outFailed != nullptr) {
            *outFailed = true;
        }
        ++m_loadFailures;
        return nullptr;
    }
    const VirtualFile& vf = m_files.Data()[static_cast<size_t>(idx)];
    if (vf.failOnOpen || vf.removed) {
        if (outFailed != nullptr) {
            *outFailed = true;
        }
        ++m_loadFailures;
        return nullptr;
    }
    return &vf.content;
}

Rml::FileHandle NovaRmlFileInterface::Open(const Rml::String& path) {
    const StringView view(path.c_str(), path.size());
    const int32_t idx = FindFileIndex(view);
    if (idx < 0 || m_files.Data()[static_cast<size_t>(idx)].failOnOpen ||
        m_files.Data()[static_cast<size_t>(idx)].removed) {
        ++m_loadFailures;
        return 0;
    }
    for (size_t i = 0; i < kMaxOpenHandles; ++i) {
        if (!m_handles[i].open) {
            m_handles[i].open = true;
            m_handles[i].fileIndex = static_cast<size_t>(idx);
            m_handles[i].offset = 0u;
            return static_cast<Rml::FileHandle>(i + 1u);
        }
    }
    return 0;
}

void NovaRmlFileInterface::Close(Rml::FileHandle file) {
    if (file == 0u || file > kMaxOpenHandles) {
        return;
    }
    m_handles[file - 1u].open = false;
    m_handles[file - 1u].offset = 0u;
}

size_t NovaRmlFileInterface::Read(void* buffer, size_t size, Rml::FileHandle file) {
    if (buffer == nullptr || file == 0u || file > kMaxOpenHandles) {
        return 0u;
    }
    OpenHandle& h = m_handles[file - 1u];
    if (!h.open || h.fileIndex >= m_files.Size()) {
        return 0u;
    }
    const String& content = m_files.Data()[h.fileIndex].content;
    if (h.offset >= content.Size()) {
        return 0u;
    }
    const size_t remaining = content.Size() - h.offset;
    const size_t toRead = size < remaining ? size : remaining;
    memcpy(buffer, content.Data() + h.offset, toRead);
    h.offset += toRead;
    return toRead;
}

bool NovaRmlFileInterface::Seek(Rml::FileHandle file, long offset, int origin) {
    if (file == 0u || file > kMaxOpenHandles) {
        return false;
    }
    OpenHandle& h = m_handles[file - 1u];
    if (!h.open || h.fileIndex >= m_files.Size()) {
        return false;
    }
    const size_t len = m_files.Data()[h.fileIndex].content.Size();
    if (len > static_cast<size_t>(INT64_MAX) || h.offset > static_cast<size_t>(INT64_MAX)) {
        return false;
    }
    int64_t base = 0;
    if (origin == SEEK_SET) {
        base = 0;
    } else if (origin == SEEK_CUR) {
        base = static_cast<int64_t>(h.offset);
    } else if (origin == SEEK_END) {
        base = static_cast<int64_t>(len);
    } else {
        return false;
    }
    const int64_t off64 = static_cast<int64_t>(offset);
    if ((off64 > 0 && base > INT64_MAX - off64) || (off64 < 0 && base < INT64_MIN - off64)) {
        return false;
    }
    const int64_t next = base + off64;
    if (next < 0 || static_cast<uint64_t>(next) > static_cast<uint64_t>(len)) {
        return false;
    }
    h.offset = static_cast<size_t>(next);
    return true;
}

size_t NovaRmlFileInterface::Tell(Rml::FileHandle file) {
    if (file == 0u || file > kMaxOpenHandles) {
        return 0u;
    }
    return m_handles[file - 1u].offset;
}

size_t NovaRmlFileInterface::Length(Rml::FileHandle file) {
    if (file == 0u || file > kMaxOpenHandles) {
        return 0u;
    }
    const OpenHandle& h = m_handles[file - 1u];
    if (!h.open || h.fileIndex >= m_files.Size()) {
        return 0u;
    }
    return m_files.Data()[h.fileIndex].content.Size();
}

int32_t NovaRmlFileInterface::FindFileIndex(StringView path) const noexcept {
    if (path.IsEmpty() || HasPathTraversalSegment(path)) {
        return -1;
    }
    for (size_t i = 0; i < m_files.Size(); ++i) {
        if (m_files.Data()[i].path.Equals(path)) {
            return static_cast<int32_t>(i);
        }
    }
    for (size_t i = 0; i < m_files.Size(); ++i) {
        const StringView candidate = m_files.Data()[i].path.View();
        if (candidate.Size() > 0u && path.Size() >= candidate.Size()) {
            const size_t diff = path.Size() - candidate.Size();
            if (memcmp(path.Data() + diff, candidate.Data(), candidate.Size()) == 0 &&
                (diff == 0u || path.Data()[diff - 1u] == '/' || path.Data()[diff - 1u] == '\\')) {
                return static_cast<int32_t>(i);
            }
        }
    }
    return -1;
}

} // namespace detail

using namespace detail;

// ---- UiSystemImpl helpers ----

ContextSlot* UiSystemImpl::ResolveContext(UiContextHandle handle) noexcept {
    if (!handle.IsValid() || handle.slot > kMaxContexts) {
        return nullptr;
    }
    ContextSlot& ctx = contexts[handle.slot - 1u];
    if (!ctx.alive || ctx.generation != handle.generation) {
        return nullptr;
    }
    return &ctx;
}

const ContextSlot* UiSystemImpl::ResolveContextConst(UiContextHandle handle) const noexcept {
    if (!handle.IsValid() || handle.slot > kMaxContexts) {
        return nullptr;
    }
    const ContextSlot& ctx = contexts[handle.slot - 1u];
    if (!ctx.alive || ctx.generation != handle.generation) {
        return nullptr;
    }
    return &ctx;
}

Rml::ElementDocument* UiSystemImpl::ResolveDocumentHandle(ContextSlot& ctx, UiDocumentHandle doc) const noexcept {
    if (!doc.IsValid() || doc.contextGeneration != ctx.generation || doc.contextSlot == 0 ||
        doc.contextSlot > kMaxContexts || &contexts[doc.contextSlot - 1] != &ctx || ctx.rmlContext == nullptr) {
        return nullptr;
    }
    if (ctx.primaryDocument != nullptr && doc.documentGeneration == ctx.primaryDocumentGeneration &&
        IsDocumentAliveInContext(ctx.rmlContext, ctx.primaryDocument)) {
        return ctx.primaryDocument;
    }
    return nullptr;
}

void UiSystemImpl::InvalidateDocumentElementHandles(ContextSlot& ctx) noexcept {
    ++ctx.documentGeneration;
    if (ctx.documentGeneration == 0u) {
        ctx.documentGeneration = 1u;
    }
    for (size_t i = 0; i < ctx.elements.Size(); ++i) {
        ElementHandleSlot& es = ctx.elements.Data()[i];
        if (es.alive) {
            es.alive = false;
            es.element = nullptr;
            es.ownerDocument = nullptr;
            es.generation = BumpGen20(es.generation);
        }
    }
    ctx.elementIndex.Clear();
    ctx.hiddenElementRects.Clear();
    ctx.imeInterrupted |= ctx.ime.composing;
    ctx.focusedElement = nullptr;
    ctx.focusedElementOwner = nullptr;
    ctx.ime = UiImeState{};
}

void UiSystemImpl::PruneStaleElementHandles(ContextSlot& ctx, const Rml::ElementDocument* closedDoc) noexcept {
    for (size_t i = 0; i < ctx.elements.Size(); ++i) {
        ElementHandleSlot& es = ctx.elements.Data()[i];
        if (!es.alive) {
            continue;
        }
        const Rml::ElementDocument* owner = es.ownerDocument;
        const bool ownerDead = (es.element == nullptr) || (owner == nullptr) ||
                               (closedDoc != nullptr && owner == closedDoc) ||
                               !IsDocumentAliveInContext(ctx.rmlContext, owner);
        if (ownerDead) {
            if (es.element != nullptr) {
                (void)ctx.elementIndex.TryRemove(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(es.element)));
            }
            es.alive = false;
            es.element = nullptr;
            es.ownerDocument = nullptr;
            es.generation = BumpGen20(es.generation);
        }
    }
    if (ctx.focusedElement != nullptr) {
        const Rml::ElementDocument* focusOwner = ctx.focusedElementOwner;
        if (focusOwner == nullptr || (closedDoc != nullptr && focusOwner == closedDoc) ||
            !IsDocumentAliveInContext(ctx.rmlContext, focusOwner)) {
            ctx.imeInterrupted |= ctx.ime.composing;
            ctx.focusedElement = nullptr;
            ctx.focusedElementOwner = nullptr;
            ctx.ime = UiImeState{};
        }
    }
    if (ctx.primaryDocument != nullptr &&
        ((closedDoc != nullptr && ctx.primaryDocument == closedDoc) ||
         !IsDocumentAliveInContext(ctx.rmlContext, ctx.primaryDocument))) {
        ctx.primaryDocument = nullptr;
        ctx.primaryDocumentGeneration = 0u;
    }
    if (ctx.activeDocument != nullptr &&
        ((closedDoc != nullptr && ctx.activeDocument == closedDoc) ||
         !IsDocumentAliveInContext(ctx.rmlContext, ctx.activeDocument))) {
        ctx.activeDocument = nullptr;
        ctx.hiddenElementRects.Clear();
    }
}

Rml::Element* UiSystemImpl::ResolveElementHandle(UiElementHandle handle, ContextSlot** outCtx) noexcept {
    if (!handle.IsValid() || handle.contextSlot > kMaxContexts) {
        return nullptr;
    }
    ContextSlot& ctx = contexts[handle.contextSlot - 1u];
    if (!ctx.alive || ctx.generation != handle.contextGeneration) {
        return nullptr;
    }
    if (ctx.activeDocument == nullptr || ctx.documentGeneration != handle.documentGeneration ||
        handle.slot > ctx.elements.Size()) {
        return nullptr;
    }
    ElementHandleSlot& es = ctx.elements.Data()[handle.slot - 1u];
    if (!es.alive || es.generation != handle.generation || es.documentGeneration != ctx.documentGeneration ||
        es.element == nullptr) {
        return nullptr;
    }
    if (es.ownerDocument != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, es.ownerDocument)) {
        return nullptr;
    }
    if (outCtx != nullptr) {
        *outCtx = &ctx;
    }
    return es.element;
}

UiElementHandle UiSystemImpl::RegisterElementHandle(ContextSlot& ctx, uint32_t ctxSlot1Based,
                                                    Rml::Element* element) noexcept {
    if (element == nullptr || ctx.activeDocument == nullptr) {
        return UiElementHandle{};
    }
    Rml::ElementDocument* ownerDoc = element->GetOwnerDocument();
    if (ownerDoc != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, ownerDoc)) {
        return UiElementHandle{};
    }
    const uint64_t ptrKey = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(element));
    if (const uint32_t* existingIdx = ctx.elementIndex.Find(ptrKey);
        existingIdx != nullptr && *existingIdx < ctx.elements.Size()) {
        ElementHandleSlot& es = ctx.elements.Data()[*existingIdx];
        if (es.alive && es.element == element && es.documentGeneration == ctx.documentGeneration) {
            es.ownerDocument = ownerDoc;
            return UiElementHandle{*existingIdx + 1u, es.generation, ctx.documentGeneration, ctxSlot1Based,
                                   ctx.generation};
        }
        (void)ctx.elementIndex.TryRemove(ptrKey);
    }

    uint32_t slotIdx = UINT32_MAX;
    for (size_t i = 0; i < ctx.elements.Size(); ++i) {
        if (!ctx.elements.Data()[i].alive) {
            slotIdx = static_cast<uint32_t>(i);
            break;
        }
    }
    if (slotIdx == UINT32_MAX) {
        if (ctx.elements.Size() >= kMaxElementSlotsHardLimit) {
            return UiElementHandle{};
        }
        if (ctx.elements.Size() == ctx.elements.Capacity()) {
            const size_t nextCap = ctx.elements.Capacity() == 0u ? 64u : (ctx.elements.Capacity() * 2u);
            const size_t capped = nextCap > kMaxElementSlotsHardLimit ? kMaxElementSlotsHardLimit : nextCap;
            if (!ctx.elements.Reserve(capped)) {
                return UiElementHandle{};
            }
        }
        if (!ctx.elements.TryEmplaceBack()) {
            return UiElementHandle{};
        }
        slotIdx = static_cast<uint32_t>(ctx.elements.Size() - 1u);
    }

    ElementHandleSlot& es = ctx.elements.Data()[slotIdx];
    es.alive = true;
    es.element = element;
    es.ownerDocument = ownerDoc;
    es.documentGeneration = ctx.documentGeneration;
    (void)ctx.elementIndex.Reserve(ctx.elements.Size() + 1u);
    (void)ctx.elementIndex.TryInsert(ptrKey, slotIdx);
    return UiElementHandle{slotIdx + 1u, es.generation, ctx.documentGeneration, ctxSlot1Based, ctx.generation};
}

void UiSystemImpl::RefreshHiddenElementRectCache(ContextSlot& ctx) noexcept {
    ctx.hiddenElementRects.Clear();
    if (ctx.activeDocument == nullptr || !IsDocumentAliveInContext(ctx.rmlContext, ctx.activeDocument)) {
        ctx.activeDocument = nullptr;
        return;
    }
    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(32u)) {
        return;
    }
    (void)stack.TryPushBack(ctx.activeDocument);
    while (!stack.IsEmpty()) {
        Rml::Element* e = stack.Data()[stack.Size() - 1u];
        stack.PopBack();
        if (e == nullptr) {
            continue;
        }
        if (e != ctx.activeDocument && !IsElementVisibleChain(e)) {
            const UiRectI r = ReadElementBorderRect(e);
            if (!r.IsEmpty()) {
                if (ctx.hiddenElementRects.Size() >= ctx.hiddenElementRects.Capacity()) {
                    (void)ctx.hiddenElementRects.Reserve(ctx.hiddenElementRects.Capacity() * 2u + 8u);
                }
                (void)ctx.hiddenElementRects.TryPushBack(r);
            }
            // display:none children also have empty boxes, skip descending if display:none.
            if (e->GetDisplay() == Rml::Style::Display::None) {
                continue;
            }
        }
        const int n = e->GetNumChildren(false);
        for (int i = 0; i < n; ++i) {
            Rml::Element* c = e->GetChild(i);
            if (c != nullptr && c->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    (void)stack.Reserve(stack.Capacity() * 2u + 16u);
                }
                (void)stack.TryPushBack(c);
            }
        }
    }
}

Result<void> UiSystemImpl::ValidateRmlStylesheets(StringView rmlUtf8, ContextSlot& ctx, StringView sourceName) noexcept {
    if (!ValidateInlineStyleBlocks(rmlUtf8)) {
        ++ctx.stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed inline <style> RCSS", 1));
    }

    Array<UiFixedText<128>> hrefs(allocator);
    if (!hrefs.Reserve(8u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "href list OOM", 2));
    }
    if (!ExtractLinkedRcssHrefs(rmlUtf8, hrefs)) {
        ++ctx.stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed <link> tag in RML", 3));
    }
    for (size_t i = 0; i < hrefs.Size(); ++i) {
        bool loadFailed = false;
        // Use the same virtual path as RmlUi's document loader. Reject traversal before
        // JoinPath normalizes the segments, including on an in-memory document.
        const StringView href = hrefs.Data()[i].View();
        if (HasPathTraversalSegment(href) || HasPathTraversalSegment(sourceName)) {
            ++ctx.stats.fileLoadFailures;
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::IOError, "invalid RCSS path", 4));
        }
        Rml::String resolved;
        if (!sourceName.IsEmpty()) {
            systemInterface.JoinPath(resolved, Rml::String(sourceName.Data(), sourceName.Size()),
                                     Rml::String(href.Data(), href.Size()));
        }
        const StringView path = sourceName.IsEmpty() ? href : StringView(resolved.data(), resolved.size());
        const String* css = fileInterface.TryReadFile(path, &loadFailed);
        if (loadFailed || css == nullptr) {
            ++ctx.stats.fileLoadFailures;
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(
                MakeUiError(ErrorCode::IOError, "linked RCSS stylesheet missing or failed to load", 4));
        }
        if (!ValidateRcssSyntax(css->View())) {
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed linked RCSS syntax", 5));
        }
        const uint64_t errBefore = systemInterface.ErrorCount();
        Rml::SharedPtr<Rml::StyleSheetContainer> parsed =
            Rml::Factory::InstanceStyleSheetString(Rml::String(css->Data(), css->Size()));
        if (!parsed || systemInterface.ErrorCount() > errBefore) {
            ++ctx.stats.malformedStyleRejections;
            return Result<void>::Failure(
                MakeUiError(ErrorCode::CompileFailed, "RmlUi rejected malformed RCSS stylesheet", 6));
        }
    }
    return Result<void>::Success();
}

// ---- UiSystem public method implementations ----

UiSystem::~UiSystem() { Shutdown(); }

Result<void> UiSystem::Initialize(const UiSystemConfig& config) noexcept {
    Shutdown();
    if (!config.allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "UiSystem requires valid allocator", 1));
    }

    void* mem = config.allocator.AllocateRaw(sizeof(UiSystemImpl), alignof(UiSystemImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "UiSystemImpl allocation failed", 2));
    }
    UiSystemImpl* impl = ::new (mem) UiSystemImpl(config.allocator);

    const Result<void> atlasRes = impl->atlas.Initialize(config.allocator, config.atlasConfig, config.device);
    if (atlasRes.IsErr()) {
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return atlasRes;
    }

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
    impl->activeRasterizer = config.rasterizer != nullptr ? config.rasterizer : &impl->desktopRasterizer;
#else
    impl->activeRasterizer = config.rasterizer;
#endif
    impl->fontEngine.Configure(config.allocator, &impl->atlas, impl->activeRasterizer, &impl->renderInterface,
                               &impl->fileInterface);

    const Result<void> renderRes = impl->renderInterface.Initialize(
        config.allocator, config.device, config.graphics2D, config.uiCanvasId, config.uiCanvasOrder,
        config.uiViewportId, config.meshSubmitMode);
    if (renderRes.IsErr()) {
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return renderRes;
    }

    impl->systemInterface.Reset();
    Rml::SetSystemInterface(&impl->systemInterface);
    Rml::SetFileInterface(&impl->fileInterface);
    Rml::SetFontEngineInterface(&impl->fontEngine);
    Rml::SetRenderInterface(&impl->renderInterface);

    if (!Rml::Initialise()) {
        Rml::SetFontEngineInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        impl->~UiSystemImpl();
        config.allocator.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml::Initialise failed", 3));
    }

    Rml::Factory::RegisterElementInstancer("body", &impl->documentInstancer);
    Rml::LoadFontFace("NovaCJK", true);

    impl->initialized = true;
    m_impl = impl;
    return Result<void>::Success();
}

void UiSystem::Shutdown() noexcept {
    if (m_impl == nullptr) {
        return;
    }
    UiSystemImpl* impl = m_impl;
    m_impl = nullptr;

    if (impl->initialized) {
        for (uint32_t i = 0; i < kMaxContexts; ++i) {
            ContextSlot& ctx = impl->contexts[i];
            if (ctx.alive) {
                if (ctx.activeDocument != nullptr) {
                    ctx.activeDocument->Close();
                    ctx.activeDocument = nullptr;
                }
                ctx.primaryDocument = nullptr;
                ctx.primaryDocumentGeneration = 0u;
                if (ctx.rmlContext != nullptr) {
                    ctx.rmlContext->UnloadAllDocuments();
                    ctx.rmlContext->Update();
                    Rml::RemoveContext(Rml::String(ctx.name.CStr(), ctx.name.length));
                    ctx.rmlContext = nullptr;
                }
                ctx.elements.Reset();
                ctx.elementIndex.Release();
                ctx.hiddenElementRects.Reset();
                ctx.alive = false;
            }
        }
        impl->fontEngine.ReleaseFontResources();
        Rml::Shutdown();
        Rml::SetFontEngineInterface(nullptr);
        Rml::SetRenderInterface(nullptr);
        Rml::SetFileInterface(nullptr);
        Rml::SetSystemInterface(nullptr);
        impl->renderInterface.Shutdown();
        impl->atlas.Shutdown();
        impl->initialized = false;
    }

    const AllocatorContext alloc = impl->allocator;
    impl->~UiSystemImpl();
    alloc.DeallocateRaw(impl, sizeof(UiSystemImpl), alignof(UiSystemImpl));
}

bool UiSystem::IsInitialized() const noexcept { return m_impl != nullptr && m_impl->initialized; }

Result<void> UiSystem::SetMemoryFile(StringView path, StringView contentUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->fileInterface.SetFile(path, contentUtf8);
}

void UiSystem::RemoveMemoryFile(StringView path) noexcept {
    if (IsInitialized()) {
        m_impl->fileInterface.RemoveFile(path);
    }
}

void UiSystem::SetFileLoadFailure(StringView path, bool shouldFail) noexcept {
    if (IsInitialized()) {
        m_impl->fileInterface.SetPathFailure(path, shouldFail);
    }
}

Result<void> UiSystem::RegisterTextureAsset(StringView path, uint32_t width, uint32_t height,
                                            Span<const uint8_t> rgbaPixels) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->renderInterface.RegisterTextureAsset(path, width, height, rgbaPixels);
}

Result<void> UiSystem::RegisterExternalTextureAsset(StringView path, uint32_t width, uint32_t height,
                                                    rhi::TextureHandle texture, uint64_t assetVersion) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->renderInterface.RegisterExternalTextureAsset(path, width, height, texture, assetVersion);
}

void UiSystem::UnregisterTextureAsset(StringView path) noexcept {
    if (IsInitialized()) {
        m_impl->renderInterface.UnregisterTextureAsset(path);
    }
}

void UiSystem::SetTextureAssetProvider(UiTextureAssetResolveFn fn, void* userData) noexcept {
    if (IsInitialized()) {
        m_impl->renderInterface.SetTextureAssetProvider(fn, userData);
    }
}

void UiSystem::SetTextureInvalidationCallback(UiTextureInvalidatedFn fn, void* userData) noexcept {
    if (IsInitialized()) {
        m_impl->renderInterface.SetTextureInvalidationCallback(fn, userData);
    }
}

void UiSystem::NotifyExternalTextureInvalidation(rhi::TextureHandle texture,
                                                 UiBridgeTextureInvalidationReason reason) noexcept {
    if (IsInitialized()) {
        m_impl->renderInterface.NotifyExternalInvalidation(texture, reason);
    }
}

void detail::ContextKeyboard::OnActivate(Rml::TextInputContext* active) {
    // All RmlUi calls run on the UI thread. Keep this counter across context
    // and UiSystem teardown so a queued host callback cannot alias a new edit.
    static uint64_t next = 1u;
    input = active;
    generation = next;
    if (next != 0u) ++next;
}

Result<UiContextHandle> UiSystem::CreateContext(StringView name, int32_t width, int32_t height, float dpr) noexcept {
    if (!IsInitialized()) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (name.IsEmpty() || name.Size() >= 64u || width <= 0 || height <= 0 || !std::isfinite(dpr) || !(dpr > 0.0f)) {
        return Result<UiContextHandle>::Failure(
            MakeUiError(ErrorCode::InvalidArgument, "invalid context name, dimensions, or DPR", 2));
    }
    uint32_t freeSlot = kMaxContexts;
    for (uint32_t i = 0; i < kMaxContexts; ++i) {
        if (m_impl->contexts[i].alive && m_impl->contexts[i].name.Equals(name)) {
            return Result<UiContextHandle>::Failure(
                MakeUiError(ErrorCode::AlreadyExists, "context with this name already exists", 3));
        }
        if (!m_impl->contexts[i].alive && freeSlot == kMaxContexts) {
            freeSlot = i;
        }
    }
    if (freeSlot >= kMaxContexts) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "max UI contexts reached", 4));
    }

    ContextSlot& ctx = m_impl->contexts[freeSlot];
    ctx.keyboard.system = &m_impl->systemInterface;
    ctx.keyboard.OnDeactivate(ctx.keyboard.input);
    Rml::Context* rmlCtx = Rml::CreateContext(Rml::String(name.Data(), name.Size()), Rml::Vector2i(width, height),
                                               nullptr, &ctx.keyboard);
    if (rmlCtx == nullptr) {
        return Result<UiContextHandle>::Failure(MakeUiError(ErrorCode::InternalError, "Rml::CreateContext failed", 5));
    }
    rmlCtx->SetDensityIndependentPixelRatio(dpr);
    for (const char* event : {"focus", "keydown", "textinput", "mousedown", "dblclick", "drag"}) {
        rmlCtx->AddEventListener(event, &ctx.keyboard, true);
    }

    const uint32_t gen = ctx.generation;
    ctx.subscription = {};
    ctx.pendingFields = nullptr;
    ctx.alive = true;
    ctx.generation = gen;
    ctx.name.Assign(name);
    ctx.width = width;
    ctx.height = height;
    ctx.dpr = dpr;
    ctx.pendingResize = false;
    ctx.viewport = UiRectI{0, 0, width, height};
    ctx.rmlContext = rmlCtx;
    ctx.activeDocument = nullptr;
    ctx.primaryDocument = nullptr;
    ctx.primaryDocumentGeneration = 0u;
    ctx.documentGeneration = 1u;
    ctx.initialLayoutDone = false;
    ctx.inputEnabled = false;
    ctx.retryFontLayout = false;
    ctx.fontWaitingOnGpu = false;
    ctx.fontRedraw = ContextSlot::FontRedraw::Idle;
    ctx.localeBlocked = false;
    ctx.lastUpdateTime = 0.0;
    ctx.imeInterrupted = false;
    ctx.dirty = false;
    ctx.worldKey = 1u;
    ctx.targetTick = 0u;
    ctx.entityRef = 0u;
    ctx.nextSourceSequence = 1u;
    ctx.modalActive = false;
    ctx.modalBackdropId.Clear();
    ctx.keyCapture.Reset();
    ctx.ime = UiImeState{};
    ctx.focusedElement = nullptr;
    ctx.focusedElementOwner = nullptr;
    for (uint32_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        ctx.dataModels[i].used = false;
        ctx.dataModels[i].fieldCount = 0u;
        ctx.dataModels[i].actionCount = 0u;
        ctx.dataModels[i].fields.Reset();
    }
    ctx.elements = Array<ElementHandleSlot>(m_impl->allocator);
    ctx.elementIndex = FlatHashMap<uint64_t, uint32_t>(m_impl->allocator);
    ctx.hiddenElementRects = Array<UiRectI>(m_impl->allocator);
    ctx.actionQueueCount = 0u;
    ctx.stepDedupCount = 0u;
    ctx.stats = UiContextStats{};

    return Result<UiContextHandle>::Success(UiContextHandle{freeSlot + 1u, ctx.generation});
}

Result<void> UiSystem::DestroyContext(UiContextHandle context) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "context handle invalid or stale", 2));
    }
    if (ctx->activeDocument != nullptr) {
        ctx->activeDocument->Close();
        ctx->activeDocument = nullptr;
    }
    ctx->primaryDocument = nullptr;
    ctx->primaryDocumentGeneration = 0u;
    m_impl->InvalidateDocumentElementHandles(*ctx);
    if (ctx->rmlContext != nullptr) {
        ctx->rmlContext->UnloadAllDocuments();
        ctx->rmlContext->Update();
        Rml::RemoveContext(Rml::String(ctx->name.CStr(), ctx->name.length));
        ctx->rmlContext = nullptr;
    }
    Unsubscribe(*ctx);
    ctx->pendingFields = nullptr;
    for (size_t i = 0; i < kMaxDataModelsPerContext; ++i) {
        ctx->dataModels[i].fields.Reset();
    }
    ctx->elements.Reset();
    ctx->elementIndex.Release();
    ctx->hiddenElementRects.Reset();
    ctx->alive = false;
    ctx->inputEnabled = false;
    ctx->generation = BumpGen20(ctx->generation);
    m_impl->updatedContextMask &= ~(1u << (context.slot - 1u));
    m_impl->renderInterface.NotifyExternalInvalidation(rhi::TextureHandle{},
                                                       UiBridgeTextureInvalidationReason::DocumentClosed);
    return Result<void>::Success();
}

bool UiSystem::IsContextAlive(UiContextHandle context) const noexcept {
    return IsInitialized() && m_impl->ResolveContextConst(context) != nullptr;
}

Result<void> UiSystem::ResizeContext(UiContextHandle context, int32_t width, int32_t height, float dpr) noexcept {
    return SetContextViewport(context, width, height, dpr, UiRectI{0, 0, width, height});
}

Result<void> UiSystem::SetContextViewport(UiContextHandle context, int32_t width, int32_t height, float dpr,
                                          UiRectI viewport) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "context closed or invalid", 2));
    }
    if (width <= 0 || height <= 0 || !std::isfinite(dpr) || !(dpr > 0.0f)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid resize dimensions or DPR", 3));
    }
    if (viewport.x < 0 || viewport.y < 0 || viewport.IsEmpty() ||
        viewport.x > width - viewport.width || viewport.y > height - viewport.height) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "UI viewport outside target", 4));
    }
    const UiRectI& prev = ctx->viewport;
    if (ctx->width == width && ctx->height == height && ctx->dpr == dpr &&
        viewport.x == prev.x && viewport.y == prev.y && viewport.width == prev.width && viewport.height == prev.height) {
        return Result<void>::Success();
    }
    ctx->width = width;
    ctx->height = height;
    ctx->dpr = dpr;
    ctx->viewport = viewport;
    ctx->pendingResize = true;
    ctx->dirty = true;
    return Result<void>::Success();
}

// Resolve live documents when invalidating. A window can close or be
// replaced between the original failure and the next retry.
static void InvalidateDocumentLayouts(Rml::Context* context) noexcept {
    for (int i = 0; i < context->GetNumDocuments(); ++i) {
        if (auto* doc = rmlui_dynamic_cast<NovaTrackedDocument*>(context->GetDocument(i)))
            doc->InvalidateLayout();
    }
}

// Context::Render uses its dimensions to clip draw regions, so keep those
// dimensions in target space. Each top-level document uses its parent's
// content box as its containing block.
static void ApplyPendingViewport(ContextSlot& ctx) noexcept {
    if (!ctx.pendingResize) return;
    auto* context = ctx.rmlContext;
    context->SetDimensions(Rml::Vector2i(ctx.width, ctx.height));
    context->SetDensityIndependentPixelRatio(ctx.dpr);
    auto* root = context->GetRootElement();
    const auto& view = ctx.viewport;
    root->SetBox(Rml::Box(Rml::Vector2f(static_cast<float>(view.width), static_cast<float>(view.height))));
    root->SetOffset(Rml::Vector2f(static_cast<float>(view.x), static_cast<float>(view.y)), nullptr);
    InvalidateDocumentLayouts(context);
    ctx.pendingResize = false;
    ctx.dirty = true;
}

// ElementDocument::UpdatePosition positions top-level documents without
// an offset parent. Attach the root once whenever RmlUi resets that link.
static void AttachViewportOrigins(ContextSlot& ctx) noexcept {
    if (ctx.viewport.x == 0 && ctx.viewport.y == 0) return;
    auto* context = ctx.rmlContext;
    auto* root = context->GetRootElement();
    for (int i = 0; i < context->GetNumDocuments(); ++i) {
        auto* doc = context->GetDocument(i);
        if (doc && doc->GetParentNode() == root && doc->GetOffsetParent() == nullptr)
            doc->SetOffset(doc->GetRelativeOffset(Rml::BoxArea::Border), root);
    }
}

Result<UiDocumentHandle> UiSystem::LoadDocumentFromFile(UiContextHandle context, StringView virtualPath) noexcept {
    if (!IsInitialized()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    bool loadFailed = false;
    const String* rmlContent = m_impl->fileInterface.TryReadFile(virtualPath, &loadFailed);
    if (loadFailed || rmlContent == nullptr || rmlContent->IsEmpty()) {
        ++ctx->stats.fileLoadFailures;
        return Result<UiDocumentHandle>::Failure(
            MakeUiError(ErrorCode::IOError, "RML document file missing or failed to open", 3));
    }
    return LoadDocumentFromMemory(context, rmlContent->View(), virtualPath);
}

namespace {

// Only transient measurement failures make a previously calculated box unsafe.
// A missing codepoint legitimately uses the atlas fallback and can stay cached.
uint64_t FontFailures(const DynamicGlyphAtlas& atlas) noexcept {
    const auto& stats = atlas.Stats();
    return stats.hostRasterizeFailureCount + stats.atlasFullCount;
}

// Only defer when every failure in this pass is a glyph that could be
// placed in an otherwise eligible page after its GPU fence completes.
bool OnlyGlyphFences(const DynamicGlyphAtlas& atlas, uint64_t failures, uint64_t blocked) noexcept {
    return FontFailures(atlas) - failures == atlas.Stats().inFlightEvictionBlockedCount - blocked;
}

Error PendingGlyphFence() noexcept {
    return Error{ErrorCode::OutOfCapacity, StringView("UI.GlyphAtlas.InFlight"), {}, 0u};
}

void RejectFontLayout(ContextSlot& ctx, bool waitingOnGpu = false) noexcept {
    ctx.fontWaitingOnGpu = waitingOnGpu;
    ctx.retryFontLayout = true;
    ctx.dirty = true;
    ctx.initialLayoutDone = false;
    ctx.inputEnabled = false;
}

// A changed font invalidates both cached advances and already laid-out boxes.
// Preserve any rejected pass until its normal retry is allowed.
void SyncWebFontLayout(UiSystemImpl& impl) noexcept {
#if defined(__EMSCRIPTEN__)
    if (!impl.fontEngine.TakeWebFontChange()) return;
    for (size_t i = 0; i < impl.contexts.Size(); ++i) {
        auto& ctx = impl.contexts[i];
        // Removing the top window detaches activeDocument before the stack
        // flushes the remaining documents and publishes the next target.
        if (!ctx.alive || !ctx.rmlContext || !ctx.initialLayoutDone || ctx.retryFontLayout ||
            !ctx.rmlContext->GetNumDocuments()) continue;
        RejectFontLayout(ctx);
        ctx.fontRedraw = ContextSlot::FontRedraw::Ready;
    }
#else
    (void)impl;
#endif
}

void PrepareFontRetry(ContextSlot& ctx) noexcept {
    if (!ctx.retryFontLayout) return;
    InvalidateDocumentLayouts(ctx.rmlContext);
    ctx.retryFontLayout = false;
    ctx.fontWaitingOnGpu = false;
    ctx.fontRedraw = ContextSlot::FontRedraw::Idle;
}

// Both entry points must invalidate the same documents and detect the same
// failed measures. Stack publication owns its own input gate and counts only
// successful layout passes. A scheduled update also records its UI time.
enum class LayoutPass { Scheduled, StackFlush };

void RunLayoutPass(UiSystemImpl& impl, ContextSlot& ctx, LayoutPass pass, double now) noexcept {
    const bool scheduled = pass == LayoutPass::Scheduled;
    const uint64_t layoutVerBefore = ctx.stats.layoutVersion;
    const bool wasInitialLayoutDone = ctx.initialLayoutDone;
    PrepareFontRetry(ctx);
    const auto failures = FontFailures(impl.atlas);
    const auto blocked = impl.atlas.Stats().inFlightEvictionBlockedCount;
    if (scheduled) ctx.lastUpdateTime = now;
    ctx.rmlContext->Update();
    AttachViewportOrigins(ctx);

    if ((ctx.activeDocument != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, ctx.activeDocument)) ||
        (ctx.primaryDocument != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, ctx.primaryDocument)) ||
        (ctx.focusedElement != nullptr && !IsDocumentAliveInContext(ctx.rmlContext, ctx.focusedElementOwner))) {
        impl.PruneStaleElementHandles(ctx);
    }

    if (scheduled) ++ctx.stats.updatePassCount;
    if (FontFailures(impl.atlas) != failures) {
        RejectFontLayout(ctx, OnlyGlyphFences(impl.atlas, failures, blocked));
        return;
    }
    if (((scheduled && !wasInitialLayoutDone) || ctx.stats.layoutVersion != layoutVerBefore) && ctx.activeDocument != nullptr) {
        impl.RefreshHiddenElementRectCache(ctx);
    }
    if (!scheduled) ++ctx.stats.updatePassCount;
    ctx.dirty = false;
    if (scheduled && ctx.activeDocument != nullptr && !ctx.initialLayoutDone) {
        ctx.initialLayoutDone = true;
        ctx.inputEnabled = true;
    }
    ctx.stats.fontVersionBumps = impl.fontEngine.VersionBumpCount();
    ctx.stats.generateStringCalls = impl.fontEngine.GenerateStringCallCount();
}

} // namespace

Result<UiDocumentHandle> UiSystem::LoadDocumentFromMemory(UiContextHandle context, StringView rmlUtf8,
                                                          StringView sourceName) noexcept {
    if (!IsInitialized()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (rmlUtf8.IsEmpty()) {
        return Result<UiDocumentHandle>::Failure(MakeUiError(ErrorCode::InvalidArgument, "empty RML content", 3));
    }

    SyncWebFontLayout(*m_impl);
    const Result<void> cssValid = m_impl->ValidateRmlStylesheets(rmlUtf8, *ctx, sourceName);
    if (cssValid.IsErr()) {
        return Result<UiDocumentHandle>::Failure(cssValid.GetError());
    }

    Rml::Factory::ClearStyleSheetCache();
    const uint64_t errBefore = m_impl->systemInterface.ErrorCount();
    const Rml::String srcUrl = sourceName.IsEmpty() ? Rml::String("memory.rml")
                                                    : Rml::String(sourceName.Data(), sourceName.Size());
    const auto failures = FontFailures(m_impl->atlas);
    Rml::ElementDocument* candidate =
        ctx->rmlContext->LoadDocumentFromMemory(Rml::String(rmlUtf8.Data(), rmlUtf8.Size()), srcUrl);
    if (candidate == nullptr || m_impl->systemInterface.ErrorCount() > errBefore) {
        if (candidate != nullptr) {
            candidate->Close();
        }
        ++ctx->stats.malformedStyleRejections;
        return Result<UiDocumentHandle>::Failure(
            MakeUiError(ErrorCode::CompileFailed, "failed to load RML document cleanly", 4));
    }

    Unsubscribe(*ctx);
    Rml::ElementDocument* prevDoc =
        (ctx->primaryDocument != nullptr && IsDocumentAliveInContext(ctx->rmlContext, ctx->primaryDocument))
            ? ctx->primaryDocument
            : ctx->activeDocument;
    if (prevDoc != nullptr && prevDoc != candidate) {
        prevDoc->Close();
    }
    if (FindTopLiveDocument(ctx->rmlContext, candidate) == nullptr) {
        m_impl->InvalidateDocumentElementHandles(*ctx);
    } else {
        m_impl->PruneStaleElementHandles(*ctx, prevDoc);
        ctx->documentGeneration = BumpGen20(ctx->documentGeneration);
    }

    ctx->primaryDocument = candidate;
    ctx->primaryDocumentGeneration = ctx->documentGeneration;
    ctx->activeDocument = candidate;
    UiWindowStackBridge::PublishDocumentLayouts(*this, context, candidate);
    ctx->activeDocument->Show();
    AttachViewportOrigins(*ctx);
    if (FontFailures(m_impl->atlas) != failures) RejectFontLayout(*ctx);
    ctx->initialLayoutDone = false;
    ctx->inputEnabled = false;
    ctx->dirty = true;

    return Result<UiDocumentHandle>::Success(
        UiDocumentHandle{context.slot, context.generation, ctx->primaryDocumentGeneration});
}

Result<void> UiSystem::ApplyThemeStylesheet(UiContextHandle context, UiDocumentHandle doc, StringView rcssContentOrPath,
                                            bool isInlineContent) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "document handle invalid or stale", 2));
    }

    StringView cssView = rcssContentOrPath;
    if (!isInlineContent) {
        bool loadFailed = false;
        const String* fileCss = m_impl->fileInterface.TryReadFile(rcssContentOrPath, &loadFailed);
        if (loadFailed || fileCss == nullptr) {
            ++ctx->stats.fileLoadFailures;
            ++ctx->stats.malformedStyleRejections;
            return Result<void>::Failure(MakeUiError(ErrorCode::IOError, "theme RCSS file load failed", 3));
        }
        cssView = fileCss->View();
    }

    if (!ValidateRcssSyntax(cssView)) {
        ++ctx->stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "malformed theme RCSS syntax", 4));
    }

    const uint64_t errBefore = m_impl->systemInterface.ErrorCount();
    Rml::SharedPtr<Rml::StyleSheetContainer> sheet =
        Rml::Factory::InstanceStyleSheetString(Rml::String(cssView.Data(), cssView.Size()));
    if (!sheet || m_impl->systemInterface.ErrorCount() > errBefore) {
        ++ctx->stats.malformedStyleRejections;
        return Result<void>::Failure(MakeUiError(ErrorCode::CompileFailed, "theme RCSS parse failed", 5));
    }

    Rml::Element* prevFocus =
        (ctx->focusedElement != nullptr && IsDocumentAliveInContext(ctx->rmlContext, ctx->focusedElementOwner))
            ? ctx->focusedElement
            : nullptr;
    Rml::ElementDocument* prevFocusOwner = prevFocus != nullptr ? ctx->focusedElementOwner : nullptr;
    targetDoc->SetStyleSheetContainer(sheet);
    if (prevFocus != nullptr) {
        prevFocus->Focus();
        ctx->focusedElement = prevFocus;
        ctx->focusedElementOwner = prevFocusOwner;
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::CloseDocument(UiContextHandle context, UiDocumentHandle doc) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    Rml::ElementDocument* targetDoc = m_impl->ResolveDocumentHandle(*ctx, doc);
    if (targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "document handle stale or already closed", 3));
    }
    const bool wasActive = (targetDoc == ctx->activeDocument);
    if (targetDoc == ctx->primaryDocument) {
        Unsubscribe(*ctx);
        ctx->primaryDocument = nullptr;
        ctx->primaryDocumentGeneration = 0u;
    }
    targetDoc->Close();
    Rml::ElementDocument* remainingTop = FindTopLiveDocument(ctx->rmlContext, targetDoc);
    if (remainingTop != nullptr) {
        ctx->activeDocument = remainingTop;
        if (wasActive) {
            ctx->modalActive = remainingTop->IsModal();
            if (!ctx->modalActive) {
                ctx->modalBackdropId.Clear();
            }
        }
        m_impl->PruneStaleElementHandles(*ctx, targetDoc);
        if (ctx->focusedElement == nullptr && ctx->rmlContext != nullptr) {
            Rml::Element* rmlFocus = ctx->rmlContext->GetFocusElement();
            if (rmlFocus != nullptr) {
                Rml::ElementDocument* rmlFocusOwner = rmlFocus->GetOwnerDocument();
                if (IsDocumentAliveInContext(ctx->rmlContext, rmlFocusOwner)) {
                    ctx->focusedElement = rmlFocus;
                    ctx->focusedElementOwner = rmlFocusOwner;
                    const Rml::String& id = rmlFocus->GetId();
                    ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
                }
            }
        }
    } else {
        ctx->activeDocument = nullptr;
        ctx->retryFontLayout = false;
        ctx->fontWaitingOnGpu = false;
        ctx->fontRedraw = ContextSlot::FontRedraw::Idle;
        ctx->initialLayoutDone = false;
        ctx->inputEnabled = false;
        ctx->modalActive = false;
        ctx->modalBackdropId.Clear();
        m_impl->InvalidateDocumentElementHandles(*ctx);
    }
    ctx->dirty = true;
    m_impl->renderInterface.NotifyExternalInvalidation(rhi::TextureHandle{},
                                                       UiBridgeTextureInvalidationReason::DocumentClosed);
    return Result<void>::Success();
}

void UiSystem::SetLocaleParticipation(UiContextHandle context, bool enabled, bool retire) noexcept {
    if (auto* ctx = m_impl ? m_impl->ResolveContext(context) : nullptr) {
        ctx->localeBlocked = !enabled;
        ctx->actionQueueCount = 0;
        ctx->stepDedupCount = 0;
        if (retire) {
            Unsubscribe(*ctx);
            m_impl->renderInterface.NotifyExternalInvalidation(rhi::TextureHandle{},
                                                               UiBridgeTextureInvalidationReason::LocaleChanged);
        }
    }
}

bool UiSystem::IsInputEnabled(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return false;
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    return ctx != nullptr && !ctx->localeBlocked && ctx->inputEnabled && ctx->activeDocument != nullptr;
}

void UiSystem::BeginFrame() noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->atlas.BeginFrame(++m_impl->frameCounter);
    // Mark only rejected draws from an older frame. A measurement error
    // discovered in UpdateContext before this BeginFrame must still fail.
    for (size_t i = 0; i < m_impl->contexts.Size(); ++i) {
        auto& ctx = m_impl->contexts[i];
        if (ctx.fontRedraw == ContextSlot::FontRedraw::Rejected)
            ctx.fontRedraw = ContextSlot::FontRedraw::Ready;
    }
    m_impl->updatedContextMask = 0u;
    m_impl->frameSubmitted = false;
}

Result<void> UiSystem::UpdateContext(UiContextHandle context, double advanceSeconds) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context closed or invalid", 2));
    }
    if (!std::isfinite(advanceSeconds) || advanceSeconds < 0.0) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid non-finite or negative advanceSeconds", 3));
    }
    if (advanceSeconds > 0.0) {
        m_impl->systemInterface.AdvanceSeconds(advanceSeconds);
    }

    SyncWebFontLayout(*m_impl);
    ApplyPendingViewport(*ctx);

    FinishFields(*ctx, true);
    const double now = m_impl->systemInterface.GetElapsedTime();
    if (!ctx->dirty && ctx->initialLayoutDone && ctx->rmlContext->GetNextUpdateDelay() > now - ctx->lastUpdateTime) {
        return Result<void>::Success();
    }

    const uint32_t ctxBit = 1u << (context.slot - 1u);
    if (m_impl->frameCounter == 0u || m_impl->frameSubmitted || (m_impl->updatedContextMask & ctxBit) != 0u) {
        m_impl->atlas.BeginFrame(++m_impl->frameCounter);
        m_impl->updatedContextMask = 0u;
        m_impl->frameSubmitted = false;
    }
    m_impl->updatedContextMask |= ctxBit;
    RunLayoutPass(*m_impl, *ctx, LayoutPass::Scheduled, now);
    return Result<void>::Success();
}

Result<void> UiSystem::UpdateViewportLayout(UiContextHandle context) noexcept {
    auto status = UpdateContext(context, 0.0);
    if (status.IsErr()) return status;
    const auto* ctx = m_impl->ResolveContextConst(context);
    if (!ctx || ctx->pendingResize || ctx->retryFontLayout) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UI viewport layout rejected", 3));
    }
    return Result<void>::Success();
}

Result<void> UiSystem::RenderContext(UiContextHandle context, render::Graphics2D* overrideGraphics2D) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        ++m_impl->globalLateEventsIgnored;
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context closed or invalid", 2));
    }
    SyncWebFontLayout(*m_impl);
    m_impl->fontEngine.CheckPageVersions();
    const auto failures = FontFailures(m_impl->atlas);
    const auto blocked = m_impl->atlas.Stats().inFlightEvictionBlockedCount;
    const bool redraw = ctx->retryFontLayout;
    if (redraw) {
        if (ctx->fontRedraw == ContextSlot::FontRedraw::Ready) {
            // Explicit redraws do not run the simulation or window update.
            // Reformat live documents at the same UI time without consuming
            // pending model fields, advancing the hover chain or applying input.
            PrepareFontRetry(*ctx);
            for (int i = 0; i < ctx->rmlContext->GetNumDocuments(); ++i) {
                if (auto* doc = ctx->rmlContext->GetDocument(i)) doc->UpdateDocument();
            }
            if (FontFailures(m_impl->atlas) != failures) {
                RejectFontLayout(*ctx, OnlyGlyphFences(m_impl->atlas, failures, blocked));
            }
        }
        if (ctx->retryFontLayout) {
            ctx->fontRedraw = ContextSlot::FontRedraw::Rejected;
            if (ctx->fontWaitingOnGpu) return PendingGlyphFence();
            return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "font layout pending retry"));
        }
    }
    m_impl->renderInterface.BeginContextRender(overrideGraphics2D, ctx->dpr);
    AttachViewportOrigins(*ctx);
    ctx->rmlContext->Render();
    // Flush any dirty rects added during Render()'s GenerateString calls in-place before draw submission.
    (void)m_impl->fontEngine.SyncDirtyPageTextures();
    m_impl->renderInterface.EndContextRender();
    if (FontFailures(m_impl->atlas) != failures) {
        RejectFontLayout(*ctx, !m_impl->renderInterface.RenderFailed() &&
                                   OnlyGlyphFences(m_impl->atlas, failures, blocked));
        ctx->fontRedraw = ContextSlot::FontRedraw::Rejected;
        if (ctx->fontWaitingOnGpu) return PendingGlyphFence();
    }
    if (ctx->retryFontLayout || m_impl->renderInterface.RenderFailed()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UI draw rejected"));
    }
    if (redraw && ctx->activeDocument != nullptr) {
        m_impl->RefreshHiddenElementRectCache(*ctx);
        ctx->initialLayoutDone = true;
        ctx->inputEnabled = true;
    }
    ctx->stats.fontVersionBumps = m_impl->fontEngine.VersionBumpCount();
    ctx->stats.generateStringCalls = m_impl->fontEngine.GenerateStringCallCount();
    return Result<void>::Success();
}

void UiSystem::NotifyFrameSubmitted(rhi::SubmissionToken token) noexcept { NotifyBatchSubmitted(token, true); }

void UiSystem::NotifyBatchSubmitted(rhi::SubmissionToken token, bool finalBatch,
                                    Span<const rhi::TextureHandle> sampledTextures) noexcept {
    if (!IsInitialized()) {
        return;
    }
    m_impl->renderInterface.NotifyFrameSubmitted(token, finalBatch, sampledTextures);
    if (token.IsValid()) {
        m_impl->frameSubmitted = true;
    }
}

size_t UiSystem::CollectDeferredDeletions(rhi::SubmissionToken completedToken) noexcept {
    if (!IsInitialized()) {
        return 0u;
    }
    return m_impl->renderInterface.CollectDeferredDeletions(completedToken);
}

Result<void> UiSystem::RebindDevice(rhi::IDevice* newDevice) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    const Result<void> renderRes = m_impl->renderInterface.RebindDevice(newDevice);
    if (renderRes.IsErr()) {
        return renderRes;
    }
    const Result<void> atlasRes = m_impl->atlas.RebindDevice(newDevice);
    if (atlasRes.IsErr()) {
        return atlasRes;
    }
    m_impl->fontEngine.CheckPageVersions();
    return Result<void>::Success();
}

Result<uint32_t> UiSystem::FlushAtlasUploads(rhi::SubmissionToken* outToken) noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return m_impl->atlas.FlushDirtyUploads(outToken);
}

Result<uint32_t> UiSystem::FlushGlyphPageDirtyRects() noexcept {
    if (!IsInitialized()) {
        return Result<uint32_t>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return Result<uint32_t>::Success(m_impl->fontEngine.SyncDirtyPageTextures());
}

void UiSystem::SetRasterizer(IGlyphRasterizer* rasterizer) noexcept {
    if (!IsInitialized()) {
        return;
    }
#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
    m_impl->activeRasterizer = rasterizer != nullptr ? rasterizer : &m_impl->desktopRasterizer;
#else
    m_impl->activeRasterizer = rasterizer;
#endif
    m_impl->fontEngine.SetRasterizer(m_impl->activeRasterizer);
}

#if NOVA_UI_ENABLE_DESKTOP_RASTERIZER
DesktopGlyphRasterizer* UiSystem::GetDesktopRasterizer() noexcept {
    return IsInitialized() ? &m_impl->desktopRasterizer : nullptr;
}
#endif

Result<void> UiSystem::LoadFontFaceFromMemory(StringView family, Span<const uint8_t> fontBytes, uint16_t weight,
                                              bool italic, bool fallback) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (family.IsEmpty()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "font family is empty", 2));
    }
    const bool ok = Rml::LoadFontFace(
        Rml::Span<const Rml::byte>(fontBytes.Data(), fontBytes.Size()),
        Rml::String(family.Data(), family.Size()),
        italic ? Rml::Style::FontStyle::Italic : Rml::Style::FontStyle::Normal,
        static_cast<Rml::Style::FontWeight>(weight), fallback);
    if (!ok) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InternalError, "Rml::LoadFontFace failed", 3));
    }
    for (uint32_t i = 0; i < kMaxContexts; ++i) {
        if (m_impl->contexts[i].alive) {
            m_impl->contexts[i].dirty = true;
        }
    }
    return Result<void>::Success();
}

DynamicGlyphAtlas* UiSystem::GetAtlas() noexcept { return IsInitialized() ? &m_impl->atlas : nullptr; }

const DynamicGlyphAtlas* UiSystem::GetAtlas() const noexcept { return IsInitialized() ? &m_impl->atlas : nullptr; }

Result<UiTextMetrics> UiSystem::MeasureText(StringView utf8, int32_t pixelSize, float scale) noexcept {
    if (!IsInitialized()) {
        return Result<UiTextMetrics>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    SyncWebFontLayout(*m_impl);
    return m_impl->fontEngine.MeasureDetailed(utf8, pixelSize, scale);
}

void UiSystem::InvalidateCodepointAndBumpFonts(uint32_t codepoint) noexcept {
    if (!IsInitialized()) {
        return;
    }
    (void)m_impl->atlas.InvalidateCodepoint(codepoint);
    m_impl->fontEngine.OnAtlasPageEvicted();
    for (uint32_t i = 0; i < kMaxContexts; ++i) {
        if (m_impl->contexts[i].alive) {
            m_impl->contexts[i].dirty = true;
        }
    }
}

int32_t UiSystem::GetPrimaryFontVersion(int32_t pixelSize) const noexcept {
    if (!IsInitialized()) {
        return 0;
    }
    return m_impl->fontEngine.PrimaryFontVersion(pixelSize);
}

Result<UiElementHandle> UiSystem::FindElementById(UiContextHandle context, UiDocumentHandle doc,
                                                  StringView elementId) noexcept {
    if (!IsInitialized()) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<UiElementHandle>::Failure(
            MakeUiError(ErrorCode::StaleLease, "document handle is stale or closed", 2));
    }
    Rml::Element* el = targetDoc->GetElementById(ToRmlStringSafe(elementId));
    if (el == nullptr) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::NotFound, "element id not found", 3));
    }
    const UiElementHandle h = m_impl->RegisterElementHandle(*ctx, context.slot, el);
    if (!h.IsValid()) {
        return Result<UiElementHandle>::Failure(MakeUiError(ErrorCode::OutOfCapacity, "element handle table full", 4));
    }
    return Result<UiElementHandle>::Success(h);
}

Result<void> UiSystem::SetElementText(UiElementHandle element, StringView utf8Text) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    // Safe plain-text node replacement: eliminates RML/HTML tag injection & skips dirty marking when unchanged.
    if (SetElementPlainTextSafe(el, utf8Text)) {
        ctx->dirty = true;
    }
    return Result<void>::Success();
}

Result<void> UiSystem::GetElementText(UiElementHandle element, UiFixedText<256>& outText) const noexcept {
    outText.Clear();
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    Rml::Element* el = m_impl->ResolveElementHandle(element);
    if (el == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    ExtractElementPlainText(el, outText);
    return Result<void>::Success();
}

Result<void> UiSystem::SetElementClass(UiElementHandle element, StringView className, bool active) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    const Rml::String cls = ToRmlStringSafe(className);
    if (el->IsClassSet(cls) != active) {
        el->SetClass(cls, active);
        ctx->dirty = true;
    }
    return Result<void>::Success();
}

Result<void> UiSystem::SetElementVisible(UiElementHandle element, bool visible) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    const bool currentlyHidden = (el->GetDisplay() == Rml::Style::Display::None);
    if (visible) {
        if (!currentlyHidden) {
            return Result<void>::Success();
        }
        // Remove inline override first and recompute computed properties so stylesheet display (e.g. display:flex) is preserved!
        el->RemoveProperty(Rml::PropertyId::Display);
        if (Rml::ElementDocument* doc = el->GetOwnerDocument(); doc != nullptr) {
            const auto failures = FontFailures(m_impl->atlas);
            doc->UpdateDocument();
            if (FontFailures(m_impl->atlas) != failures) RejectFontLayout(*ctx);
        }
        if (el->GetDisplay() == Rml::Style::Display::None) {
            el->SetProperty("display", "block");
        }
        ctx->dirty = true;
    } else {
        if (currentlyHidden) {
            return Result<void>::Success();
        }
        el->SetProperty("display", "none");
        ctx->dirty = true;
    }
    return Result<void>::Success();
}

bool UiSystem::IsHitTarget(UiElementHandle element) const noexcept {
    ContextSlot* ctx = nullptr;
    auto* el = m_impl ? m_impl->ResolveElementHandle(element, &ctx) : nullptr;
    if (!el || ctx->pendingResize || !ctx->inputEnabled || !IsElementVisibleChain(el)) {
        return false;
    }
    const auto r = ReadElementBorderRect(el);
    if (r.IsEmpty()) {
        return false;
    }
    auto* hit = ctx->rmlContext->GetElementAtPoint(
        Rml::Vector2f(static_cast<float>(r.CenterX()), static_cast<float>(r.CenterY())));
    for (; hit; hit = hit->GetParentNode()) {
        if (hit == el) {
            return true;
        }
    }
    return false;
}

Result<UiRectI> UiSystem::GetElementRect(UiElementHandle element) const noexcept {
    if (!IsInitialized()) {
        return Result<UiRectI>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    Rml::Element* el = m_impl->ResolveElementHandle(element);
    if (el == nullptr) {
        return Result<UiRectI>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    return Result<UiRectI>::Success(ReadElementBorderRect(el));
}

Result<void> UiSystem::CaptureDomSnapshot(UiContextHandle context, UiDocumentHandle doc, AllocatorContext allocator,
                                          UiDomSnapshot& outSnapshot) const noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidArgument, "invalid snapshot allocator", 2));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    Rml::ElementDocument* targetDoc = ctx != nullptr ? m_impl->ResolveDocumentHandle(*ctx, doc) : nullptr;
    if (ctx == nullptr || targetDoc == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "document handle is stale or closed", 3));
    }

    outSnapshot.layoutVersion = ctx->stats.layoutVersion;
    outSnapshot.viewportWidth = ctx->width;
    outSnapshot.viewportHeight = ctx->height;
    outSnapshot.dpr = ctx->dpr;
    outSnapshot.nodes = Array<UiDomNodeSnapshot>(allocator);
    outSnapshot.visibleCount = 0u;
    outSnapshot.hiddenCount = 0u;
    outSnapshot.overflowCount = 0u;
    if (!outSnapshot.nodes.Reserve(64u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM snapshot reserve failed", 4));
    }

    Array<Rml::Element*> stack(allocator);
    if (!stack.Reserve(64u)) {
        return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM traverse stack OOM", 5));
    }
    (void)stack.TryPushBack(targetDoc);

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
        const Rml::String& idStr = el->GetId();
        node.id.Assign(StringView(idStr.c_str(), idStr.size()));
        node.tag.Assign(StringView(tagName.c_str(), tagName.size()));
        ExtractElementPlainText(el, node.text);
        node.hitRect = ReadElementBorderRect(el);

        const bool visChain = IsElementVisibleChain(el);
        node.zeroSize = node.hitRect.IsEmpty();
        node.visible = visChain && !node.zeroSize;
        node.overflowsViewport =
            node.visible &&
            (node.hitRect.x < 0 || node.hitRect.y < 0 ||
             (static_cast<int64_t>(node.hitRect.x) + static_cast<int64_t>(node.hitRect.width)) > ctx->width ||
             (static_cast<int64_t>(node.hitRect.y) + static_cast<int64_t>(node.hitRect.height)) > ctx->height);

        const bool hasClickAttr = el->HasAttribute("data-event-click") || tagName == "button" || tagName == "input";
        node.clickable = node.visible && hasClickAttr;
        // Dynamically backed element table with O(1) index never exhausts at 256 nodes;
        // only allocate handles for addressable/interactive elements or already-registered elements.
        if (!idStr.empty() || hasClickAttr || el == targetDoc) {
            node.handle = m_impl->RegisterElementHandle(*ctx, context.slot, el);
        }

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
                return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM snapshot grow failed", 6));
            }
        }
        if (!outSnapshot.nodes.TryPushBack(node)) {
            return Result<void>::Failure(MakeUiError(ErrorCode::OutOfMemory, "DOM snapshot push failed", 7));
        }

        const int childCount = el->GetNumChildren(false);
        for (int i = childCount - 1; i >= 0; --i) {
            Rml::Element* child = el->GetChild(i);
            if (child != nullptr && child->GetTagName() != "#text") {
                if (stack.Size() >= stack.Capacity()) {
                    if (!stack.Reserve(stack.Capacity() * 2u + 32u)) {
                        return Result<void>::Failure(
                            MakeUiError(ErrorCode::OutOfMemory, "DOM traverse stack grow failed", 8));
                    }
                }
                if (!stack.TryPushBack(child)) {
                    return Result<void>::Failure(
                        MakeUiError(ErrorCode::OutOfMemory, "DOM traverse stack push failed", 9));
                }
            }
        }
    }

    return Result<void>::Success();
}

Result<bool> UiSystem::ProcessPointerMove(UiContextHandle context, int32_t x, int32_t y, uint64_t sequence) noexcept {
    return ProcessPointerMoveWithModifiers(context, x, y, 0u, sequence);
}

Result<bool> UiSystem::ProcessPointerMoveWithModifiers(UiContextHandle context, int32_t x, int32_t y,
                                                       uint32_t modifiers, uint64_t /*sequence*/) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    Rml::Element* prevHover = ctx->rmlContext->GetHoverElement();
    const bool notConsumed = ctx->rmlContext->ProcessMouseMove(x, y, TranslateModifiersToRml(modifiers));
    Rml::Element* nextHover = ctx->rmlContext->GetHoverElement();
    // Avoid unconditional dirty marking when hovering empty world space with unchanged hover target!
    // RmlUi also consumes a move over the document body. An unchanged body
    // does not imply a layout change, unlike a drag over a control.
    if (nextHover != prevHover ||
        (!notConsumed && nextHover != nullptr && nextHover != ctx->activeDocument)) {
        ctx->dirty = true;
    }
    return Result<bool>::Success(!notConsumed || ctx->modalActive);
}

Result<bool> UiSystem::ProcessPointerButton(UiContextHandle context, int32_t buttonIndex, bool pressed, int32_t x,
                                            int32_t y, uint32_t modifiers, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }
    const int rmlMods = TranslateModifiersToRml(modifiers);
    Rml::Element* hitEl =
        ctx->rmlContext->GetElementAtPoint(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y)));
    if (hitEl != nullptr && !IsElementVisibleChain(hitEl)) {
        ++ctx->stats.hiddenClickRejections;
        if (ctx->modalActive) {
            ++ctx->stats.modalBlockedClicks;
            return Result<bool>::Success(true);
        }
        return Result<bool>::Success(false);
    }

    const bool uiHitElement = (hitEl != nullptr && hitEl != ctx->activeDocument && IsElementVisibleChain(hitEl));
    bool consumedByRml = false;
    if (uiHitElement || !pressed) {
        ctx->rmlContext->ProcessMouseMove(x, y, rmlMods);
        const bool notConsumed = pressed ? ctx->rmlContext->ProcessMouseButtonDown(buttonIndex, rmlMods)
                                         : ctx->rmlContext->ProcessMouseButtonUp(buttonIndex, rmlMods);
        consumedByRml = !notConsumed;
        if (uiHitElement || consumedByRml) {
            ctx->dirty = true;
        }
    }
    if (ctx->modalActive) {
        if (!uiHitElement) {
            ++ctx->stats.modalBlockedClicks;
        }
        return Result<bool>::Success(true);
    }
    return Result<bool>::Success(uiHitElement || consumedByRml);
}

Result<bool> UiSystem::ProcessPointerWheel(UiContextHandle context, float deltaX, float deltaY, uint32_t modifiers,
                                           uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (!std::isfinite(deltaX) || !std::isfinite(deltaY)) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidArgument, "non-finite wheel delta rejected", 4));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }
    const bool notConsumed =
        ctx->rmlContext->ProcessMouseWheel(Rml::Vector2f(deltaX, deltaY), TranslateModifiersToRml(modifiers));
    if (!notConsumed) {
        ctx->dirty = true;
    }
    return Result<bool>::Success(!notConsumed || ctx->modalActive);
}

Result<void> UiSystem::ProcessMouseLeave(UiContextHandle context) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    Rml::Element* prevHover = ctx->rmlContext->GetHoverElement();
    (void)ctx->rmlContext->ProcessMouseLeave();
    if (prevHover != nullptr) {
        ctx->dirty = true;
    }
    return Result<void>::Success();
}

Result<bool> UiSystem::ProcessPointerClick(UiContextHandle context, int32_t x, int32_t y, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }

    Rml::Element* hitEl =
        ctx->rmlContext->GetElementAtPoint(Rml::Vector2f(static_cast<float>(x), static_cast<float>(y)));
    if (hitEl != nullptr && !IsElementVisibleChain(hitEl)) {
        ++ctx->stats.hiddenClickRejections;
        if (ctx->modalActive) {
            ++ctx->stats.modalBlockedClicks;
            return Result<bool>::Success(true);
        }
        return Result<bool>::Success(false);
    }

    // Check layout-cached hidden element rects (ZERO heap allocation, ZERO full-DOM DFS scan on empty click!).
    if (hitEl == nullptr || hitEl == ctx->activeDocument) {
        for (size_t i = 0u; i < ctx->hiddenElementRects.Size(); ++i) {
            if (ctx->hiddenElementRects.Data()[i].Contains(x, y)) {
                ++ctx->stats.hiddenClickRejections;
                break;
            }
        }
    }

    const bool uiHitElement = (hitEl != nullptr && hitEl != ctx->activeDocument && IsElementVisibleChain(hitEl));
    if (uiHitElement) {
        ctx->rmlContext->ProcessMouseMove(x, y, 0);
        (void)ctx->rmlContext->ProcessMouseButtonDown(0, 0);
        (void)ctx->rmlContext->ProcessMouseButtonUp(0, 0);
        ctx->dirty = true;
    }

    if (ctx->modalActive) {
        if (!uiHitElement ||
            (!ctx->modalBackdropId.IsEmpty() && hitEl != nullptr &&
             StringView(hitEl->GetId().c_str(), hitEl->GetId().size()) == ctx->modalBackdropId.View())) {
            ++ctx->stats.modalBlockedClicks;
        }
        return Result<bool>::Success(true);
    }

    return Result<bool>::Success(uiHitElement);
}

Result<void> UiSystem::SetModalActive(UiContextHandle context, bool modalActive,
                                      StringView backdropElementId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    if (ctx->modalActive != modalActive) {
        ctx->keyCapture.SuppressHeldKeysUntilRelease();
    }
    ctx->modalActive = modalActive;
    ctx->modalBackdropId.Assign(backdropElementId);
    return Result<void>::Success();
}

Result<bool> UiSystem::ProcessKeyEvent(UiContextHandle context, uint32_t keyCode, bool pressed,
                                       uint64_t sequence) noexcept {
    return ProcessKeyEventWithModifiers(context, keyCode, pressed, 0u, sequence);
}

Result<bool> UiSystem::ProcessKeyEventWithModifiers(UiContextHandle context, uint32_t keyCode, bool pressed,
                                                    uint32_t modifiers, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }

    (void)UiWindowStackBridge::DispatchFocusedKey(*this, context, keyCode, pressed, modifiers);
    const bool newGameplayEdge = ctx->keyCapture.OnKeyEvent(keyCode, pressed, ctx->modalActive);
    return Result<bool>::Success(newGameplayEdge);
}

bool UiWindowStackBridge::DispatchFocusedKey(UiSystem& ui, UiContextHandle context, uint32_t keyCode,
                                             bool pressed, uint32_t modifiers) noexcept {
    auto* ctx = ui.IsInitialized() ? ui.m_impl->ResolveContext(context) : nullptr;
    if (!ctx || !ctx->rmlContext || ctx->localeBlocked || !ctx->inputEnabled) return false;
    const Rml::Input::KeyIdentifier rmlKey = TranslateKeyCodeToRml(keyCode);
    if (rmlKey != Rml::Input::KI_UNKNOWN) {
        const int rmlMods = TranslateModifiersToRml(modifiers);
        const bool enter = rmlKey == Rml::Input::KI_RETURN || rmlKey == Rml::Input::KI_NUMPADENTER;
        const int shortcuts = Rml::Input::KM_CTRL | Rml::Input::KM_ALT | Rml::Input::KM_META;
        const uint64_t target =
            pressed && enter && !(rmlMods & shortcuts) && !ctx->ime.composing ? ui.TextInputGeneration(context) : 0u;

        const bool notConsumed =
            pressed ? ctx->rmlContext->ProcessKeyDown(rmlKey, rmlMods) : ctx->rmlContext->ProcessKeyUp(rmlKey, rmlMods);
        if (!notConsumed) {
            // RmlUi 6.1 handles single-line submit in KeyDown, but a textarea
            // requires a separate LF. A key handler may have replaced the editor.
            if (target != 0u && ui.TextInputGeneration(context) == target && !ctx->ime.composing &&
                ctx->rmlContext->GetFocusElement()->GetTagName() == "textarea") {
                (void)ui.ProcessTextInput(context, StringView("\n"));
            }
            ctx->dirty = true;
            return true;
        }
    }
    return false;
}

Result<bool> UiSystem::ProcessTextInput(UiContextHandle context, StringView utf8Text, uint64_t sequence) noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        if (ctx != nullptr) {
            ++ctx->stats.lateEventsIgnored;
        } else {
            ++m_impl->globalLateEventsIgnored;
        }
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (ctx->localeBlocked || !ctx->inputEnabled) {
        ++ctx->stats.inputBlockedBeforeLayoutCount;
        return Result<bool>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UI input disabled until initial layout completes", 3));
    }
    if (sequence != 0u) {
        ctx->nextSourceSequence = sequence;
    }
    if (utf8Text.IsEmpty()) {
        return Result<bool>::Success(false);
    }
    const bool notConsumed = ctx->rmlContext->ProcessTextInput(ToRmlStringSafe(utf8Text));
    if (!notConsumed) {
        ctx->dirty = true;
    }
    return Result<bool>::Success(!notConsumed || ctx->modalActive);
}

bool UiSystem::ConsumeGameplayKeyEdge(UiContextHandle context, uint32_t keyCode) noexcept {
    if (!IsInitialized()) {
        return false;
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return false;
    }
    return ctx->keyCapture.ConsumePendingEdge(keyCode);
}

namespace {
void InterruptImeOnFocusChange(ContextSlot& ctx, Rml::Element* next) noexcept {
    if (!ctx.ime.composing || ctx.focusedElement == next) {
        return;
    }
    if (ctx.focusedElement != nullptr && IsDocumentAliveInContext(ctx.rmlContext, ctx.focusedElementOwner)) {
        ctx.focusedElement->SetAttribute("data-ime-preedit", "");
    }
    ctx.ime.composing = false;
    ctx.ime.preeditText.Clear();
    ctx.imeInterrupted = true;
    ctx.dirty = true;
}
} // namespace

Result<void> UiSystem::FocusElement(UiElementHandle element) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = nullptr;
    Rml::Element* el = m_impl->ResolveElementHandle(element, &ctx);
    if (el == nullptr || ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::StaleLease, "element handle is stale or invalid", 2));
    }
    el->Focus();
    InterruptImeOnFocusChange(*ctx, el);
    ctx->focusedElement = el;
    ctx->focusedElementOwner = el->GetOwnerDocument();
    const Rml::String& id = el->GetId();
    ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
    ExtractElementPlainText(el, ctx->ime.committedValue);
    ctx->ime.caretPos = static_cast<int32_t>(ctx->ime.committedValue.length);
    return Result<void>::Success();
}

namespace {
Rml::Element* EditableFocus(const ContextSlot* ctx) noexcept {
    if (ctx == nullptr || !ctx->inputEnabled || ctx->localeBlocked || ctx->activeDocument == nullptr ||
        ctx->rmlContext == nullptr) {
        return nullptr;
    }
    // Mouse and keyboard navigation may have moved focus since FocusElement().
    Rml::Element* element = ctx->rmlContext->GetFocusElement();
    if (element == nullptr || !IsDocumentAliveInContext(ctx->rmlContext, element->GetOwnerDocument()) ||
        (ctx->modalActive && element->GetOwnerDocument() != ctx->activeDocument) || !IsElementVisibleChain(element) ||
        element->HasAttribute("disabled") || element->HasAttribute("readonly")) {
        return nullptr;
    }
    if (element->GetTagName() == "textarea") {
        return element;
    }
    if (element->GetTagName() != "input") {
        return nullptr;
    }
    const Rml::String type = element->GetAttribute<Rml::String>("type", "text");
    return (type == "text" || type == "password") ? element : nullptr;
}

void SyncEditableFocus(ContextSlot& ctx, Rml::Element& element) noexcept {
    InterruptImeOnFocusChange(ctx, &element);
    ctx.focusedElement = &element;
    ctx.focusedElementOwner = element.GetOwnerDocument();
    const Rml::String& id = element.GetId();
    ctx.ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
    ExtractElementPlainText(&element, ctx.ime.committedValue);
    ctx.ime.caretPos = static_cast<int32_t>(ctx.ime.committedValue.length);
}

// Some authored documents explicitly focus a text-bearing div. Never let a
// form control rejected by EditableFocus fall back to direct value writes.
bool CanUseImeTextElement(const ContextSlot& ctx) noexcept {
    Rml::Element* el = ctx.focusedElement;
    return el != nullptr && ctx.inputEnabled && !ctx.localeBlocked &&
           ctx.focusedElementOwner == ctx.activeDocument && IsElementVisibleChain(el) &&
           el->GetTagName() != "input" && el->GetTagName() != "textarea" &&
           !el->HasAttribute("disabled") && !el->HasAttribute("readonly");
}
} // namespace

bool UiSystem::WantsTextInput(UiContextHandle context) const noexcept {
    return TextInputGeneration(context) != 0u;
}

uint64_t UiSystem::TextInputGeneration(UiContextHandle context) const noexcept {
    const auto* ctx = IsInitialized() ? m_impl->ResolveContextConst(context) : nullptr;
    return EditableFocus(ctx) ? ctx->keyboard.generation : 0u;
}

bool UiSystem::QueryTextCaret(UiContextHandle context, float& x, float& y, float& height) const noexcept {
    if (!WantsTextInput(context)) return false;
    const auto& caret = m_impl->ResolveContextConst(context)->keyboard.caret;
    if (!(caret.lineHeight > 0.0f)) return false;
    x = caret.position.x;
    y = caret.position.y;
    height = caret.lineHeight;
    return true;
}

Result<void> UiSystem::ImeSetComposition(UiContextHandle context, StringView preeditUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (preeditUtf8.Size() >= sizeof(ctx->ime.preeditText.data)) {
        return MakeUiError(ErrorCode::OutOfCapacity, "IME preedit too long", 4);
    }
    if (preeditUtf8.ContainsEmbeddedNul() || !preeditUtf8.CheckUtf8().IsValid()) {
        return MakeUiError(ErrorCode::InvalidArgument, "invalid IME preedit", 5);
    }
    if (Rml::Element* editable = EditableFocus(ctx)) {
        SyncEditableFocus(*ctx, *editable);
    } else if (!CanUseImeTextElement(*ctx)) {
        return MakeUiError(ErrorCode::InvalidState, "no focused element for IME", 3);
    }
    ctx->imeInterrupted = false;
    ctx->ime.composing = !preeditUtf8.IsEmpty();
    ctx->ime.preeditText.Assign(preeditUtf8);
    ctx->focusedElement->SetAttribute("data-ime-preedit", ToRmlStringSafe(preeditUtf8));
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::ImeCommitComposition(UiContextHandle context, StringView commitUtf8) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    if (commitUtf8.IsEmpty() || commitUtf8.ContainsEmbeddedNul() || !commitUtf8.CheckUtf8().IsValid()) {
        return MakeUiError(ErrorCode::InvalidArgument, "invalid IME commit", 5);
    }
    Rml::Element* editable = EditableFocus(ctx);
    if (editable != nullptr) {
        SyncEditableFocus(*ctx, *editable);
    } else if (!CanUseImeTextElement(*ctx)) {
        return MakeUiError(ErrorCode::InvalidState, "no focused element for IME", 3);
    }
    if (ctx->imeInterrupted) {
        return MakeUiError(ErrorCode::StaleLease, "IME target changed during composition", 6);
    }
    if (commitUtf8.Size() >= sizeof(ctx->ime.committedValue.data) - ctx->ime.committedValue.length) {
        return MakeUiError(ErrorCode::OutOfCapacity, "IME commit too long", 4);
    }
    ctx->ime.composing = false;
    ctx->ime.preeditText.Clear();
    if (editable != nullptr) {
        // Use the live control's selection and caret. Replacing its value from
        // the IME snapshot would discard intervening ordinary text events.
        editable->SetAttribute("data-ime-preedit", "");
        auto input = ProcessTextInput(context, commitUtf8);
        if (input.IsErr()) {
            return input.GetError();
        }
        ctx = m_impl->ResolveContext(context);
        if (EditableFocus(ctx) == editable) {
            SyncEditableFocus(*ctx, *editable);
            ctx->dirty = true;
        }
        return Result<void>::Success();
    }
    ctx->ime.committedValue.Append(commitUtf8);
    ctx->ime.caretPos = static_cast<int32_t>(ctx->ime.committedValue.length);
    ctx->focusedElement->SetAttribute("data-ime-preedit", "");
    const Rml::String committed(ctx->ime.committedValue.CStr(), ctx->ime.committedValue.length);
    ctx->focusedElement->SetAttribute("value", committed);
    if (ctx->focusedElement->GetTagName() != "input") {
        (void)SetElementPlainTextSafe(ctx->focusedElement, ctx->ime.committedValue.View());
    }
    ctx->dirty = true;
    return Result<void>::Success();
}

Result<void> UiSystem::ImeCancelComposition(UiContextHandle context) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->activeDocument == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "context or document closed", 2));
    }
    const bool wasComposing = ctx->ime.composing || !ctx->ime.preeditText.IsEmpty();
    ctx->imeInterrupted = false;
    ctx->ime.composing = false;
    ctx->ime.preeditText.Clear();
    if (ctx->focusedElement != nullptr) {
        ctx->focusedElement->SetAttribute("data-ime-preedit", "");
    }
    if (wasComposing) {
        ctx->dirty = true;
    }
    return Result<void>::Success();
}

UiImeState UiSystem::GetImeState(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return UiImeState{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    return ctx != nullptr ? ctx->ime : UiImeState{};
}

UiRenderStats UiSystem::GetRenderStats() const noexcept {
    if (!IsInitialized()) {
        return UiRenderStats{};
    }
    return m_impl->renderInterface.GetStats();
}

Span<const UiDrawRecord> UiSystem::LastFrameDraws() const noexcept {
    if (!IsInitialized()) {
        return Span<const UiDrawRecord>{};
    }
    return m_impl->renderInterface.LastFrameDraws();
}

UiContextStats UiSystem::GetContextStats(UiContextHandle context) const noexcept {
    if (!IsInitialized()) {
        return UiContextStats{};
    }
    const ContextSlot* ctx = m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        UiContextStats st{};
        st.lateEventsIgnored = m_impl->globalLateEventsIgnored;
        return st;
    }
    UiContextStats st = ctx->stats;
    st.fontVersionBumps = m_impl->fontEngine.VersionBumpCount();
    st.generateStringCalls = m_impl->fontEngine.GenerateStringCallCount();
    return st;
}

#if !defined(NOVA_SHIPPING) || (NOVA_SHIPPING == 0)
Result<bool> UiSystem::TestInvalidIndexRejection() noexcept {
    if (!IsInitialized()) {
        return Result<bool>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return Result<bool>::Success(m_impl->renderInterface.RunInvalidIndexSelfTest());
}

Result<UiStaleTextureTestResult> UiSystem::TestStaleTextureRejection() noexcept {
    if (!IsInitialized()) {
        return Result<UiStaleTextureTestResult>::Failure(
            MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    return Result<UiStaleTextureTestResult>::Success(m_impl->renderInterface.RunStaleTextureSelfTest());
}
#endif

// ---- UiWindowStackBridge internal accessors (all 20 signatures preserved verbatim for WP-09) ----

AllocatorContext UiWindowStackBridge::GetAllocator(const UiSystem& ui) noexcept {
    return ui.IsInitialized() ? ui.m_impl->allocator : AllocatorContext{};
}

Rml::Context* UiWindowStackBridge::GetRmlContext(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return nullptr;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    return ctx != nullptr ? ctx->rmlContext : nullptr;
}

const Rml::Context* UiWindowStackBridge::GetRmlContextConst(const UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return nullptr;
    }
    const ContextSlot* ctx = ui.m_impl->ResolveContextConst(context);
    return ctx != nullptr ? ctx->rmlContext : nullptr;
}

const String* UiWindowStackBridge::ReadVirtualFile(UiSystem& ui, UiContextHandle context, StringView path,
                                                   bool* outFailed) noexcept {
    if (!ui.IsInitialized()) {
        if (outFailed != nullptr) {
            *outFailed = true;
        }
        return nullptr;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    const String* content = ui.m_impl->fileInterface.TryReadFile(path, outFailed);
    if ((content == nullptr || (outFailed != nullptr && *outFailed)) && ctx != nullptr) {
        ++ctx->stats.fileLoadFailures;
    }
    return content;
}

Result<void> UiWindowStackBridge::ValidateRmlStylesheets(UiSystem& ui, UiContextHandle context,
                                                         StringView rmlUtf8, StringView sourceName) noexcept {
    if (!ui.IsInitialized()) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidState, "UiSystem not initialized", 1));
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return Result<void>::Failure(MakeUiError(ErrorCode::InvalidHandle, "invalid context handle", 2));
    }
    return ui.m_impl->ValidateRmlStylesheets(rmlUtf8, *ctx, sourceName);
}

bool UiWindowStackBridge::ValidateRcssSyntax(StringView rcss) noexcept { return detail::ValidateRcssSyntax(rcss); }

uint64_t UiWindowStackBridge::GetSystemErrorCount(const UiSystem& ui) noexcept {
    return ui.IsInitialized() ? ui.m_impl->systemInterface.ErrorCount() : 0u;
}

void UiWindowStackBridge::RecordMalformedStyleRejection(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.malformedStyleRejections;
    }
}

void UiWindowStackBridge::RecordFileLoadFailure(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.fileLoadFailures;
    }
}

void UiWindowStackBridge::RecordModalBlockedClick(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.modalBlockedClicks;
    }
}

void UiWindowStackBridge::RecordHiddenClickRejection(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ++ctx->stats.hiddenClickRejections;
    }
}

void UiWindowStackBridge::SyncContextState(UiSystem& ui, UiContextHandle context, Rml::ElementDocument* topDocument,
                                           bool modalBarrierActive, StringView modalBackdropId,
                                           Rml::Element* focusedElement, bool markDirty, bool enableInput) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return;
    }
    ui.m_impl->PruneStaleElementHandles(*ctx);
    Rml::ElementDocument* effectiveTop =
        (topDocument != nullptr && IsDocumentAliveInContext(ctx->rmlContext, topDocument)) ? topDocument : nullptr;
    if (effectiveTop == nullptr) {
        effectiveTop = FindTopLiveDocument(ctx->rmlContext);
    }
    const bool activeDocChanged = (ctx->activeDocument != effectiveTop);
    ctx->activeDocument = effectiveTop;
    ctx->modalActive = modalBarrierActive;
    ctx->modalBackdropId.Assign(modalBackdropId);
    Rml::Element* effectiveFocus = nullptr;
    Rml::ElementDocument* effectiveFocusOwner = nullptr;
    if (focusedElement != nullptr) {
        Rml::ElementDocument* fOwner = focusedElement->GetOwnerDocument();
        if (IsDocumentAliveInContext(ctx->rmlContext, fOwner)) {
            effectiveFocus = focusedElement;
            effectiveFocusOwner = fOwner;
        }
    } else if (effectiveTop != nullptr && ctx->rmlContext != nullptr) {
        Rml::Element* rmlFocus = ctx->rmlContext->GetFocusElement();
        if (rmlFocus != nullptr) {
            Rml::ElementDocument* fOwner = rmlFocus->GetOwnerDocument();
            if (IsDocumentAliveInContext(ctx->rmlContext, fOwner)) {
                effectiveFocus = rmlFocus;
                effectiveFocusOwner = fOwner;
            }
        }
    }
    InterruptImeOnFocusChange(*ctx, effectiveFocus);
    ctx->focusedElement = effectiveFocus;
    ctx->focusedElementOwner = effectiveFocusOwner;
    if (effectiveFocus != nullptr) {
        const Rml::String& id = effectiveFocus->GetId();
        ctx->ime.focusedElementId.Assign(StringView(id.c_str(), id.size()));
    } else {
        ctx->ime.focusedElementId.Clear();
        ctx->ime.composing = false;
        ctx->ime.preeditText.Clear();
    }
    if (effectiveTop == nullptr) {
        ctx->initialLayoutDone = false;
        ctx->inputEnabled = false;
    } else if (enableInput && !ctx->retryFontLayout) {
        ctx->initialLayoutDone = true;
        ctx->inputEnabled = true;
    }
    if (activeDocChanged) {
        ui.m_impl->RefreshHiddenElementRectCache(*ctx);
    }
    if (markDirty) {
        ctx->dirty = true;
    }
}

void UiWindowStackBridge::NotifyDocumentClosing(UiSystem& ui, UiContextHandle context,
                                                const Rml::ElementDocument* doc) noexcept {
    if (!ui.IsInitialized() || doc == nullptr) {
        return;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return;
    }
    ui.m_impl->PruneStaleElementHandles(*ctx, doc);
}

void UiWindowStackBridge::InterruptHostTextInput(UiSystem& ui, UiContextHandle context) noexcept {
    auto* ctx = ui.IsInitialized() ? ui.m_impl->ResolveContext(context) : nullptr;
    if (!ctx) return;
    InterruptImeOnFocusChange(*ctx, nullptr);
    // Platform blur leaves DOM focus intact. Resume on the same control with
    // a fresh token so callbacks from the previous connection stay invalid.
    if (ctx->keyboard.input) ctx->keyboard.OnActivate(ctx->keyboard.input);
}

void UiWindowStackBridge::SuppressHeldKeysOnBarrierChange(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ctx->keyCapture.SuppressHeldKeysUntilRelease();
    }
}

bool UiWindowStackBridge::ProcessKeyCapture(UiSystem& ui, UiContextHandle context, uint32_t keyCode, bool pressed,
                                            bool modalBarrierActive) noexcept {
    if (!ui.IsInitialized()) {
        return false;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return false;
    }
    return ctx->keyCapture.OnKeyEvent(keyCode, pressed, modalBarrierActive);
}

void UiWindowStackBridge::SetNextSourceSequence(UiSystem& ui, UiContextHandle context, uint64_t sequence) noexcept {
    if (!ui.IsInitialized() || sequence == 0u) {
        return;
    }
    if (ContextSlot* ctx = ui.m_impl->ResolveContext(context); ctx != nullptr) {
        ctx->nextSourceSequence = sequence;
    }
}

bool UiWindowStackBridge::GetContextViewport(const UiSystem& ui, UiContextHandle context, int32_t& outWidth,
                                             int32_t& outHeight, float& outDpr, uint64_t& outLayoutVersion) noexcept {
    if (!ui.IsInitialized()) {
        return false;
    }
    const ContextSlot* ctx = ui.m_impl->ResolveContextConst(context);
    if (ctx == nullptr) {
        return false;
    }
    outWidth = ctx->width;
    outHeight = ctx->height;
    outDpr = ctx->dpr;
    outLayoutVersion = ctx->stats.layoutVersion;
    return true;
}

void UiWindowStackBridge::PublishDocumentLayouts(UiSystem& ui, UiContextHandle context,
                                                 Rml::ElementDocument* document) noexcept {
    auto* ctx = ui.IsInitialized() ? ui.m_impl->ResolveContext(context) : nullptr;
    if (!ctx || !document || document->GetContext() != ctx->rmlContext) return;
    if (auto* tracked = rmlui_dynamic_cast<NovaTrackedDocument*>(document)) tracked->PublishLayouts(ctx->stats);
}

void UiWindowStackBridge::FlushContextUpdate(UiSystem& ui, UiContextHandle context) noexcept {
    if (!ui.IsInitialized()) {
        return;
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr || ctx->rmlContext == nullptr) {
        return;
    }
    SyncWebFontLayout(*ui.m_impl);
    FinishFields(*ctx, true);
    RunLayoutPass(*ui.m_impl, *ctx, LayoutPass::StackFlush, 0.0);
}

UiElementHandle UiWindowStackBridge::RegisterElementHandle(UiSystem& ui, UiContextHandle context,
                                                           Rml::Element* element) noexcept {
    if (!ui.IsInitialized() || element == nullptr) {
        return UiElementHandle{};
    }
    ContextSlot* ctx = ui.m_impl->ResolveContext(context);
    if (ctx == nullptr) {
        return UiElementHandle{};
    }
    return ui.m_impl->RegisterElementHandle(*ctx, context.slot, element);
}

bool UiWindowStackBridge::IsElementVisibleChain(Rml::Element* element) noexcept {
    return detail::IsElementVisibleChain(element);
}

UiRectI UiWindowStackBridge::ReadElementBorderRect(Rml::Element* element) noexcept {
    return detail::ReadElementBorderRect(element);
}

void UiWindowStackBridge::ExtractElementPlainText(const Rml::Element* element, UiFixedText<256>& outText) noexcept {
    detail::ExtractElementPlainText(element, outText);
}

} // namespace nova::ui
