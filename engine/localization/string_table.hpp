#pragma once

// LANG-01: UTF-8 CSV/JSON string table parser with transactional replacement
// and exact source-line diagnostics for duplicate keys. Zero-STL; foundation only.

#include <foundation.hpp>

#include "message_format.hpp"

namespace nova::i18n {

using LocKey = StringView;

enum class StringTableFormat : uint8_t { Csv = 0, Json };
struct LocaleState;

// Copy the offending key before the transaction destroys its candidate.
// Overlength keys are truncated at a UTF-8 boundary.
struct TableDiagnostic {
    char key[97]{};
    uint32_t line = 0;
};

struct StringTableEntry {
    String key;
    String text;
    String note;
    ArgSchema schema;
    uint32_t sourceLine = 0;

    StringTableEntry() noexcept = default;
    explicit StringTableEntry(AllocatorContext allocator) noexcept
        : key(allocator), text(allocator), note(allocator) {}
    StringTableEntry(StringTableEntry&&) noexcept = default;
    StringTableEntry& operator=(StringTableEntry&&) noexcept = default;
    StringTableEntry(const StringTableEntry&) = delete;
    StringTableEntry& operator=(const StringTableEntry&) = delete;
};

class StringTable {
public:
    static constexpr uint32_t kMaxEntries = 4096;
    static constexpr uint32_t kMaxTextBytes = 1024;
    static constexpr uint32_t kMaxKeyBytes = 96;
    static constexpr uint32_t kMaxNoteBytes = 256;

    StringTable() noexcept;
    explicit StringTable(AllocatorContext allocator) noexcept;
    ~StringTable();
    StringTable(StringTable&& other) noexcept;
    StringTable& operator=(StringTable&& other) noexcept;
    StringTable(const StringTable&) = delete;
    StringTable& operator=(const StringTable&) = delete;

    [[nodiscard]] static Result<StringTable> Parse(AllocatorContext allocator, StringView utf8,
                                                   StringTableFormat format) noexcept;
    [[nodiscard]] static Result<StringTable> ParseDetailed(AllocatorContext allocator, StringView utf8,
                                                           StringTableFormat format, TableDiagnostic& diagnostic) noexcept;
    [[nodiscard]] static Result<StringTable> ParseCsv(AllocatorContext allocator, StringView utf8) noexcept;
    [[nodiscard]] static Result<StringTable> ParseJson(AllocatorContext allocator, StringView utf8) noexcept;

    // Transactional reload: commits the parsed candidate only on success; on
    // failure (including duplicate keys with exact source line in Error::position)
    // the previously committed entries and generation stay untouched.
    [[nodiscard]] Result<void> Load(StringView utf8, StringTableFormat format) noexcept;
    [[nodiscard]] Result<void> LoadCsv(StringView utf8) noexcept;
    [[nodiscard]] Result<void> LoadJson(StringView utf8) noexcept;

    [[nodiscard]] size_t Size() const noexcept;
    [[nodiscard]] uint64_t Generation() const noexcept { return m_generation; }
    [[nodiscard]] const StringTableEntry* Find(LocKey key) const noexcept;
    [[nodiscard]] const StringTableEntry* EntryAt(size_t index) const noexcept;
    [[nodiscard]] AllocatorContext Allocator() const noexcept { return m_allocator; }

private:
    friend class StringTableParser;
    friend class LocalizationServer;

    [[nodiscard]] LocaleState* State() const noexcept;
    [[nodiscard]] bool EnsureState() noexcept;
    void TransferStateTo(StringTable& target) noexcept;

    struct Storage;
    AllocatorContext m_allocator{};
    Unique<Storage> m_storage;
    uint64_t m_generation = 0;
};

} // namespace nova::i18n
