#include "string_table.hpp"
#include "locale_state.hpp"

#include <string.h>

namespace nova::i18n {

struct StringTable::Storage {
    // Dynamic power-of-two open-addressing table with load factor <= 0.5.
    // No deletions; zero terminates a probe and non-zero values store entry index + 1.
    Array<uint32_t> buckets;
    Array<uint32_t> hashes;
    Array<StringTableEntry> entries;
    Unique<LocaleState> state;

    explicit Storage(AllocatorContext allocator) noexcept
        : buckets(allocator), hashes(allocator), entries(allocator) {}

    [[nodiscard]] uint32_t Probe(LocKey key, uint32_t hash) const noexcept {
        const uint32_t mask = static_cast<uint32_t>(buckets.Size() - 1u);
        uint32_t slot = hash & mask;
        const uint32_t* bucketData = buckets.Data();
        const uint32_t* hashData = hashes.Data();
        const StringTableEntry* entryData = entries.Data();
        while (bucketData[slot] != 0) {
            const uint32_t index = bucketData[slot] - 1u;
            if (hashData[index] == hash && entryData[index].key.View() == key) {
                break;
            }
            slot = (slot + 1u) & mask;
        }
        return slot;
    }
};

namespace {

Error TableError(ErrorCode code, const char* source, const char* message, uint32_t line) {
    return Error{code, StringView(source), StringView(message), line};
}

void CaptureKey(TableDiagnostic* diagnostic, StringView key) noexcept {
    if (!diagnostic) {
        return;
    }
    static_assert(sizeof(diagnostic->key) == StringTable::kMaxKeyBytes + 1);
    size_t length = key.Size();
    if (length > StringTable::kMaxKeyBytes) {
        length = StringTable::kMaxKeyBytes;
        while (length && (static_cast<unsigned char>(key[length]) & 0xc0u) == 0x80u) {
            --length;
        }
    }
    if (length != 0) {
        memcpy(diagnostic->key, key.Data(), length);
    }
    diagnostic->key[length] = '\0';
}

bool IsBom(StringView input, size_t& offset) noexcept {
    offset = 0;
    if (input.Size() >= 3 && static_cast<unsigned char>(input.Data()[0]) == 0xEF &&
        static_cast<unsigned char>(input.Data()[1]) == 0xBB && static_cast<unsigned char>(input.Data()[2]) == 0xBF) {
        offset = 3;
        return true;
    }
    return false;
}

bool ValidKey(StringView key) noexcept {
    if (key.IsEmpty() || key.Size() > StringTable::kMaxKeyBytes) {
        return false;
    }
    for (size_t i = 0; i < key.Size(); ++i) {
        const char c = key[i];
        // Both input formats validate the UTF-8 source before splitting it.
        const bool valid = static_cast<unsigned char>(c) >= 0x80u ||
                           (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' ||
                           c == '_' || c == '-' || c == ':';
        if (!valid) {
            return false;
        }
    }
    return true;
}

bool ParseArgType(StringView name, ArgumentType& outType) noexcept {
    if (name == StringView("string")) {
        outType = ArgumentType::String;
    } else if (name == StringView("number")) {
        outType = ArgumentType::Number;
    } else if (name == StringView("int") || name == StringView("int64")) {
        outType = ArgumentType::Int64;
    } else if (name == StringView("float") || name == StringView("float64")) {
        outType = ArgumentType::Float64;
    } else if (name == StringView("any")) {
        outType = ArgumentType::Any;
    } else {
        return false;
    }
    return true;
}

StringView Trim(StringView text) noexcept {
    size_t start = 0;
    size_t end = text.Size();
    while (start < end && (text[start] == ' ' || text[start] == '\t')) {
        ++start;
    }
    while (end > start && (text[end - 1] == ' ' || text[end - 1] == '\t')) {
        --end;
    }
    return text.Substr(start, end - start);
}

} // namespace

#if defined(__GNUC__) || defined(__clang__)
#define NOVA_LOC_NOINLINE __attribute__((noinline))
#elif defined(_MSC_VER)
#define NOVA_LOC_NOINLINE __declspec(noinline)
#else
#define NOVA_LOC_NOINLINE
#endif

class StringTableParser {
public:
    static Result<void> AppendEntry(StringTable& table, StringTableEntry&& entry, uint32_t line,
                                    const char* tag) noexcept {
        if (!ValidKey(entry.key.View())) {
            return TableError(ErrorCode::InvalidArgument, tag, "invalid string table key", line);
        }
        if (entry.text.Size() > StringTable::kMaxTextBytes) {
            return TableError(ErrorCode::SizeOverflow, tag, "string table text too long", line);
        }
        if (entry.note.Size() > StringTable::kMaxNoteBytes) {
            return TableError(ErrorCode::SizeOverflow, tag, "string table note too long", line);
        }
        auto& storage = *table.m_storage;
        const uint32_t hash = static_cast<uint32_t>(Fnv1a64(entry.key.View()));
        if (!storage.buckets.IsEmpty()) {
            const uint32_t existingSlot = storage.Probe(entry.key.View(), hash);
            if (storage.buckets.Data()[existingSlot] != 0) {
                return TableError(ErrorCode::DuplicateKey, tag, "duplicate key", line);
            }
        }
        if (storage.entries.Size() >= StringTable::kMaxEntries) {
            return TableError(ErrorCode::OutOfCapacity, tag, "string table entry capacity", line);
        }
        const size_t nextCount = storage.entries.Size() + 1u;
        if (storage.buckets.IsEmpty() || nextCount * 2u > storage.buckets.Size()) {
            size_t newBucketCount = storage.buckets.IsEmpty() ? 16u : storage.buckets.Size() * 2u;
            while (nextCount * 2u > newBucketCount) {
                newBucketCount *= 2u;
            }
            Array<uint32_t> newBuckets(table.m_allocator);
            if (!newBuckets.Reserve(newBucketCount)) {
                return TableError(ErrorCode::OutOfMemory, tag, "string table bucket storage", line);
            }
            for (size_t i = 0; i < newBucketCount; ++i) {
                if (!newBuckets.TryPushBack(0u)) {
                    return TableError(ErrorCode::OutOfMemory, tag, "string table bucket storage", line);
                }
            }
            const uint32_t mask = static_cast<uint32_t>(newBucketCount - 1u);
            uint32_t* newBucketData = newBuckets.Data();
            const uint32_t* hashData = storage.hashes.Data();
            for (size_t i = 0; i < storage.entries.Size(); ++i) {
                uint32_t slot = hashData[i] & mask;
                while (newBucketData[slot] != 0) {
                    slot = (slot + 1u) & mask;
                }
                newBucketData[slot] = static_cast<uint32_t>(i + 1u);
            }
            storage.buckets = std::move(newBuckets);
        }
        if (nextCount > storage.entries.Capacity() || nextCount > storage.hashes.Capacity()) {
            size_t newCap = storage.entries.Capacity() == 0 ? 16u : storage.entries.Capacity() * 2u;
            if (newCap < nextCount) {
                newCap = nextCount;
            }
            if (newCap > StringTable::kMaxEntries) {
                newCap = StringTable::kMaxEntries;
            }
            if (!storage.entries.Reserve(newCap) || !storage.hashes.Reserve(newCap)) {
                return TableError(ErrorCode::OutOfMemory, tag, "string table entry storage", line);
            }
        }
        entry.sourceLine = line;
        if (!storage.entries.TryPushBack(std::move(entry))) {
            return TableError(ErrorCode::OutOfMemory, tag, "string table entry storage", line);
        }
        if (!storage.hashes.TryPushBack(hash)) {
            storage.entries.PopBack();
            return TableError(ErrorCode::OutOfMemory, tag, "string table hash storage", line);
        }
        const uint32_t slot = storage.Probe(storage.entries.Data()[storage.entries.Size() - 1u].key.View(), hash);
        storage.buckets.Data()[slot] = static_cast<uint32_t>(storage.entries.Size());
        return Result<void>::Success();
    }

    static Result<StringTable> Parse(AllocatorContext allocator, StringView utf8, StringTableFormat format,
                                     TableDiagnostic* diagnostic = nullptr) noexcept {
        if (format != StringTableFormat::Csv && format != StringTableFormat::Json) {
            return TableError(ErrorCode::InvalidArgument, "StringTable", "unknown string table format", 0);
        }
        const char* tag = format == StringTableFormat::Csv ? "StringTable.CSV" : "StringTable.Json";
        if (!allocator.IsValid()) {
            return TableError(ErrorCode::InvalidState, tag, "allocator unavailable", 0);
        }
        constexpr size_t kMaxTableInputBytes = 16u * 1024u * 1024u;
        if (utf8.Size() > kMaxTableInputBytes) {
            return TableError(ErrorCode::SizeOverflow, tag, "string table input too large", 1);
        }
        if (utf8.Data() != nullptr && utf8.Size() != 0 && memchr(utf8.Data(), '\0', utf8.Size()) != nullptr) {
            return TableError(ErrorCode::InvalidEncoding, tag, "embedded NUL in string table", 1);
        }
        if (!ValidateUtf8(utf8.Data(), utf8.Size()).IsValid()) {
            return TableError(ErrorCode::InvalidEncoding, tag, "invalid UTF-8", 1);
        }
        size_t bomOffset = 0;
        IsBom(utf8, bomOffset);
        StringTable table(allocator);
        if (!table.m_storage) {
            return TableError(ErrorCode::OutOfMemory, tag, "string table storage", 0);
        }
        const StringView input = utf8.Substr(bomOffset, utf8.Size() - bomOffset);
        auto status = format == StringTableFormat::Csv ? CsvParser(table, input, diagnostic).Run()
                                                       : JsonParser(table, input, diagnostic).Run();
        if (!status) {
            return status.GetError();
        }
        table.m_generation = 1;
        return Result<StringTable>::Success(std::move(table));
    }

private:
    class CsvParser {
    public:
        struct FieldBuffers {
            char data[4][StringTable::kMaxTextBytes + 16]{};
        };

        CsvParser(StringTable& table, StringView input, TableDiagnostic* diagnostic) noexcept
            : m_table(table), m_input(input), m_diagnostic(diagnostic) {}

        NOVA_LOC_NOINLINE Result<void> Run() noexcept {
            m_fields = MakeUnique<FieldBuffers>(m_table.Allocator());
            if (!m_fields) {
                return TableError(ErrorCode::OutOfMemory, "StringTable.CSV", "CSV field scratch storage", 1);
            }
            while (m_pos < m_input.Size()) {
                // Skip physical blank lines between records.
                if (m_input[m_pos] == '\r' || m_input[m_pos] == '\n') {
                    ConsumeLineEnding();
                    continue;
                }
                const uint32_t recordLine = m_line;
                uint32_t fieldCount = 0;
                while (true) {
                    if (fieldCount >= 4) {
                        return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "too many CSV columns",
                                          recordLine);
                    }
                    auto parsed = ParseField(fieldCount, recordLine);
                    if (fieldCount == 0) {
                        CaptureKey(m_diagnostic, Field(0));
                    }
                    if (!parsed) {
                        return parsed;
                    }
                    ++fieldCount;
                    if (m_pos < m_input.Size() && m_input[m_pos] == ',') {
                        ++m_pos;
                        continue;
                    }
                    if (m_pos < m_input.Size()) {
                        if (m_input[m_pos] == '\r' || m_input[m_pos] == '\n') {
                            ConsumeLineEnding();
                        } else {
                            return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "malformed CSV record",
                                              recordLine);
                        }
                    }
                    break;
                }
                if (m_firstRecord) {
                    m_firstRecord = false;
                    if (fieldCount >= 2 && Field(0) == StringView("key") && Field(1) == StringView("text")) {
                        continue;
                    }
                }
                auto appended = ProcessRecord(fieldCount, recordLine);
                if (!appended) {
                    return appended;
                }
            }
            return Result<void>::Success();
        }

    private:
        StringView Field(uint32_t index) const noexcept {
            return StringView(m_fields->data[index], m_fieldLengths[index]);
        }
        void ConsumeLineEnding() noexcept {
            if (m_pos < m_input.Size() && m_input[m_pos] == '\r') {
                ++m_pos;
                if (m_pos < m_input.Size() && m_input[m_pos] == '\n') {
                    ++m_pos;
                }
            } else if (m_pos < m_input.Size() && m_input[m_pos] == '\n') {
                ++m_pos;
            }
            ++m_line;
        }
        bool AppendFieldByte(uint32_t field, char c, uint32_t recordLine) noexcept {
            if (m_fieldLengths[field] + 1 >= sizeof(m_fields->data[field])) {
                (void)recordLine;
                return false;
            }
            m_fields->data[field][m_fieldLengths[field]++] = c;
            m_fields->data[field][m_fieldLengths[field]] = '\0';
            return true;
        }
        Result<void> ParseField(uint32_t field, uint32_t recordLine) noexcept {
            m_fieldLengths[field] = 0;
            m_fields->data[field][0] = '\0';
            if (m_pos < m_input.Size() && m_input[m_pos] == '"') {
                ++m_pos;
                bool closed = false;
                while (m_pos < m_input.Size()) {
                    char c = m_input[m_pos++];
                    if (c == '"') {
                        if (m_pos < m_input.Size() && m_input[m_pos] == '"') {
                            ++m_pos;
                            if (!AppendFieldByte(field, '"', recordLine)) {
                                return TableError(ErrorCode::OutOfCapacity, "StringTable.CSV", "CSV field too long",
                                                  recordLine);
                            }
                        } else {
                            closed = true;
                            break;
                        }
                    } else if (c == '\r') {
                        if (m_pos < m_input.Size() && m_input[m_pos] == '\n') {
                            ++m_pos;
                        }
                        ++m_line;
                        if (!AppendFieldByte(field, '\n', recordLine)) {
                            return TableError(ErrorCode::OutOfCapacity, "StringTable.CSV", "CSV field too long",
                                              recordLine);
                        }
                    } else {
                        if (c == '\n') {
                            ++m_line;
                        }
                        if (!AppendFieldByte(field, c, recordLine)) {
                            return TableError(ErrorCode::OutOfCapacity, "StringTable.CSV", "CSV field too long",
                                              recordLine);
                        }
                    }
                }
                if (!closed) {
                    return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "unterminated quoted CSV field",
                                      recordLine);
                }
                if (m_pos < m_input.Size() && m_input[m_pos] != ',' && m_input[m_pos] != '\r' &&
                    m_input[m_pos] != '\n') {
                    return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "malformed CSV quoted field",
                                      recordLine);
                }
            } else {
                while (m_pos < m_input.Size()) {
                    const char c = m_input[m_pos];
                    if (c == ',' || c == '\r' || c == '\n') {
                        break;
                    }
                    if (c == '"') {
                        return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "quote inside unquoted field",
                                          recordLine);
                    }
                    if (!AppendFieldByte(field, c, recordLine)) {
                        return TableError(ErrorCode::OutOfCapacity, "StringTable.CSV", "CSV field too long",
                                          recordLine);
                    }
                    ++m_pos;
                }
            }
            return Result<void>::Success();
        }
        Result<void> ProcessRecord(uint32_t fieldCount, uint32_t recordLine) noexcept {
            if (fieldCount < 2) {
                return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "expected key,text columns",
                                  recordLine);
            }
            const StringView key = Field(0);
            if (!ValidKey(key)) {
                return TableError(ErrorCode::InvalidArgument, "StringTable.CSV", "invalid string table key",
                                  recordLine);
            }
            StringTableEntry entry(m_table.Allocator());
            if (!entry.key.TryAssign(key) || !entry.text.TryAssign(Field(1))) {
                return TableError(ErrorCode::OutOfMemory, "StringTable.CSV", "string table entry storage",
                                  recordLine);
            }
            if (fieldCount >= 3 && !Field(2).IsEmpty()) {
                const StringView argsField = Field(2);
                size_t start = 0;
                for (size_t i = 0; i <= argsField.Size(); ++i) {
                    if (i == argsField.Size() || argsField[i] == ';' || argsField[i] == ',') {
                        const StringView token = Trim(argsField.Substr(start, i - start));
                        start = i + 1;
                        if (token.IsEmpty()) {
                            continue;
                        }
                        const size_t colon = [&]() noexcept -> size_t {
                            for (size_t k = 0; k < token.Size(); ++k) {
                                if (token[k] == ':') {
                                    return k;
                                }
                            }
                            return token.Size();
                        }();
                        if (colon == 0 || colon >= token.Size() - 1) {
                            return TableError(ErrorCode::InvalidEncoding, "StringTable.CSV", "invalid arg schema",
                                              recordLine);
                        }
                        const StringView name = Trim(token.Substr(0, colon));
                        const StringView typeName = Trim(token.Substr(colon + 1, token.Size() - colon - 1));
                        ArgumentType type = ArgumentType::Any;
                        if (!ParseArgType(typeName, type)) {
                            return TableError(ErrorCode::InvalidArgument, "StringTable.CSV", "unknown arg type",
                                              recordLine);
                        }
                        auto added = entry.schema.Add(m_table.Allocator(), name, type);
                        if (!added) {
                            return TableError(added.Code() == ErrorCode::OutOfMemory ? ErrorCode::OutOfMemory
                                                                                      : ErrorCode::InvalidArgument,
                                              "StringTable.CSV", "invalid arg schema", recordLine);
                        }
                    }
                }
            }
            if (fieldCount >= 4 && !Field(3).IsEmpty()) {
                if (!entry.note.TryAssign(Field(3))) {
                    return TableError(ErrorCode::OutOfMemory, "StringTable.CSV", "string table note storage",
                                      recordLine);
                }
            }
            return AppendEntry(m_table, std::move(entry), recordLine, "StringTable.CSV");
        }

        StringTable& m_table;
        StringView m_input;
        TableDiagnostic* m_diagnostic;
        size_t m_pos = 0;
        uint32_t m_line = 1;
        bool m_firstRecord = true;
        Unique<FieldBuffers> m_fields;
        uint32_t m_fieldLengths[4]{};
    };

    class JsonParser {
    public:
        JsonParser(StringTable& table, StringView input, TableDiagnostic* diagnostic) noexcept
            : m_table(table), m_input(input), m_allocator(table.Allocator()), m_diagnostic(diagnostic) {}

        NOVA_LOC_NOINLINE Result<void> Run() noexcept {
            SkipWhitespace();
            if (!Expect('{')) {
                return ErrorAt(ErrorCode::InvalidEncoding, "expected JSON object");
            }
            SkipWhitespace();
            if (Peek() == '}') {
                ++m_pos;
                SkipWhitespace();
                if (!Eof()) {
                    return ErrorAt(ErrorCode::InvalidEncoding, "trailing JSON data");
                }
                return Result<void>::Success();
            }
            while (true) {
                SkipWhitespace();
                const uint32_t propertyLine = m_line;
                CaptureKey(m_diagnostic, {});
                String propertyName(m_allocator);
                if (!ParseString(propertyName, StringTable::kMaxKeyBytes, ErrorCode::InvalidArgument)) {
                    return Failure();
                }
                CaptureKey(m_diagnostic, propertyName.View());
                SkipWhitespace();
                if (!Expect(':')) {
                    return ErrorAt(ErrorCode::InvalidEncoding, "expected ':'");
                }
                SkipWhitespace();
                if (propertyName.View() == StringView("entries") && Peek() == '[') {
                    auto status = ParseEntriesArray();
                    if (!status) {
                        return status;
                    }
                } else if (propertyName.View() == StringView("entries") && Peek() != '[') {
                    return ErrorAt(ErrorCode::InvalidEncoding, "entries must be an array");
                } else if (propertyName.View() == StringView("table") || propertyName.View() == StringView("namespace")) {
                    String ignored(m_allocator);
                    if (!ParseString(ignored, StringTable::kMaxKeyBytes, ErrorCode::SizeOverflow)) {
                        return Failure();
                    }
                } else if (Peek() == '{') {
                    StringTableEntry entry(m_allocator);
                    entry.key = std::move(propertyName);
                    uint32_t keyLine = propertyLine;
                    auto status = ParseEntryObject(entry, true, propertyLine, keyLine);
                    if (!status) {
                        return status;
                    }
                    auto appended = AppendEntry(m_table, std::move(entry), keyLine, "StringTable.Json");
                    if (!appended) {
                        return appended;
                    }
                } else if (Peek() == '"') {
                    StringTableEntry entry(m_allocator);
                    entry.key = std::move(propertyName);
                    if (!ParseString(entry.text, StringTable::kMaxTextBytes, ErrorCode::SizeOverflow)) {
                        return Failure();
                    }
                    auto appended = AppendEntry(m_table, std::move(entry), propertyLine, "StringTable.Json");
                    if (!appended) {
                        return appended;
                    }
                } else {
                    return ErrorAt(ErrorCode::InvalidEncoding, "expected string or object value");
                }
                SkipWhitespace();
                if (Peek() == ',') {
                    ++m_pos;
                    SkipWhitespace();
                    if (Peek() == '}') {
                        return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in JSON object");
                    }
                    continue;
                }
                if (Peek() == '}') {
                    ++m_pos;
                    break;
                }
                return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or '}'");
            }
            SkipWhitespace();
            if (!Eof()) {
                return ErrorAt(ErrorCode::InvalidEncoding, "trailing JSON data");
            }
            return Result<void>::Success();
        }

    private:
        Error ErrorAt(ErrorCode code, const char* message) const noexcept {
            return TableError(code, "StringTable.Json", message, m_line);
        }
        Error Failure() const noexcept {
            return m_failure.code != ErrorCode::Ok ? m_failure : ErrorAt(ErrorCode::InvalidEncoding, "invalid JSON");
        }
        bool Fail(ErrorCode code, const char* message) noexcept {
            m_failure = ErrorAt(code, message);
            return false;
        }
        bool Eof() const noexcept { return m_pos >= m_input.Size(); }
        char Peek() const noexcept { return m_pos < m_input.Size() ? m_input[m_pos] : '\0'; }
        char Take() noexcept { return m_pos < m_input.Size() ? m_input[m_pos++] : '\0'; }
        bool Expect(char expected) noexcept {
            if (Peek() != expected) {
                return Fail(ErrorCode::InvalidEncoding, "unexpected JSON token");
            }
            ++m_pos;
            return true;
        }
        void SkipWhitespace() noexcept {
            while (m_pos < m_input.Size()) {
                const char c = m_input[m_pos];
                if (c == ' ' || c == '\t') {
                    ++m_pos;
                } else if (c == '\r') {
                    ++m_pos;
                    if (m_pos < m_input.Size() && m_input[m_pos] == '\n') {
                        ++m_pos;
                    }
                    ++m_line;
                } else if (c == '\n') {
                    ++m_pos;
                    ++m_line;
                } else {
                    break;
                }
            }
        }
        static bool HexValue(char c, uint32_t& out) noexcept {
            if (c >= '0' && c <= '9') {
                out = static_cast<uint32_t>(c - '0');
                return true;
            }
            if (c >= 'a' && c <= 'f') {
                out = static_cast<uint32_t>(c - 'a' + 10);
                return true;
            }
            if (c >= 'A' && c <= 'F') {
                out = static_cast<uint32_t>(c - 'A' + 10);
                return true;
            }
            return false;
        }
        bool ReadHex4(uint32_t& out) noexcept {
            out = 0;
            for (int i = 0; i < 4; ++i) {
                if (Eof()) {
                    return Fail(ErrorCode::InvalidEncoding, "truncated unicode escape");
                }
                uint32_t digit = 0;
                if (!HexValue(Take(), digit)) {
                    return Fail(ErrorCode::InvalidEncoding, "invalid unicode escape");
                }
                out = (out << 4) | digit;
            }
            return true;
        }
        bool AppendUtf8(String& out, uint32_t code, size_t maxBytes, ErrorCode overflowCode) noexcept {
            char buffer[4]{};
            size_t length = 0;
            if (code == 0u) {
                return Fail(ErrorCode::InvalidEncoding, "NUL escape in JSON string");
            }
            if (code <= 0x7Fu) {
                buffer[0] = static_cast<char>(code);
                length = 1;
            } else if (code <= 0x7FFu) {
                buffer[0] = static_cast<char>(0xC0u | (code >> 6));
                buffer[1] = static_cast<char>(0x80u | (code & 0x3Fu));
                length = 2;
            } else if (code <= 0xFFFFu) {
                buffer[0] = static_cast<char>(0xE0u | (code >> 12));
                buffer[1] = static_cast<char>(0x80u | ((code >> 6) & 0x3Fu));
                buffer[2] = static_cast<char>(0x80u | (code & 0x3Fu));
                length = 3;
            } else if (code <= 0x10FFFFu) {
                buffer[0] = static_cast<char>(0xF0u | (code >> 18));
                buffer[1] = static_cast<char>(0x80u | ((code >> 12) & 0x3Fu));
                buffer[2] = static_cast<char>(0x80u | ((code >> 6) & 0x3Fu));
                buffer[3] = static_cast<char>(0x80u | (code & 0x3Fu));
                length = 4;
            } else {
                return Fail(ErrorCode::InvalidEncoding, "invalid unicode code point");
            }
            if (length > maxBytes || out.Size() > maxBytes - length) {
                return Fail(overflowCode, "JSON string exceeds limit");
            }
            if (!out.TryAppend(StringView(buffer, length))) {
                return Fail(ErrorCode::OutOfMemory, "string table storage");
            }
            return true;
        }
        bool AppendCheckedByte(String& out, char ch, size_t maxBytes, ErrorCode overflowCode) noexcept {
            if (out.Size() >= maxBytes) {
                return Fail(overflowCode, "JSON string exceeds limit");
            }
            if (!out.TryAppend(StringView(&ch, 1))) {
                return Fail(ErrorCode::OutOfMemory, "string table storage");
            }
            return true;
        }
        bool ParseString(String& out, size_t maxBytes = StringTable::kMaxTextBytes,
                         ErrorCode overflowCode = ErrorCode::SizeOverflow) noexcept {
            SkipWhitespace();
            if (Peek() != '"') {
                return Fail(ErrorCode::InvalidEncoding, "expected JSON string");
            }
            ++m_pos;
            out.Clear();
            while (m_pos < m_input.Size()) {
                char c = Take();
                if (c == '"') {
                    return true;
                }
                if (c == '\\') {
                    if (Eof()) {
                        return Fail(ErrorCode::InvalidEncoding, "unterminated escape");
                    }
                    const char escape = Take();
                    switch (escape) {
                        case '"': if (!AppendCheckedByte(out, '"', maxBytes, overflowCode)) return false; break;
                        case '\\': if (!AppendCheckedByte(out, '\\', maxBytes, overflowCode)) return false; break;
                        case '/': if (!AppendCheckedByte(out, '/', maxBytes, overflowCode)) return false; break;
                        case 'b': if (!AppendCheckedByte(out, '\b', maxBytes, overflowCode)) return false; break;
                        case 'f': if (!AppendCheckedByte(out, '\f', maxBytes, overflowCode)) return false; break;
                        case 'n': if (!AppendCheckedByte(out, '\n', maxBytes, overflowCode)) return false; break;
                        case 'r': if (!AppendCheckedByte(out, '\r', maxBytes, overflowCode)) return false; break;
                        case 't': if (!AppendCheckedByte(out, '\t', maxBytes, overflowCode)) return false; break;
                        case 'u': {
                            uint32_t code = 0;
                            if (!ReadHex4(code)) {
                                return false;
                            }
                            if (code >= 0xD800u && code <= 0xDBFFu) {
                                if (Eof() || Take() != '\\' || Eof() || Take() != 'u') {
                                    return Fail(ErrorCode::InvalidEncoding, "unpaired surrogate");
                                }
                                uint32_t low = 0;
                                if (!ReadHex4(low) || low < 0xDC00u || low > 0xDFFFu) {
                                    return Fail(ErrorCode::InvalidEncoding, "invalid surrogate pair");
                                }
                                code = 0x10000u + ((code - 0xD800u) << 10) + (low - 0xDC00u);
                            } else if (code >= 0xDC00u && code <= 0xDFFFu) {
                                return Fail(ErrorCode::InvalidEncoding, "lone low surrogate");
                            }
                            if (!AppendUtf8(out, code, maxBytes, overflowCode)) {
                                return false;
                            }
                            break;
                        }
                        default:
                            return Fail(ErrorCode::InvalidEncoding, "invalid JSON escape");
                    }
                    continue;
                }
                if (static_cast<unsigned char>(c) < 0x20) {
                    return Fail(ErrorCode::InvalidEncoding, "control character in JSON string");
                }
                if (!AppendCheckedByte(out, c, maxBytes, overflowCode)) {
                    return false;
                }
            }
            return Fail(ErrorCode::InvalidEncoding, "unterminated JSON string");
        }
        bool ParseType(String& typeName) noexcept {
            return ParseString(typeName, 32u, ErrorCode::InvalidArgument);
        }
        bool AddArg(ArgSchema& schema, const String& name, const String& typeName, uint32_t line) noexcept {
            ArgumentType type = ArgumentType::Any;
            if (!ParseArgType(typeName.View(), type)) {
                m_failure = TableError(ErrorCode::InvalidArgument, "StringTable.Json", "unknown argument type", line);
                return false;
            }
            auto added = schema.Add(m_allocator, name.View(), type);
            if (!added) {
                m_failure = TableError(added.Code() == ErrorCode::OutOfMemory ? ErrorCode::OutOfMemory
                                                                              : ErrorCode::InvalidArgument,
                                       "StringTable.Json", "invalid argument schema", line);
                return false;
            }
            return true;
        }
        Result<void> ParseArgs(ArgSchema& schema) noexcept {
            SkipWhitespace();
            if (Peek() == '{') {
                ++m_pos;
                SkipWhitespace();
                if (Peek() == '}') {
                    ++m_pos;
                    return Result<void>::Success();
                }
                while (true) {
                    SkipWhitespace();
                    const uint32_t line = m_line;
                    String name(m_allocator);
                    if (!ParseString(name, StringTable::kMaxKeyBytes, ErrorCode::InvalidArgument)) {
                        return Failure();
                    }
                    SkipWhitespace();
                    if (!Expect(':')) {
                        return Failure();
                    }
                    String typeName(m_allocator);
                    if (!ParseType(typeName)) {
                        return Failure();
                    }
                    if (!AddArg(schema, name, typeName, line)) {
                        return Failure();
                    }
                    SkipWhitespace();
                    if (Peek() == ',') {
                        ++m_pos;
                        SkipWhitespace();
                        if (Peek() == '}') {
                            return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in args object");
                        }
                        continue;
                    }
                    if (Peek() == '}') {
                        ++m_pos;
                        return Result<void>::Success();
                    }
                    return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or '}' in args");
                }
            }
            if (Peek() == '[') {
                ++m_pos;
                SkipWhitespace();
                if (Peek() == ']') {
                    ++m_pos;
                    return Result<void>::Success();
                }
                while (true) {
                    SkipWhitespace();
                    if (!Expect('{')) {
                        return Failure();
                    }
                    String name(m_allocator);
                    String typeName(m_allocator);
                    bool hasName = false;
                    bool hasType = false;
                    uint32_t line = m_line;
                    SkipWhitespace();
                    if (Peek() != '}') {
                        while (true) {
                            SkipWhitespace();
                            const uint32_t fieldLine = m_line;
                            String fieldName(m_allocator);
                            if (!ParseString(fieldName, 32u, ErrorCode::InvalidEncoding)) {
                                return Failure();
                            }
                            SkipWhitespace();
                            if (!Expect(':')) {
                                return Failure();
                            }
                            String value(m_allocator);
                            if (!ParseString(value, StringTable::kMaxKeyBytes, ErrorCode::InvalidArgument)) {
                                return Failure();
                            }
                            if (fieldName.View() == StringView("name")) {
                                if (hasName) {
                                    return TableError(ErrorCode::DuplicateKey, "StringTable.Json",
                                                      "duplicate arg name field", fieldLine);
                                }
                                name = std::move(value);
                                hasName = true;
                                line = fieldLine;
                            } else if (fieldName.View() == StringView("type")) {
                                if (hasType) {
                                    return TableError(ErrorCode::DuplicateKey, "StringTable.Json",
                                                      "duplicate arg type field", fieldLine);
                                }
                                typeName = std::move(value);
                                hasType = true;
                            } else {
                                return TableError(ErrorCode::InvalidEncoding, "StringTable.Json",
                                                  "unknown arg field", fieldLine);
                            }
                            SkipWhitespace();
                            if (Peek() == ',') {
                                ++m_pos;
                                SkipWhitespace();
                                if (Peek() == '}') {
                                    return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in arg object");
                                }
                                continue;
                            }
                            if (Peek() == '}') {
                                break;
                            }
                            return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or '}' in arg object");
                        }
                    }
                    if (!Expect('}')) {
                        return Failure();
                    }
                    if (!hasName || !hasType) {
                        return ErrorAt(ErrorCode::InvalidEncoding, "arg object requires name and type");
                    }
                    if (!AddArg(schema, name, typeName, line)) {
                        return Failure();
                    }
                    SkipWhitespace();
                    if (Peek() == ',') {
                        ++m_pos;
                        SkipWhitespace();
                        if (Peek() == ']') {
                            return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in args array");
                        }
                        continue;
                    }
                    if (Peek() == ']') {
                        ++m_pos;
                        return Result<void>::Success();
                    }
                    return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or ']' in args array");
                }
            }
            return ErrorAt(ErrorCode::InvalidEncoding, "expected args object or array");
        }
        Result<void> ParseEntryObject(StringTableEntry& entry, bool keyProvided, uint32_t propertyLine,
                                      uint32_t& outKeyLine) noexcept {
            if (!Expect('{')) {
                return Failure();
            }
            bool hasKey = keyProvided;
            bool hasText = false;
            bool hasNote = false;
            bool hasArgs = false;
            uint32_t keyLine = propertyLine;
            SkipWhitespace();
            if (Peek() == '}') {
                return ErrorAt(ErrorCode::InvalidEncoding, "empty entry object");
            }
            while (true) {
                SkipWhitespace();
                const uint32_t fieldLine = m_line;
                String fieldName(m_allocator);
                if (!ParseString(fieldName, 32u, ErrorCode::InvalidEncoding)) {
                    return Failure();
                }
                SkipWhitespace();
                if (!Expect(':')) {
                    return Failure();
                }
                SkipWhitespace();
                if (fieldName.View() == StringView("key")) {
                    if (hasKey) {
                        return TableError(ErrorCode::DuplicateKey, "StringTable.Json", "duplicate key field", fieldLine);
                    }
                    const uint32_t valueLine = m_line;
                    if (!ParseString(entry.key, StringTable::kMaxKeyBytes, ErrorCode::InvalidArgument)) {
                        return Failure();
                    }
                    hasKey = true;
                    CaptureKey(m_diagnostic, entry.key.View());
                    keyLine = valueLine;
                } else if (fieldName.View() == StringView("text")) {
                    if (hasText) {
                        return TableError(ErrorCode::DuplicateKey, "StringTable.Json", "duplicate text field", fieldLine);
                    }
                    if (!ParseString(entry.text, StringTable::kMaxTextBytes, ErrorCode::SizeOverflow)) {
                        return Failure();
                    }
                    hasText = true;
                } else if (fieldName.View() == StringView("note")) {
                    if (hasNote) {
                        return TableError(ErrorCode::DuplicateKey, "StringTable.Json", "duplicate note field", fieldLine);
                    }
                    if (!ParseString(entry.note, StringTable::kMaxNoteBytes, ErrorCode::SizeOverflow)) {
                        return Failure();
                    }
                    hasNote = true;
                } else if (fieldName.View() == StringView("args")) {
                    if (hasArgs) {
                        return TableError(ErrorCode::DuplicateKey, "StringTable.Json", "duplicate args field", fieldLine);
                    }
                    auto status = ParseArgs(entry.schema);
                    if (!status) {
                        return status;
                    }
                    hasArgs = true;
                } else {
                    return TableError(ErrorCode::InvalidEncoding, "StringTable.Json", "unknown entry field", fieldLine);
                }
                SkipWhitespace();
                if (Peek() == ',') {
                    ++m_pos;
                    SkipWhitespace();
                    if (Peek() == '}') {
                        return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in entry object");
                    }
                    continue;
                }
                if (Peek() == '}') {
                    ++m_pos;
                    break;
                }
                return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or '}' in entry object");
            }
            if (!hasKey || !hasText) {
                return TableError(ErrorCode::InvalidEncoding, "StringTable.Json", "entry requires key and text",
                                  propertyLine);
            }
            if (!ValidKey(entry.key.View())) {
                return TableError(ErrorCode::InvalidArgument, "StringTable.Json", "invalid string table key", keyLine);
            }
            outKeyLine = keyLine;
            return Result<void>::Success();
        }
        Result<void> ParseEntriesArray() noexcept {
            if (!Expect('[')) {
                return Failure();
            }
            SkipWhitespace();
            if (Peek() == ']') {
                ++m_pos;
                return Result<void>::Success();
            }
            while (true) {
                SkipWhitespace();
                const uint32_t entryLine = m_line;
                CaptureKey(m_diagnostic, {});
                StringTableEntry entry(m_allocator);
                uint32_t keyLine = entryLine;
                auto status = ParseEntryObject(entry, false, entryLine, keyLine);
                if (!status) {
                    return status;
                }
                auto appended = AppendEntry(m_table, std::move(entry), keyLine, "StringTable.Json");
                if (!appended) {
                    return appended;
                }
                SkipWhitespace();
                if (Peek() == ',') {
                    ++m_pos;
                    SkipWhitespace();
                    if (Peek() == ']') {
                        return ErrorAt(ErrorCode::InvalidEncoding, "trailing comma in entries array");
                    }
                    continue;
                }
                if (Peek() == ']') {
                    ++m_pos;
                    return Result<void>::Success();
                }
                return ErrorAt(ErrorCode::InvalidEncoding, "expected ',' or ']' in entries array");
            }
        }

        StringTable& m_table;
        StringView m_input;
        AllocatorContext m_allocator;
        TableDiagnostic* m_diagnostic;
        size_t m_pos = 0;
        uint32_t m_line = 1;
        Error m_failure{};
    };
};

Result<StringTable> StringTable::Parse(AllocatorContext allocator, StringView utf8, StringTableFormat format) noexcept {
    return StringTableParser::Parse(allocator, utf8, format);
}

Result<StringTable> StringTable::ParseDetailed(AllocatorContext allocator, StringView utf8, StringTableFormat format,
                                               TableDiagnostic& diagnostic) noexcept {
    diagnostic = {};
    auto result = StringTableParser::Parse(allocator, utf8, format, &diagnostic);
    if (result) {
        diagnostic = {};
    } else {
        diagnostic.line = result.GetError().position;
    }
    return result;
}

LocaleState* StringTable::State() const noexcept {
    return m_storage ? m_storage->state.Get() : nullptr;
}

bool StringTable::EnsureState() noexcept {
    if (!m_storage && m_allocator.IsValid()) {
        m_storage = MakeUnique<Storage>(m_allocator, m_allocator);
    }
    if (m_storage && !m_storage->state) {
        m_storage->state = MakeUnique<LocaleState>(m_allocator);
    }
    return State() != nullptr;
}

void StringTable::TransferStateTo(StringTable& target) noexcept {
    if (m_storage && target.m_storage && m_storage->state) {
        target.m_storage->state = std::move(m_storage->state);
    }
}

StringTable::StringTable() noexcept = default;
StringTable::StringTable(AllocatorContext allocator) noexcept : m_allocator(allocator) {
    if (allocator.IsValid()) {
        m_storage = MakeUnique<Storage>(allocator, allocator);
    }
}
StringTable::~StringTable() = default;
StringTable::StringTable(StringTable&& other) noexcept
    : m_allocator(other.m_allocator), m_storage(std::move(other.m_storage)), m_generation(other.m_generation) {
    other.m_generation = 0;
}
StringTable& StringTable::operator=(StringTable&& other) noexcept {
    if (this != &other) {
        m_allocator = other.m_allocator;
        m_storage = std::move(other.m_storage);
        m_generation = other.m_generation;
        other.m_generation = 0;
    }
    return *this;
}

size_t StringTable::Size() const noexcept {
    return m_storage ? m_storage->entries.Size() : 0;
}
Result<StringTable> StringTable::ParseCsv(AllocatorContext allocator, StringView utf8) noexcept {
    return Parse(allocator, utf8, StringTableFormat::Csv);
}
Result<StringTable> StringTable::ParseJson(AllocatorContext allocator, StringView utf8) noexcept {
    return Parse(allocator, utf8, StringTableFormat::Json);
}

Result<void> StringTable::Load(StringView utf8, StringTableFormat format) noexcept {
    if (m_generation == UINT64_MAX) {
        return TableError(ErrorCode::Overflow, "StringTable", "table generation overflow", 0);
    }
    auto candidate = Parse(m_allocator, utf8, format);
    if (!candidate) {
        return candidate.GetError();
    }
    candidate.Value().m_generation = m_generation + 1;
    *this = std::move(candidate.Value());
    return Result<void>::Success();
}
Result<void> StringTable::LoadCsv(StringView utf8) noexcept {
    return Load(utf8, StringTableFormat::Csv);
}
Result<void> StringTable::LoadJson(StringView utf8) noexcept {
    return Load(utf8, StringTableFormat::Json);
}

const StringTableEntry* StringTable::Find(LocKey key) const noexcept {
    if (!m_storage || m_storage->buckets.IsEmpty() || key.IsEmpty() || key.Size() > kMaxKeyBytes || !key.Data()) {
        return nullptr;
    }
    const uint32_t hash = static_cast<uint32_t>(Fnv1a64(key));
    const uint32_t encoded = m_storage->buckets.Data()[m_storage->Probe(key, hash)];
    return encoded ? &m_storage->entries.Data()[encoded - 1u] : nullptr;
}

const StringTableEntry* StringTable::EntryAt(size_t index) const noexcept {
    return m_storage && index < m_storage->entries.Size() ? &m_storage->entries.Data()[index] : nullptr;
}

} // namespace nova::i18n
