#pragma once

// LANG-02: named-argument message compiler/formatter with CLDR plural and
// select branches. Zero-STL; links only nova_foundation.

#include <foundation.hpp>

#include "locale_id.hpp"

namespace nova::i18n {

enum class ArgumentType : uint8_t { Any = 0, String, Number, Int64, Float64 };

struct ArgDecl {
    String name;
    ArgumentType type = ArgumentType::Any;

    ArgDecl() noexcept = default;
    explicit ArgDecl(AllocatorContext allocator) noexcept : name(allocator) {}
    ArgDecl(ArgDecl&&) noexcept = default;
    ArgDecl& operator=(ArgDecl&&) noexcept = default;
    ArgDecl(const ArgDecl&) = delete;
    ArgDecl& operator=(const ArgDecl&) = delete;
};

struct ArgSchema {
    static constexpr uint32_t kMaxArgs = 8;
    FixedArray<ArgDecl, kMaxArgs> args{};
    uint32_t count = 0;

    [[nodiscard]] const ArgDecl* Find(StringView name) const noexcept;
    [[nodiscard]] Result<void> Add(AllocatorContext allocator, StringView name, ArgumentType type) noexcept;
    void Clear() noexcept { count = 0; }
};

enum class LocArgKind : uint8_t { String = 0, Int64, Float64 };

struct LocArg {
    StringView key;
    LocArgKind kind = LocArgKind::String;
    StringView text;
    int64_t intValue = 0;
    double doubleValue = 0.0;

    [[nodiscard]] static LocArg FromString(StringView key, StringView value) noexcept;
    [[nodiscard]] static LocArg FromInt(StringView key, int64_t value) noexcept;
    [[nodiscard]] static LocArg FromFloat(StringView key, double value) noexcept;
};

enum class PluralCategory : uint8_t { Zero = 0, One, Two, Few, Many, Other };

[[nodiscard]] const char* PluralCategoryName(PluralCategory category) noexcept;
[[nodiscard]] bool ParsePluralCategory(StringView name, PluralCategory& outCategory) noexcept;
[[nodiscard]] PluralCategory SelectPluralCategory(StringView language, int64_t count, bool ordinal) noexcept;
[[nodiscard]] PluralCategory SelectPluralCategoryDecimal(StringView language, double value, bool ordinal) noexcept;

class CompiledMessage {
public:
    static constexpr uint32_t kMaxNodes = 32;
    static constexpr uint32_t kMaxBranches = 16;
    static constexpr uint32_t kMaxNesting = 4;
    static constexpr uint32_t kMaxOwnedBytes = 4096;

    explicit CompiledMessage(AllocatorContext allocator) noexcept
        : m_allocator(allocator), m_ownedText(allocator) {}
    CompiledMessage(CompiledMessage&&) noexcept = default;
    CompiledMessage& operator=(CompiledMessage&&) noexcept = default;
    CompiledMessage(const CompiledMessage&) = delete;
    CompiledMessage& operator=(const CompiledMessage&) = delete;

    [[nodiscard]] static Result<CompiledMessage> Compile(AllocatorContext allocator, StringView pattern,
                                                         const ArgSchema* schema = nullptr) noexcept;
    [[nodiscard]] Result<String> Format(const LocaleId& locale, Span<const LocArg> args,
                                        AllocatorContext outputAllocator) const noexcept;
    [[nodiscard]] Result<String> FormatLanguage(StringView language, Span<const LocArg> args,
                                                AllocatorContext outputAllocator) const noexcept;
    [[nodiscard]] Result<String> Format(const LocaleId& locale, Span<const LocArg> args) const noexcept {
        return Format(locale, args, m_allocator);
    }
    [[nodiscard]] bool IsCompiled() const noexcept { return m_compiled; }
    [[nodiscard]] uint32_t NodeCount() const noexcept { return m_nodeCount; }
    [[nodiscard]] uint32_t BranchCount() const noexcept { return m_branchCount; }

private:
    enum class NodeKind : uint8_t { Literal = 0, Argument, NumberArg, Plural, SelectOrdinal, Select, PluralHash };
    struct Node {
        NodeKind kind = NodeKind::Literal;
        uint32_t textStart = 0;
        uint32_t textLength = 0;
        uint32_t sourcePos = 0;
        uint32_t nextSibling = UINT32_MAX;
        FixedArray<uint32_t, 8> branchIndices{};
        uint32_t branchCount = 0;
        ArgumentType argType = ArgumentType::Any;
    };
    enum class BranchMatchKind : uint8_t { Key = 0, ExactInt, ExactDecimal };
    struct Branch {
        uint32_t keyStart = 0;
        uint32_t keyLength = 0;
        uint32_t firstNode = UINT32_MAX;
        BranchMatchKind matchKind = BranchMatchKind::Key;
        int64_t exactInt = 0;
        double exactDouble = 0.0;
    };
    friend class MessageCompiler;

    AllocatorContext m_allocator{};
    String m_ownedText;
    FixedArray<Node, kMaxNodes> m_nodes{};
    FixedArray<Branch, kMaxBranches> m_branches{};
    uint32_t m_nodeCount = 0;
    uint32_t m_branchCount = 0;
    uint32_t m_rootFirst = UINT32_MAX;
    bool m_compiled = false;
};

} // namespace nova::i18n
