#pragma once

// LANG-03: BCP-47 locale identities and explicit acyclic fallback graph.
// Zero-STL. Links only nova_foundation.

#include <foundation.hpp>

namespace nova::i18n {

// Canonical BCP-47 subset: language[-Script][-REGION].
struct LocaleId {
    String tag;
    String language;
    String script;
    String region;
    bool isRtl = false;

    LocaleId() noexcept = default;
    explicit LocaleId(AllocatorContext allocator) noexcept
        : tag(allocator), language(allocator), script(allocator), region(allocator) {}

    LocaleId(LocaleId&& other) noexcept = default;
    LocaleId& operator=(LocaleId&& other) noexcept = default;
    LocaleId(const LocaleId&) = delete;
    LocaleId& operator=(const LocaleId&) = delete;

    [[nodiscard]] bool IsValid() const noexcept { return !language.IsEmpty(); }
    [[nodiscard]] StringView Tag() const noexcept { return tag.View(); }
    [[nodiscard]] bool Matches(const LocaleId& other) const noexcept {
        return tag.View() == other.tag.View() && language.View() == other.language.View() &&
               script.View() == other.script.View() && region.View() == other.region.View() &&
               isRtl == other.isRtl;
    }
    [[nodiscard]] bool operator==(const LocaleId& other) const noexcept { return Matches(other); }
    [[nodiscard]] bool operator!=(const LocaleId& other) const noexcept { return !Matches(other); }
};

[[nodiscard]] bool IsRtlLanguage(StringView language) noexcept;
[[nodiscard]] Result<LocaleId> ParseLocaleId(AllocatorContext allocator, StringView tag) noexcept;

// Explicit deterministic fallback graph. Edges preserve declaration order.
// Build() rejects cycles (ErrorCode::CyclicDependency, position = node index)
// and paths deeper than kMaxDepth edges.
class LocaleFallbackGraph {
public:
    static constexpr uint32_t kMaxNodes = 32;
    static constexpr uint32_t kMaxEdgesPerNode = 8;
    static constexpr uint32_t kMaxDepth = 8;

    explicit LocaleFallbackGraph(AllocatorContext allocator) noexcept : m_allocator(allocator) {}
    LocaleFallbackGraph(const LocaleFallbackGraph&) = delete;
    LocaleFallbackGraph& operator=(const LocaleFallbackGraph&) = delete;

    [[nodiscard]] Result<void> AddLocale(StringView tag) noexcept;
    [[nodiscard]] Result<void> AddFallback(StringView fromTag, StringView toTag) noexcept;
    [[nodiscard]] Result<void> Build() noexcept;

    [[nodiscard]] bool IsBuilt() const noexcept { return m_built; }
    [[nodiscard]] bool Contains(StringView tag) const noexcept;
    [[nodiscard]] uint32_t NodeCount() const noexcept { return m_count; }
    // Resolve the deterministic pre-order fallback chain starting at tag.
    // Caller owns outChain and its allocator; outChain is cleared first.
    [[nodiscard]] Result<void> ResolveChain(StringView tag, Array<String>& outChain) const noexcept;
    // Canonical tag of a node index (empty when out of range).
    [[nodiscard]] StringView TagAt(uint32_t index) const noexcept;

private:
    struct Node {
        String tag;
        String language;
        String script;
        String region;
        bool used = false;
        bool isRtl = false;
        uint32_t edgeCount = 0;
        uint32_t edges[kMaxEdgesPerNode]{};
    };
    [[nodiscard]] uint32_t FindIndex(StringView canonicalTag) const noexcept;
    [[nodiscard]] bool CycleDfs(uint32_t node, uint8_t* color) const noexcept;
    [[nodiscard]] bool AppendChain(uint32_t node, bool* visited, uint32_t depth, Array<String>& out) const noexcept;

    AllocatorContext m_allocator;
    FixedArray<Node, kMaxNodes> m_nodes{};
    uint32_t m_count = 0;
    bool m_built = false;
};

} // namespace nova::i18n
