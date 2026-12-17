#include "locale_id.hpp"

#include <string.h>
#include <utility>

namespace nova::i18n {
namespace {
// DFS marks: 0 unseen, 1 visiting, 2 + longest remaining path in edges
// for a completed node. A back edge marks the actual cycle entry.
constexpr uint8_t kVisiting = 1;
constexpr uint8_t kComplete = 2;
constexpr uint8_t kCycleEntry = UINT8_MAX;
static_assert(LocaleFallbackGraph::kMaxNodes + kComplete < kCycleEntry);

Error LocaleError(ErrorCode code, const char* source, const char* message, uint32_t position = 0) {
    return Error{code, StringView(source), StringView(message), position};
}

bool IsAlpha(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool IsDigit(char c) noexcept {
    return c >= '0' && c <= '9';
}
char Lower(char c) noexcept {
    return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c;
}
char Upper(char c) noexcept {
    return (c >= 'a' && c <= 'z') ? static_cast<char>(c - 32) : c;
}
bool AllAlpha(StringView view) noexcept {
    for (size_t i = 0; i < view.Size(); ++i) {
        if (!IsAlpha(view[i])) {
            return false;
        }
    }
    return view.Size() != 0;
}
bool AllDigit(StringView view) noexcept {
    for (size_t i = 0; i < view.Size(); ++i) {
        if (!IsDigit(view[i])) {
            return false;
        }
    }
    return view.Size() != 0;
}
} // namespace

bool IsRtlLanguage(StringView language) noexcept {
    static const char* const kRtl[] = {"ar", "he", "fa", "ur", "ps", "sd", "ug", "yi", "dv", "ckb"};
    for (size_t i = 0; i < sizeof(kRtl) / sizeof(kRtl[0]); ++i) {
        if (language == StringView(kRtl[i])) {
            return true;
        }
    }
    return false;
}

Result<LocaleId> ParseLocaleId(AllocatorContext allocator, StringView tag) noexcept {
    if (!allocator.IsValid()) {
        return LocaleError(ErrorCode::InvalidState, "LocaleId", "allocator unavailable");
    }
    if (tag.IsEmpty() || tag.Size() > 64 || tag.ContainsEmbeddedNul()) {
        return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "invalid BCP-47 tag", 0);
    }
    if (!ValidateUtf8(tag.Data(), tag.Size()).IsValid()) {
        return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "invalid UTF-8 in locale tag", 0);
    }
    for (size_t i = 0; i < tag.Size(); ++i) {
        const char c = tag[i];
        if (!IsAlpha(c) && !IsDigit(c) && c != '-') {
            return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "invalid BCP-47 character",
                               static_cast<uint32_t>(i));
        }
    }
    // Split into at most three nonempty subtags.
    StringView subtags[3];
    uint32_t count = 0;
    size_t start = 0;
    for (size_t i = 0; i <= tag.Size(); ++i) {
        if (i == tag.Size() || tag[i] == '-') {
            if (i == start) {
                return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "empty BCP-47 subtag",
                                   static_cast<uint32_t>(start));
            }
            if (count == 3) {
                return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "too many BCP-47 subtags",
                                   static_cast<uint32_t>(start));
            }
            subtags[count++] = tag.Substr(start, i - start);
            start = i + 1;
        }
    }
    if (count == 0) {
        return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "missing language", 0);
    }
    const StringView languageRaw = subtags[0];
    if (languageRaw.Size() < 2 || languageRaw.Size() > 3 || !AllAlpha(languageRaw)) {
        return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "invalid BCP-47 language", 0);
    }
    StringView scriptRaw;
    StringView regionRaw;
    uint32_t index = 1;
    if (index < count && subtags[index].Size() == 4 && AllAlpha(subtags[index])) {
        scriptRaw = subtags[index++];
    }
    if (index < count) {
        const StringView candidate = subtags[index];
        const bool alphaRegion = candidate.Size() == 2 && AllAlpha(candidate);
        const bool digitRegion = candidate.Size() == 3 && AllDigit(candidate);
        if (!alphaRegion && !digitRegion) {
            return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "invalid BCP-47 region", 0);
        }
        regionRaw = candidate;
        ++index;
    }
    if (index != count) {
        return LocaleError(ErrorCode::InvalidEncoding, "LocaleId", "unexpected BCP-47 subtag order",
                           static_cast<uint32_t>(tag.Size()));
    }
    LocaleId result(allocator);
    char normalized[16]{};
    for (size_t i = 0; i < languageRaw.Size(); ++i) {
        normalized[i] = Lower(languageRaw[i]);
    }
    if (!result.language.TryAssign(StringView(normalized, languageRaw.Size()))) {
        return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "language storage");
    }
    if (!scriptRaw.IsEmpty()) {
        for (size_t i = 0; i < scriptRaw.Size(); ++i) {
            normalized[i] = i == 0 ? Upper(scriptRaw[i]) : Lower(scriptRaw[i]);
        }
        if (!result.script.TryAssign(StringView(normalized, scriptRaw.Size()))) {
            return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "script storage");
        }
    }
    if (!regionRaw.IsEmpty()) {
        for (size_t i = 0; i < regionRaw.Size(); ++i) {
            normalized[i] = AllAlpha(regionRaw) ? Upper(regionRaw[i]) : regionRaw[i];
        }
        if (!result.region.TryAssign(StringView(normalized, regionRaw.Size()))) {
            return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "region storage");
        }
    }
    if (!result.tag.TryAssign(result.language.View())) {
        return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "tag storage");
    }
    if (!result.script.IsEmpty() && (!result.tag.TryAppend(StringView("-")) ||
                                     !result.tag.TryAppend(result.script.View()))) {
        return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "tag storage");
    }
    if (!result.region.IsEmpty() && (!result.tag.TryAppend(StringView("-")) ||
                                     !result.tag.TryAppend(result.region.View()))) {
        return LocaleError(ErrorCode::OutOfMemory, "LocaleId", "tag storage");
    }
    result.isRtl = IsRtlLanguage(result.language.View());
    return Result<LocaleId>::Success(std::move(result));
}

uint32_t LocaleFallbackGraph::FindIndex(StringView canonicalTag) const noexcept {
    for (uint32_t i = 0; i < m_count; ++i) {
        if (m_nodes[i].used && m_nodes[i].tag.View() == canonicalTag) {
            return i;
        }
    }
    return UINT32_MAX;
}

Result<void> LocaleFallbackGraph::AddLocale(StringView tag) noexcept {
    if (m_built) {
        return LocaleError(ErrorCode::InvalidState, "LocaleFallbackGraph", "graph already built");
    }
    auto parsed = ParseLocaleId(m_allocator, tag);
    if (!parsed) {
        return parsed.GetError();
    }
    LocaleId& id = parsed.Value();
    const uint32_t existing = FindIndex(id.Tag());
    if (existing != UINT32_MAX) {
        return LocaleError(ErrorCode::AlreadyExists, "LocaleFallbackGraph", "duplicate locale node", existing);
    }
    if (m_count >= kMaxNodes) {
        return LocaleError(ErrorCode::OutOfCapacity, "LocaleFallbackGraph", "locale node capacity", m_count);
    }
    Node& node = m_nodes[m_count];
    node.tag = std::move(id.tag);
    node.language = std::move(id.language);
    node.script = std::move(id.script);
    node.region = std::move(id.region);
    node.isRtl = id.isRtl;
    node.used = true;
    node.edgeCount = 0;
    ++m_count;
    return Result<void>::Success();
}

Result<void> LocaleFallbackGraph::AddFallback(StringView fromTag, StringView toTag) noexcept {
    if (m_built) {
        return LocaleError(ErrorCode::InvalidState, "LocaleFallbackGraph", "graph already built");
    }
    auto fromParsed = ParseLocaleId(m_allocator, fromTag);
    if (!fromParsed) {
        return fromParsed.GetError();
    }
    auto toParsed = ParseLocaleId(m_allocator, toTag);
    if (!toParsed) {
        return toParsed.GetError();
    }
    const uint32_t from = FindIndex(fromParsed.Value().Tag());
    const uint32_t to = FindIndex(toParsed.Value().Tag());
    if (from == UINT32_MAX || to == UINT32_MAX) {
        return LocaleError(ErrorCode::NotFound, "LocaleFallbackGraph", "fallback edge references unknown locale", from);
    }
    Node& node = m_nodes[from];
    for (uint32_t i = 0; i < node.edgeCount; ++i) {
        if (node.edges[i] == to) {
            return LocaleError(ErrorCode::AlreadyExists, "LocaleFallbackGraph", "duplicate fallback edge", from);
        }
    }
    if (node.edgeCount >= kMaxEdgesPerNode) {
        return LocaleError(ErrorCode::OutOfCapacity, "LocaleFallbackGraph", "fallback edge capacity", from);
    }
    node.edges[node.edgeCount++] = to;
    return Result<void>::Success();
}

bool LocaleFallbackGraph::CycleDfs(uint32_t node, uint8_t* color) const noexcept {
    color[node] = kVisiting;
    uint8_t longest = kComplete;
    const Node& entry = m_nodes[node];
    for (uint32_t i = 0; i < entry.edgeCount; ++i) {
        const uint32_t next = entry.edges[i];
        if (color[next] == kVisiting) {
            color[next] = kCycleEntry;
            return true;
        }
        if (color[next] == 0 && CycleDfs(next, color)) {
            return true;
        }
        if (color[next] >= longest) {
            longest = static_cast<uint8_t>(color[next] + 1);
        }
    }
    color[node] = longest;
    return false;
}

Result<void> LocaleFallbackGraph::Build() noexcept {
    if (m_built) {
        return LocaleError(ErrorCode::InvalidState, "LocaleFallbackGraph", "graph already built");
    }
    if (!m_allocator.IsValid()) {
        return LocaleError(ErrorCode::InvalidState, "LocaleFallbackGraph", "allocator unavailable");
    }
    uint8_t color[kMaxNodes]{};
    for (uint32_t i = 0; i < m_count; ++i) {
        if (color[i] == 0 && CycleDfs(i, color)) {
            for (uint32_t j = 0; j < m_count; ++j) {
                if (color[j] == kCycleEntry) {
                    return LocaleError(ErrorCode::CyclicDependency, "LocaleFallbackGraph", "cyclic fallback graph", j);
                }
            }
        }
    }
    // A broad DAG can resolve to more than depth + 1 distinct tags.
    // FillSnapshot separately checks its fixed output capacity.
    for (uint32_t i = 0; i < m_count; ++i) {
        if (color[i] > kComplete + kMaxDepth) {
            return LocaleError(ErrorCode::Overflow, "LocaleFallbackGraph", "fallback depth exceeds limit", i);
        }
    }
    m_built = true;
    return Result<void>::Success();
}

bool LocaleFallbackGraph::Contains(StringView tag) const noexcept {
    auto parsed = ParseLocaleId(m_allocator, tag);
    if (!parsed) {
        return false;
    }
    return FindIndex(parsed.Value().Tag()) != UINT32_MAX;
}

bool LocaleFallbackGraph::AppendChain(uint32_t node, bool* visited, uint32_t depth, Array<String>& out) const noexcept {
    if (visited[node] || depth > kMaxDepth) {
        return depth <= kMaxDepth;
    }
    visited[node] = true;
    String copy(out.GetAllocator());
    if (!copy.TryAssign(m_nodes[node].tag.View())) {
        return false;
    }
    if (!out.TryPushBack(std::move(copy))) {
        return false;
    }
    const Node& entry = m_nodes[node];
    for (uint32_t i = 0; i < entry.edgeCount; ++i) {
        if (!AppendChain(entry.edges[i], visited, depth + 1, out)) {
            return false;
        }
    }
    return true;
}

Result<void> LocaleFallbackGraph::ResolveChain(StringView tag, Array<String>& outChain) const noexcept {
    if (!m_built) {
        outChain.Clear();
        return LocaleError(ErrorCode::InvalidState, "LocaleFallbackGraph", "graph not built");
    }
    // The input may borrow a tag from the previous chain.
    auto parsed = ParseLocaleId(m_allocator, tag);
    outChain.Clear();
    if (!parsed) {
        return parsed.GetError();
    }
    const uint32_t index = FindIndex(parsed.Value().Tag());
    if (index == UINT32_MAX) {
        return LocaleError(ErrorCode::NotFound, "LocaleFallbackGraph", "unknown locale");
    }
    if (!outChain.Reserve(m_count)) {
        return LocaleError(ErrorCode::OutOfMemory, "LocaleFallbackGraph", "chain storage", index);
    }
    bool visited[kMaxNodes]{};
    if (!AppendChain(index, visited, 0, outChain)) {
        outChain.Clear();
        return LocaleError(ErrorCode::OutOfMemory, "LocaleFallbackGraph", "chain append", index);
    }
    return Result<void>::Success();
}

StringView LocaleFallbackGraph::TagAt(uint32_t index) const noexcept {
    if (index >= m_count || !m_nodes[index].used) {
        return StringView();
    }
    return m_nodes[index].tag.View();
}

} // namespace nova::i18n
