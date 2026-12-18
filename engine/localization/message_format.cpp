#include "message_format.hpp"

#include <string.h>

namespace nova::i18n {
namespace {
Error MsgError(ErrorCode code, const char* message, uint32_t position) {
    return Error{code, StringView("MessageFormat"), StringView(message), position};
}

bool IsIdentStart(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}
bool IsIdentChar(char c) noexcept {
    return IsIdentStart(c) || (c >= '0' && c <= '9') || c == '.' || c == '-';
}
bool IsAlphaChar(char c) noexcept {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
}
bool IsSpaceChar(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool AppendBytes(String& out, const char* data, size_t size) noexcept {
    if (size == 0) {
        return true;
    }
    return out.TryAppend(StringView(data, size));
}
bool AppendText(String& out, StringView text) noexcept {
    return out.TryAppend(text);
}

bool AppendUnsigned(String& out, uint64_t value) noexcept {
    char buffer[32]{};
    size_t count = 0;
    do {
        buffer[count++] = static_cast<char>('0' + (value % 10u));
        value /= 10u;
    } while (value != 0);
    char reversed[32]{};
    for (size_t i = 0; i < count; ++i) {
        reversed[i] = buffer[count - 1 - i];
    }
    return AppendBytes(out, reversed, count);
}

bool AppendInteger(String& out, int64_t value) noexcept {
    if (value < 0) {
        if (!AppendText(out, StringView("-"))) {
            return false;
        }
        uint64_t magnitude = static_cast<uint64_t>(-(value + 1)) + 1u;
        return AppendUnsigned(out, magnitude);
    }
    return AppendUnsigned(out, static_cast<uint64_t>(value));
}

bool FiniteDouble(double value) noexcept {
    return value == value && value <= 1.7976931348623157e308 && value >= -1.7976931348623157e308;
}

bool MatchesInteger(double value, int64_t expected) noexcept {
    // Converting the selector to double first aliases distinct integers above 2^53.
    if (!(value >= -0x1p63 && value < 0x1p63)) {
        return false;
    }
    return static_cast<int64_t>(value) == expected && value == static_cast<double>(expected);
}

// Decimal digits have already been validated. Keep conversion independent of
// the process locale, rounding once to binary64 rather than comparing epsilons.
double SelectorMagnitude(uint64_t whole, char* fraction, size_t length) noexcept {
    while (length && fraction[length - 1] == '0') {
        --length;
    }
    if (length <= 15) {
        uint64_t scaled = whole;
        uint64_t divisor = 1;
        for (size_t i = 0; i < length && scaled < (1ull << 53); ++i) {
            scaled = scaled * 10 + static_cast<uint64_t>(fraction[i] - '0');
            divisor *= 10;
        }
        if (scaled < (1ull << 53)) {
            return static_cast<double>(scaled) / static_cast<double>(divisor);
        }
    }
    // Bounded by the 64-byte selector token. Extract significand bits by
    // doubling the remaining decimal fraction, then round ties to even.
    double unit = 1.0;
    while (length) {
        unsigned carry = 0;
        for (size_t i = length; i > 0; --i) {
            const unsigned digit = 2u * static_cast<unsigned>(fraction[i - 1] - '0') + carry;
            fraction[i - 1] = static_cast<char>('0' + digit % 10u);
            carry = digit / 10u;
        }
        while (length && fraction[length - 1] == '0') {
            --length;
        }
        if (whole >= (1ull << 52)) {
            if (carry && (length || (whole & 1u))) {
                ++whole;
            }
            break;
        }
        whole = whole * 2 + carry;
        unit *= 0.5;
    }
    return static_cast<double>(whole) * unit;
}

bool AppendFloat(String& out, double value) noexcept {
    if (!FiniteDouble(value)) {
        return AppendText(out, StringView("NaN"));
    }
    const bool negative = value < 0.0;
    double magnitude = negative ? -value : value;
    if (magnitude > 9.0e15) {
        return false;
    }
    uint64_t scaled = static_cast<uint64_t>(magnitude * 100.0 + 0.5);
    const uint64_t whole = scaled / 100u;
    const uint64_t fraction = scaled % 100u;
    if (negative && whole == 0 && fraction == 0) {
        return AppendText(out, StringView("0"));
    }
    if (negative) {
        if (!AppendText(out, StringView("-"))) {
            return false;
        }
    }
    if (!AppendUnsigned(out, whole)) {
        return false;
    }
    if (fraction != 0) {
        char digits[3] = {static_cast<char>('0' + (fraction / 10u)), static_cast<char>('0' + (fraction % 10u)), 0};
        size_t length = 2;
        if (digits[1] == '0') {
            length = 1;
        }
        if (!AppendText(out, StringView(".")) || !AppendBytes(out, digits, length)) {
            return false;
        }
    }
    return true;
}

bool AppendEscapedMarkup(String& out, StringView text) noexcept {
    for (size_t i = 0; i < text.Size(); ++i) {
        const char c = text[i];
        const char* replacement = nullptr;
        switch (c) {
            case '&': replacement = "&amp;"; break;
            case '<': replacement = "&lt;"; break;
            case '>': replacement = "&gt;"; break;
            case '"': replacement = "&quot;"; break;
            case '\'': replacement = "&#39;"; break;
            default: break;
        }
        if (replacement != nullptr) {
            if (!AppendText(out, StringView(replacement))) {
                return false;
            }
        } else if (!AppendBytes(out, &c, 1)) {
            return false;
        }
    }
    return true;
}

const LocArg* FindArg(Span<const LocArg> args, StringView key) noexcept {
    for (size_t i = 0; i < args.Size(); ++i) {
        if (args[i].key == key) {
            return &args[i];
        }
    }
    return nullptr;
}

struct NumericValue {
    LocArgKind kind = LocArgKind::Int64;
    int64_t intValue = 0;
    double doubleValue = 0.0;
};

bool AppendNumeric(String& out, const NumericValue& value) noexcept {
    if (value.kind == LocArgKind::Int64) {
        return AppendInteger(out, value.intValue);
    }
    return AppendFloat(out, value.doubleValue);
}

struct PluralOperands {
    uint64_t integer = 0;
    uint32_t fracDigits = 0;
    uint32_t fracValue = 0;
    bool valid = true;
};

PluralOperands ExtractDecimalOperands(double value) noexcept {
    PluralOperands ops{};
    if (!FiniteDouble(value)) {
        ops.valid = false;
        return ops;
    }
    const double magnitude = value < 0.0 ? -value : value;
    if (magnitude > 9.0e15) {
        ops.valid = false;
        return ops;
    }
    const uint64_t scaled = static_cast<uint64_t>(magnitude * 100.0 + 0.5);
    ops.integer = scaled / 100u;
    const uint64_t frac2 = scaled % 100u;
    if (frac2 == 0) {
        ops.fracDigits = 0;
        ops.fracValue = 0;
    } else if (frac2 % 10u == 0) {
        ops.fracDigits = 1;
        ops.fracValue = static_cast<uint32_t>(frac2 / 10u);
    } else {
        ops.fracDigits = 2;
        ops.fracValue = static_cast<uint32_t>(frac2);
    }
    return ops;
}

PluralCategory SelectPluralOperands(StringView language, const PluralOperands& ops, bool ordinal) noexcept {
    if (!ops.valid) {
        return PluralCategory::Other;
    }
    const uint64_t i = ops.integer;
    const uint32_t v = ops.fracDigits;
    const uint64_t mod10 = i % 10u;
    const uint64_t mod100 = i % 100u;

    if (language == StringView("en")) {
        if (ordinal) {
            if (v != 0) return PluralCategory::Other;
            if (mod10 == 1 && mod100 != 11) return PluralCategory::One;
            if (mod10 == 2 && mod100 != 12) return PluralCategory::Two;
            if (mod10 == 3 && mod100 != 13) return PluralCategory::Few;
            return PluralCategory::Other;
        }
        return (i == 1 && v == 0) ? PluralCategory::One : PluralCategory::Other;
    }
    if (language == StringView("de")) {
        if (ordinal) {
            return PluralCategory::Other;
        }
        return (i == 1 && v == 0) ? PluralCategory::One : PluralCategory::Other;
    }
    if (language == StringView("fr")) {
        if (ordinal) {
            return (i == 1 && v == 0) ? PluralCategory::One : PluralCategory::Other;
        }
        if (i == 0 || i == 1) {
            return PluralCategory::One;
        }
        if (v == 0 && (i % 1000000u) == 0) {
            return PluralCategory::Many;
        }
        return PluralCategory::Other;
    }
    if (language == StringView("es")) {
        if (ordinal) {
            return PluralCategory::Other;
        }
        if (i == 1 && v == 0) {
            return PluralCategory::One;
        }
        if (i != 0 && v == 0 && (i % 1000000u) == 0) {
            return PluralCategory::Many;
        }
        return PluralCategory::Other;
    }
    if (language == StringView("pt")) {
        if (ordinal) {
            return PluralCategory::Other;
        }
        if (i == 0 || i == 1) {
            return PluralCategory::One;
        }
        if (v == 0 && (i % 1000000u) == 0) {
            return PluralCategory::Many;
        }
        return PluralCategory::Other;
    }
    if (language == StringView("zh") || language == StringView("ja") || language == StringView("ko")) {
        return PluralCategory::Other;
    }
    if (language == StringView("ru")) {
        if (ordinal || v != 0) {
            return PluralCategory::Other;
        }
        if (mod10 == 1 && mod100 != 11) return PluralCategory::One;
        if (mod10 >= 2 && mod10 <= 4 && !(mod100 >= 12 && mod100 <= 14)) return PluralCategory::Few;
        if (mod10 == 0 || (mod10 >= 5 && mod10 <= 9) || (mod100 >= 11 && mod100 <= 14)) return PluralCategory::Many;
        return PluralCategory::Other;
    }
    if (language == StringView("ar")) {
        if (ordinal || v != 0) {
            return PluralCategory::Other;
        }
        if (i == 0) return PluralCategory::Zero;
        if (i == 1) return PluralCategory::One;
        if (i == 2) return PluralCategory::Two;
        if (mod100 >= 3 && mod100 <= 10) return PluralCategory::Few;
        if (mod100 >= 11 && mod100 <= 99) return PluralCategory::Many;
        return PluralCategory::Other;
    }
    return PluralCategory::Other;
}

bool AppendOwnedSlice(String& out, const String& owned, uint32_t start, uint32_t length) noexcept {
    if (length == 0) {
        return true;
    }
    if (owned.Data() == nullptr || start > owned.Size() || length > owned.Size() - start) {
        return false;
    }
    return out.TryAppend(StringView(owned.Data() + start, length));
}

bool SliceEquals(const String& owned, uint32_t start, uint32_t length, StringView other) noexcept {
    if (other.Size() != length) {
        return false;
    }
    if (length == 0) {
        return true;
    }
    if (owned.Data() == nullptr || start > owned.Size() || length > owned.Size() - start) {
        return false;
    }
    return memcmp(owned.Data() + start, other.Data(), length) == 0;
}

} // namespace

class MessageCompiler {
public:
    MessageCompiler(CompiledMessage& message, StringView pattern, const ArgSchema* schema) noexcept
        : m(message), m_pattern(pattern), m_schema(schema) {}

    [[nodiscard]] Result<void> Run() noexcept {
        uint32_t first = UINT32_MAX;
        uint32_t last = UINT32_MAX;
        auto status = ParseSequence(0, 0, false, 0, 0, 0, first, last);
        if (!status) {
            return status;
        }
        m.m_rootFirst = first;
        return Result<void>::Success();
    }

private:
    Error Fail(ErrorCode code, const char* text, uint32_t position) const noexcept {
        return MsgError(code, text, position);
    }

    bool AppendOwned(StringView source, uint32_t& outStart, uint32_t& outLength) noexcept {
        if (source.Size() == 0) {
            outStart = 0;
            outLength = 0;
            return true;
        }
        outStart = static_cast<uint32_t>(m.m_ownedText.Size());
        outLength = static_cast<uint32_t>(source.Size());
        return m.m_ownedText.TryAppend(source);
    }

    void SkipSpaces() noexcept {
        while (m_pos < m_pattern.Size() && IsSpaceChar(m_pattern[m_pos])) {
            ++m_pos;
        }
    }

    Result<void> ParseSequence(char terminator, uint32_t depth, bool hasPlural, uint32_t pluralStart,
                               uint32_t pluralLength, uint32_t contextStart, uint32_t& outFirst,
                               uint32_t& outLast) noexcept {
        outFirst = UINT32_MAX;
        outLast = UINT32_MAX;
        uint32_t literalStart = static_cast<uint32_t>(m.m_ownedText.Size());
        uint32_t literalLength = 0;
        auto flushLiteral = [&]() noexcept -> bool {
            if (literalLength == 0) {
                return true;
            }
            if (m.m_nodeCount >= CompiledMessage::kMaxNodes) {
                return false;
            }
            CompiledMessage::Node node{};
            node.kind = CompiledMessage::NodeKind::Literal;
            node.textStart = literalStart;
            node.textLength = literalLength;
            node.sourcePos = static_cast<uint32_t>(m_pos);
            const uint32_t index = m.m_nodeCount++;
            m.m_nodes[index] = node;
            if (outFirst == UINT32_MAX) {
                outFirst = index;
            } else {
                m.m_nodes[outLast].nextSibling = index;
            }
            outLast = index;
            literalStart = static_cast<uint32_t>(m.m_ownedText.Size());
            literalLength = 0;
            return true;
        };
        auto appendLiteralByte = [&](char c) noexcept -> bool {
            if (!m.m_ownedText.TryAppend(StringView(&c, 1))) {
                return false;
            }
            ++literalLength;
            return true;
        };
        if (depth > CompiledMessage::kMaxNesting) {
            return Fail(ErrorCode::OutOfCapacity, "placeholder nesting too deep",
                        static_cast<uint32_t>(contextStart));
        }
        while (m_pos < m_pattern.Size()) {
            const char c = m_pattern[m_pos];
            if (c == '{') {
                if (m_pos + 1 < m_pattern.Size() && m_pattern[m_pos + 1] == '{') {
                    if (!appendLiteralByte('{')) {
                        return Fail(ErrorCode::OutOfMemory, "message literal storage",
                                    static_cast<uint32_t>(m_pos));
                    }
                    m_pos += 2;
                    continue;
                }
                if (!flushLiteral()) {
                    return Fail(ErrorCode::OutOfCapacity, "message node capacity", static_cast<uint32_t>(m_pos));
                }
                uint32_t placeholderIndex = UINT32_MAX;
                auto parsed = ParsePlaceholder(depth, hasPlural, pluralStart, pluralLength, placeholderIndex);
                if (!parsed) {
                    return parsed;
                }
                if (outFirst == UINT32_MAX) {
                    outFirst = placeholderIndex;
                } else {
                    m.m_nodes[outLast].nextSibling = placeholderIndex;
                }
                outLast = placeholderIndex;
                // ParsePlaceholder appends argument names and branch keys to m_ownedText;
                // refresh literalStart so subsequent literals slice the new tail.
                literalStart = static_cast<uint32_t>(m.m_ownedText.Size());
                continue;
            }
            if (c == '}') {
                if (terminator == '}') {
                    if (!flushLiteral()) {
                        return Fail(ErrorCode::OutOfCapacity, "message node capacity",
                                    static_cast<uint32_t>(m_pos));
                    }
                    ++m_pos;
                    return Result<void>::Success();
                }
                if (m_pos + 1 < m_pattern.Size() && m_pattern[m_pos + 1] == '}') {
                    if (!appendLiteralByte('}')) {
                        return Fail(ErrorCode::OutOfMemory, "message literal storage",
                                    static_cast<uint32_t>(m_pos));
                    }
                    m_pos += 2;
                    continue;
                }
                return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", static_cast<uint32_t>(m_pos));
            }
            if (c == '#' && hasPlural) {
                if (!flushLiteral()) {
                    return Fail(ErrorCode::OutOfCapacity, "message node capacity", static_cast<uint32_t>(m_pos));
                }
                if (m.m_nodeCount >= CompiledMessage::kMaxNodes) {
                    return Fail(ErrorCode::OutOfCapacity, "message node capacity", static_cast<uint32_t>(m_pos));
                }
                CompiledMessage::Node node{};
                node.kind = CompiledMessage::NodeKind::PluralHash;
                node.textStart = pluralStart;
                node.textLength = pluralLength;
                node.sourcePos = static_cast<uint32_t>(m_pos);
                const uint32_t index = m.m_nodeCount++;
                m.m_nodes[index] = node;
                if (outFirst == UINT32_MAX) {
                    outFirst = index;
                } else {
                    m.m_nodes[outLast].nextSibling = index;
                }
                outLast = index;
                ++m_pos;
                continue;
            }
            if (!appendLiteralByte(c)) {
                return Fail(ErrorCode::OutOfMemory, "message literal storage", static_cast<uint32_t>(m_pos));
            }
            ++m_pos;
        }
        if (terminator != 0) {
            return Fail(ErrorCode::InvalidEncoding, "unclosed placeholder", contextStart);
        }
        if (!flushLiteral()) {
            return Fail(ErrorCode::OutOfCapacity, "message node capacity", static_cast<uint32_t>(m_pattern.Size()));
        }
        return Result<void>::Success();
    }

    bool ReadIdentifier(char* out, size_t capacity, size_t& length, bool alphaOnly) noexcept {
        length = 0;
        if (m_pos >= m_pattern.Size()) {
            return false;
        }
        const char first = m_pattern[m_pos];
        if (alphaOnly ? !IsAlphaChar(first) : !IsIdentStart(first)) {
            return false;
        }
        while (m_pos < m_pattern.Size()) {
            const char c = m_pattern[m_pos];
            if (alphaOnly ? !IsAlphaChar(c) : !IsIdentChar(c)) {
                break;
            }
            if (length + 1 >= capacity) {
                return false;
            }
            out[length++] = c;
            ++m_pos;
        }
        out[length] = '\0';
        return true;
    }

    bool ReadExactSelector(char* out, size_t capacity, size_t& length,
                           CompiledMessage::BranchMatchKind& outKind, int64_t& outInt,
                           double& outDouble) noexcept {
        length = 0;
        outKind = CompiledMessage::BranchMatchKind::Key;
        outInt = 0;
        outDouble = 0.0;
        if (m_pos >= m_pattern.Size() || m_pattern[m_pos] != '=') {
            return false;
        }
        const size_t tokenStart = m_pos++;
        bool negative = false;
        if (m_pos < m_pattern.Size() && m_pattern[m_pos] == '-') {
            negative = true;
            ++m_pos;
        }
        if (m_pos >= m_pattern.Size() || m_pattern[m_pos] < '0' || m_pattern[m_pos] > '9') {
            return false;
        }
        const uint64_t limit = negative ? (static_cast<uint64_t>(INT64_MAX) + 1u) : static_cast<uint64_t>(INT64_MAX);
        uint64_t intPart = 0;
        while (m_pos < m_pattern.Size() && m_pattern[m_pos] >= '0' && m_pattern[m_pos] <= '9') {
            const uint64_t digit = static_cast<uint64_t>(m_pattern[m_pos++] - '0');
            if (intPart > (limit - digit) / 10u) {
                return false;
            }
            intPart = intPart * 10u + digit;
        }
        bool hasNonZeroFrac = false;
        size_t fractionStart = m_pos;
        if (m_pos < m_pattern.Size() && m_pattern[m_pos] == '.') {
            ++m_pos;
            if (m_pos >= m_pattern.Size() || m_pattern[m_pos] < '0' || m_pattern[m_pos] > '9') {
                return false;
            }
            fractionStart = m_pos;
            while (m_pos < m_pattern.Size() && m_pattern[m_pos] >= '0' && m_pattern[m_pos] <= '9') {
                hasNonZeroFrac |= m_pattern[m_pos++] != '0';
            }
        }
        const size_t tokenLen = m_pos - tokenStart;
        if (tokenLen + 1 >= capacity) {
            return false;
        }
        memcpy(out, m_pattern.Data() + tokenStart, tokenLen);
        out[tokenLen] = '\0';
        length = tokenLen;
        if (hasNonZeroFrac) {
            if (static_cast<double>(intPart) > 9.0e15) {
                return false;
            }
            char digits[64]{};
            const size_t count = m_pos - fractionStart;
            memcpy(digits, m_pattern.Data() + fractionStart, count);
            const double combined = SelectorMagnitude(intPart, digits, count);
            if (combined == static_cast<double>(static_cast<uint64_t>(combined))) {
                // A fractional selector rounded to an integer cannot be
                // distinguished from that integer by a Float64 argument.
                return false;
            }
            outKind = CompiledMessage::BranchMatchKind::ExactDecimal;
            outDouble = negative ? -combined : combined;
        } else {
            outKind = CompiledMessage::BranchMatchKind::ExactInt;
            if (intPart == 0) {
                outInt = 0;
            } else if (negative) {
                outInt = (intPart == static_cast<uint64_t>(INT64_MAX) + 1u)
                             ? INT64_MIN
                             : -static_cast<int64_t>(intPart);
            } else {
                outInt = static_cast<int64_t>(intPart);
            }
            outDouble = static_cast<double>(outInt);
        }
        return true;
    }

    Result<void> ParsePlaceholder(uint32_t depth, bool outerHasPlural, uint32_t outerPluralStart,
                                  uint32_t outerPluralLength, uint32_t& outIndex) noexcept {
        const uint32_t start = static_cast<uint32_t>(m_pos);
        ++m_pos; // '{'
        SkipSpaces();
        char name[64]{};
        size_t nameLength = 0;
        if (!ReadIdentifier(name, sizeof(name), nameLength, false)) {
            return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
        }
        const StringView nameView(name, nameLength);
        uint32_t nameOwnedStart = 0;
        uint32_t nameOwnedLength = 0;
        if (!AppendOwned(nameView, nameOwnedStart, nameOwnedLength)) {
            return Fail(ErrorCode::OutOfMemory, "message owned text", start);
        }
        const ArgDecl* declared = m_schema != nullptr ? m_schema->Find(nameView) : nullptr;
        if (m_schema != nullptr && declared == nullptr) {
            return Fail(ErrorCode::InvalidArgument, "undeclared argument", start);
        }
        SkipSpaces();
        if (m_pos >= m_pattern.Size()) {
            return Fail(ErrorCode::InvalidEncoding, "unclosed placeholder", start);
        }
        if (m_pos < m_pattern.Size() && m_pattern[m_pos] == '}') {
            ++m_pos;
            if (m.m_nodeCount >= CompiledMessage::kMaxNodes) {
                return Fail(ErrorCode::OutOfCapacity, "message node capacity", start);
            }
            CompiledMessage::Node node{};
            node.kind = CompiledMessage::NodeKind::Argument;
            node.textStart = nameOwnedStart;
            node.textLength = nameOwnedLength;
            node.sourcePos = start;
            node.argType = declared != nullptr ? declared->type : ArgumentType::Any;
            outIndex = m.m_nodeCount++;
            m.m_nodes[outIndex] = node;
            return Result<void>::Success();
        }
        if (m_pattern[m_pos] != ',') {
            return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
        }
        ++m_pos;
        SkipSpaces();
        char typeName[32]{};
        size_t typeLength = 0;
        if (!ReadIdentifier(typeName, sizeof(typeName), typeLength, true)) {
            return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
        }
        const StringView typeView(typeName, typeLength);
        SkipSpaces();
        if (typeView == StringView("number")) {
            if (m_pos >= m_pattern.Size() || m_pattern[m_pos] != '}') {
                return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
            }
            ++m_pos;
            if (declared != nullptr && declared->type == ArgumentType::String) {
                return Fail(ErrorCode::InvalidArgument, "number argument requires numeric value", start);
            }
            if (m.m_nodeCount >= CompiledMessage::kMaxNodes) {
                return Fail(ErrorCode::OutOfCapacity, "message node capacity", start);
            }
            CompiledMessage::Node node{};
            node.kind = CompiledMessage::NodeKind::NumberArg;
            node.textStart = nameOwnedStart;
            node.textLength = nameOwnedLength;
            node.sourcePos = start;
            node.argType = ArgumentType::Number;
            outIndex = m.m_nodeCount++;
            m.m_nodes[outIndex] = node;
            return Result<void>::Success();
        }
        const bool isPlural = typeView == StringView("plural");
        const bool isOrdinal = typeView == StringView("selectordinal");
        const bool isSelect = typeView == StringView("select");
        if (!isPlural && !isOrdinal && !isSelect) {
            return Fail(ErrorCode::InvalidEncoding, "unknown placeholder type", start);
        }
        if (declared != nullptr) {
            if ((isPlural || isOrdinal) && declared->type == ArgumentType::String) {
                return Fail(ErrorCode::InvalidArgument, "plural selector requires number", start);
            }
            if (isSelect && declared->type != ArgumentType::String && declared->type != ArgumentType::Any) {
                return Fail(ErrorCode::InvalidArgument, "select selector requires string", start);
            }
        }
        if (m_pos >= m_pattern.Size() || m_pattern[m_pos] != ',') {
            return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
        }
        ++m_pos;
        if (m.m_nodeCount >= CompiledMessage::kMaxNodes) {
            return Fail(ErrorCode::OutOfCapacity, "message node capacity", start);
        }
        const uint32_t placeholderIndex = m.m_nodeCount++;
        CompiledMessage::Node node{};
        node.kind = isPlural ? CompiledMessage::NodeKind::Plural
                             : (isOrdinal ? CompiledMessage::NodeKind::SelectOrdinal : CompiledMessage::NodeKind::Select);
        node.textStart = nameOwnedStart;
        node.textLength = nameOwnedLength;
        node.sourcePos = start;
        uint32_t branchCount = 0;
        bool hasOther = false;
        const bool branchPlural = isPlural || isOrdinal;
        while (true) {
            SkipSpaces();
            if (m_pos >= m_pattern.Size()) {
                return Fail(ErrorCode::InvalidEncoding, "unclosed placeholder", start);
            }
            if (m_pattern[m_pos] == '}') {
                ++m_pos;
                break;
            }
            char key[64]{};
            size_t keyLength = 0;
            CompiledMessage::BranchMatchKind matchKind = CompiledMessage::BranchMatchKind::Key;
            int64_t exactInt = 0;
            double exactDouble = 0.0;
            if (branchPlural && m_pattern[m_pos] == '=') {
                if (!ReadExactSelector(key, sizeof(key), keyLength, matchKind, exactInt, exactDouble)) {
                    return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
                }
            } else {
                if (!ReadIdentifier(key, sizeof(key), keyLength, false)) {
                    return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
                }
                if (branchPlural) {
                    PluralCategory category = PluralCategory::Other;
                    if (!ParsePluralCategory(StringView(key, keyLength), category)) {
                        return Fail(ErrorCode::InvalidArgument, "unknown plural category", start);
                    }
                }
            }
            const StringView keyView(key, keyLength);
            SkipSpaces();
            if (m_pos >= m_pattern.Size() || m_pattern[m_pos] != '{') {
                return Fail(ErrorCode::InvalidEncoding, "malformed placeholder", start);
            }
            ++m_pos;
            uint32_t keyOwnedStart = 0;
            uint32_t keyOwnedLength = 0;
            if (!AppendOwned(keyView, keyOwnedStart, keyOwnedLength)) {
                return Fail(ErrorCode::OutOfMemory, "message owned text", start);
            }
            for (uint32_t i = 0; i < branchCount; ++i) {
                const CompiledMessage::Branch& existing = m.m_branches[node.branchIndices[i]];
                bool duplicate = false;
                if (matchKind == CompiledMessage::BranchMatchKind::Key &&
                    existing.matchKind == CompiledMessage::BranchMatchKind::Key) {
                    duplicate = SliceEquals(m.m_ownedText, existing.keyStart, existing.keyLength, keyView);
                } else if (matchKind == CompiledMessage::BranchMatchKind::ExactInt &&
                           existing.matchKind == CompiledMessage::BranchMatchKind::ExactInt) {
                    duplicate = (existing.exactInt == exactInt);
                } else if (matchKind == CompiledMessage::BranchMatchKind::ExactDecimal &&
                           existing.matchKind == CompiledMessage::BranchMatchKind::ExactDecimal) {
                    duplicate = existing.exactDouble == exactDouble;
                }
                if (duplicate) {
                    return Fail(ErrorCode::InvalidArgument, "duplicate branch key", start);
                }
            }
            if (branchCount >= node.branchIndices.Size() || m.m_branchCount >= CompiledMessage::kMaxBranches) {
                return Fail(ErrorCode::OutOfCapacity, "message branch capacity", start);
            }
            const uint32_t branchSlot = m.m_branchCount++;
            node.branchIndices[branchCount] = branchSlot;
            uint32_t firstNode = UINT32_MAX;
            uint32_t lastNode = UINT32_MAX;
            const uint32_t nextPluralStart = branchPlural ? nameOwnedStart : outerPluralStart;
            const uint32_t nextPluralLength = branchPlural ? nameOwnedLength : outerPluralLength;
            const bool nextHasPlural = branchPlural ? true : outerHasPlural;
            auto bodyStatus = ParseSequence('}', depth + 1, nextHasPlural, nextPluralStart, nextPluralLength,
                                            start, firstNode, lastNode);
            if (!bodyStatus) {
                return bodyStatus;
            }
            CompiledMessage::Branch& branch = m.m_branches[branchSlot];
            branch.keyStart = keyOwnedStart;
            branch.keyLength = keyOwnedLength;
            branch.firstNode = firstNode;
            branch.matchKind = matchKind;
            branch.exactInt = exactInt;
            branch.exactDouble = exactDouble;
            ++branchCount;
            if (matchKind == CompiledMessage::BranchMatchKind::Key && keyView == StringView("other")) {
                hasOther = true;
            }
            SkipSpaces();
            if (m_pos < m_pattern.Size() && m_pattern[m_pos] == ',') {
                ++m_pos;
                continue;
            }
            if (m_pos < m_pattern.Size() && m_pattern[m_pos] == '}') {
                ++m_pos;
                break;
            }
            if (m_pos >= m_pattern.Size()) {
                return Fail(ErrorCode::InvalidEncoding, "unclosed placeholder", start);
            }
            // Branches in ICU plural/select syntax may be separated by whitespace.
        }
        if (branchCount == 0 || !hasOther) {
            return Fail(ErrorCode::InvalidArgument, "missing other branch", start);
        }
        node.branchCount = branchCount;
        m.m_nodes[placeholderIndex] = node;
        outIndex = placeholderIndex;
        return Result<void>::Success();
    }

    CompiledMessage& m;
    StringView m_pattern;
    const ArgSchema* m_schema = nullptr;
    size_t m_pos = 0;
};

const ArgDecl* ArgSchema::Find(StringView name) const noexcept {
    for (uint32_t i = 0; i < count && i < kMaxArgs; ++i) {
        if (args[i].name.View() == name) {
            return &args[i];
        }
    }
    return nullptr;
}

Result<void> ArgSchema::Add(AllocatorContext allocator, StringView name, ArgumentType type) noexcept {
    if (!allocator.IsValid()) {
        return Error{ErrorCode::InvalidState, StringView("ArgSchema"), StringView("allocator unavailable"), 0};
    }
    if (name.IsEmpty() || name.Size() > 48 || name.ContainsEmbeddedNul()) {
        return Error{ErrorCode::InvalidArgument, StringView("ArgSchema"), StringView("invalid argument name"), 0};
    }
    for (size_t i = 0; i < name.Size(); ++i) {
        const char c = name[i];
        const bool valid = (i == 0 && IsIdentStart(c)) ||
                           (i != 0 && (IsIdentStart(c) || (c >= '0' && c <= '9') || c == '.' || c == '-'));
        if (!valid) {
            return Error{ErrorCode::InvalidArgument, StringView("ArgSchema"),
                         StringView("invalid argument name"), static_cast<uint32_t>(i)};
        }
    }
    if (Find(name) != nullptr) {
        return Error{ErrorCode::DuplicateKey, StringView("ArgSchema"), StringView("duplicate argument name"), 0};
    }
    if (count >= kMaxArgs) {
        return Error{ErrorCode::OutOfCapacity, StringView("ArgSchema"), StringView("argument schema capacity"), 0};
    }
    ArgDecl& decl = args[count];
    decl.name = String(allocator);
    if (!decl.name.TryAssign(name)) {
        return Error{ErrorCode::OutOfMemory, StringView("ArgSchema"), StringView("argument storage"), 0};
    }
    decl.type = type;
    ++count;
    return Result<void>::Success();
}

LocArg LocArg::FromString(StringView key, StringView value) noexcept {
    LocArg arg{};
    arg.key = key;
    arg.kind = LocArgKind::String;
    arg.text = value;
    return arg;
}
LocArg LocArg::FromInt(StringView key, int64_t value) noexcept {
    LocArg arg{};
    arg.key = key;
    arg.kind = LocArgKind::Int64;
    arg.intValue = value;
    return arg;
}
LocArg LocArg::FromFloat(StringView key, double value) noexcept {
    LocArg arg{};
    arg.key = key;
    arg.kind = LocArgKind::Float64;
    arg.doubleValue = value;
    return arg;
}

const char* PluralCategoryName(PluralCategory category) noexcept {
    switch (category) {
        case PluralCategory::Zero: return "zero";
        case PluralCategory::One: return "one";
        case PluralCategory::Two: return "two";
        case PluralCategory::Few: return "few";
        case PluralCategory::Many: return "many";
        case PluralCategory::Other: return "other";
    }
    return "other";
}

bool ParsePluralCategory(StringView name, PluralCategory& outCategory) noexcept {
    if (name == StringView("zero")) {
        outCategory = PluralCategory::Zero;
    } else if (name == StringView("one")) {
        outCategory = PluralCategory::One;
    } else if (name == StringView("two")) {
        outCategory = PluralCategory::Two;
    } else if (name == StringView("few")) {
        outCategory = PluralCategory::Few;
    } else if (name == StringView("many")) {
        outCategory = PluralCategory::Many;
    } else if (name == StringView("other")) {
        outCategory = PluralCategory::Other;
    } else {
        return false;
    }
    return true;
}

PluralCategory SelectPluralCategory(StringView language, int64_t count, bool ordinal) noexcept {
    PluralOperands ops{};
    ops.integer = count < 0 ? (static_cast<uint64_t>(-(count + 1)) + 1u) : static_cast<uint64_t>(count);
    ops.fracDigits = 0;
    ops.fracValue = 0;
    ops.valid = true;
    return SelectPluralOperands(language, ops, ordinal);
}

PluralCategory SelectPluralCategoryDecimal(StringView language, double value, bool ordinal) noexcept {
    return SelectPluralOperands(language, ExtractDecimalOperands(value), ordinal);
}

Result<CompiledMessage> CompiledMessage::Compile(AllocatorContext allocator, StringView pattern,
                                                 const ArgSchema* schema) noexcept {
    if (!allocator.IsValid()) {
        return MsgError(ErrorCode::InvalidState, "allocator unavailable", 0);
    }
    if (pattern.ContainsEmbeddedNul() || !ValidateUtf8(pattern.Data(), pattern.Size()).IsValid()) {
        return MsgError(ErrorCode::InvalidEncoding, "invalid pattern encoding", 0);
    }
    if (pattern.Size() > kMaxOwnedBytes) {
        return MsgError(ErrorCode::SizeOverflow, "pattern too long", static_cast<uint32_t>(pattern.Size()));
    }
    CompiledMessage message(allocator);
    MessageCompiler compiler(message, pattern, schema);
    auto status = compiler.Run();
    if (!status) {
        return status.GetError();
    }
    message.m_compiled = true;
    return Result<CompiledMessage>::Success(std::move(message));
}

Result<String> CompiledMessage::Format(const LocaleId& locale, Span<const LocArg> args,
                                       AllocatorContext outputAllocator) const noexcept {
    return FormatLanguage(locale.language.View(), args, outputAllocator);
}

Result<String> CompiledMessage::FormatLanguage(StringView language, Span<const LocArg> args,
                                               AllocatorContext outputAllocator) const noexcept {
    if (!m_compiled) {
        return MsgError(ErrorCode::InvalidState, "message not compiled", 0);
    }
    if (!outputAllocator.IsValid()) {
        return MsgError(ErrorCode::InvalidState, "output allocator unavailable", 0);
    }
    String out(outputAllocator);

    struct Formatter {
        const CompiledMessage& message;
        Span<const LocArg> args;
        StringView language;

        Result<void> FormatList(uint32_t firstNode, String& output, bool hasPlural,
                                const NumericValue& pluralValue) const noexcept {
            uint32_t nodeIndex = firstNode;
            while (nodeIndex != UINT32_MAX) {
                if (nodeIndex >= message.m_nodeCount) {
                    return MsgError(ErrorCode::InvalidState, "corrupt compiled message", 0);
                }
                const Node& node = message.m_nodes[nodeIndex];
                if (node.textLength != 0 &&
                    (message.m_ownedText.Data() == nullptr || node.textStart > message.m_ownedText.Size() ||
                     node.textLength > message.m_ownedText.Size() - node.textStart)) {
                    return MsgError(ErrorCode::InvalidState, "corrupt compiled message", node.sourcePos);
                }
                const StringView nameView(node.textLength != 0
                                              ? StringView(message.m_ownedText.Data() + node.textStart, node.textLength)
                                              : StringView());
                switch (node.kind) {
                    case NodeKind::Literal:
                        if (!AppendOwnedSlice(output, message.m_ownedText, node.textStart, node.textLength)) {
                            return MsgError(ErrorCode::OutOfMemory, "format output allocation", node.sourcePos);
                        }
                        break;
                    case NodeKind::Argument: {
                        const LocArg* arg = FindArg(args, nameView);
                        if (arg == nullptr) {
                            return MsgError(ErrorCode::InvalidArgument, "missing required argument", node.sourcePos);
                        }
                        if (arg->kind == LocArgKind::String) {
                            if (!AppendEscapedMarkup(output, arg->text)) {
                                return MsgError(ErrorCode::OutOfMemory, "format output allocation", node.sourcePos);
                            }
                        } else {
                            NumericValue value{};
                            value.kind = arg->kind;
                            value.intValue = arg->intValue;
                            value.doubleValue = arg->doubleValue;
                            if (!AppendNumeric(output, value)) {
                                return MsgError(ErrorCode::OutOfMemory, "format output allocation", node.sourcePos);
                            }
                        }
                        break;
                    }
                    case NodeKind::NumberArg: {
                        const LocArg* arg = FindArg(args, nameView);
                        if (arg == nullptr) {
                            return MsgError(ErrorCode::InvalidArgument, "missing required argument", node.sourcePos);
                        }
                        if (arg->kind == LocArgKind::String) {
                            return MsgError(ErrorCode::InvalidArgument, "number argument requires numeric value",
                                            node.sourcePos);
                        }
                        NumericValue value{};
                        value.kind = arg->kind;
                        value.intValue = arg->intValue;
                        value.doubleValue = arg->doubleValue;
                        if (!AppendNumeric(output, value)) {
                            return MsgError(ErrorCode::OutOfMemory, "format output allocation", node.sourcePos);
                        }
                        break;
                    }
                    case NodeKind::PluralHash:
                        if (!hasPlural) {
                            return MsgError(ErrorCode::InvalidState, "plural # outside plural", node.sourcePos);
                        }
                        if (!AppendNumeric(output, pluralValue)) {
                            return MsgError(ErrorCode::OutOfMemory, "format output allocation", node.sourcePos);
                        }
                        break;
                    case NodeKind::Plural:
                    case NodeKind::SelectOrdinal: {
                        const LocArg* arg = FindArg(args, nameView);
                        if (arg == nullptr) {
                            return MsgError(ErrorCode::InvalidArgument, "missing required argument", node.sourcePos);
                        }
                        if (arg->kind == LocArgKind::String) {
                            return MsgError(ErrorCode::InvalidArgument, "plural selector requires number",
                                            node.sourcePos);
                        }
                        NumericValue value{};
                        value.kind = arg->kind;
                        value.intValue = arg->intValue;
                        value.doubleValue = arg->doubleValue;
                        const bool isOrdinal = node.kind == NodeKind::SelectOrdinal;
                        const PluralCategory category =
                            value.kind == LocArgKind::Int64
                                ? SelectPluralCategory(language, value.intValue, isOrdinal)
                                : SelectPluralCategoryDecimal(language, value.doubleValue, isOrdinal);
                        const StringView categoryName(PluralCategoryName(category));
                        const Branch* exactMatch = nullptr;
                        const Branch* selected = nullptr;
                        const Branch* other = nullptr;
                        if (node.branchCount > node.branchIndices.Size()) {
                            return MsgError(ErrorCode::InvalidState, "corrupt compiled message", node.sourcePos);
                        }
                        for (uint32_t i = 0; i < node.branchCount; ++i) {
                            const uint32_t branchIndex = node.branchIndices[i];
                            if (branchIndex >= message.m_branchCount) {
                                return MsgError(ErrorCode::InvalidState, "corrupt compiled message", node.sourcePos);
                            }
                            const Branch& branch = message.m_branches[branchIndex];
                            if (branch.matchKind == BranchMatchKind::ExactInt) {
                                if (value.kind == LocArgKind::Int64) {
                                    if (value.intValue == branch.exactInt) {
                                        exactMatch = &branch;
                                    }
                                } else if (MatchesInteger(value.doubleValue, branch.exactInt)) {
                                    exactMatch = &branch;
                                }
                            } else if (branch.matchKind == BranchMatchKind::ExactDecimal) {
                                if (value.kind == LocArgKind::Float64 && value.doubleValue == branch.exactDouble) {
                                    exactMatch = &branch;
                                }
                            } else {
                                if (SliceEquals(message.m_ownedText, branch.keyStart, branch.keyLength,
                                                StringView("other"))) {
                                    other = &branch;
                                }
                                if (SliceEquals(message.m_ownedText, branch.keyStart, branch.keyLength,
                                                categoryName)) {
                                    selected = &branch;
                                }
                            }
                        }
                        if (exactMatch != nullptr) {
                            selected = exactMatch;
                        } else if (selected == nullptr) {
                            selected = other;
                        }
                        if (selected == nullptr) {
                            return MsgError(ErrorCode::InvalidState, "missing other branch", node.sourcePos);
                        }
                        auto status = FormatList(selected->firstNode, output, true, value);
                        if (!status) {
                            return status;
                        }
                        break;
                    }
                    case NodeKind::Select: {
                        const LocArg* arg = FindArg(args, nameView);
                        if (arg == nullptr) {
                            return MsgError(ErrorCode::InvalidArgument, "missing required argument", node.sourcePos);
                        }
                        if (arg->kind != LocArgKind::String) {
                            return MsgError(ErrorCode::InvalidArgument, "select selector requires string",
                                            node.sourcePos);
                        }
                        const Branch* selected = nullptr;
                        const Branch* other = nullptr;
                        if (node.branchCount > node.branchIndices.Size()) {
                            return MsgError(ErrorCode::InvalidState, "corrupt compiled message", node.sourcePos);
                        }
                        for (uint32_t i = 0; i < node.branchCount; ++i) {
                            const uint32_t branchIndex = node.branchIndices[i];
                            if (branchIndex >= message.m_branchCount) {
                                return MsgError(ErrorCode::InvalidState, "corrupt compiled message", node.sourcePos);
                            }
                            const Branch& branch = message.m_branches[branchIndex];
                            if (SliceEquals(message.m_ownedText, branch.keyStart, branch.keyLength,
                                            StringView("other"))) {
                                other = &branch;
                            }
                            if (SliceEquals(message.m_ownedText, branch.keyStart, branch.keyLength, arg->text)) {
                                selected = &branch;
                            }
                        }
                        if (selected == nullptr) {
                            selected = other;
                        }
                        if (selected == nullptr) {
                            return MsgError(ErrorCode::InvalidState, "missing other branch", node.sourcePos);
                        }
                        auto status = FormatList(selected->firstNode, output, hasPlural, pluralValue);
                        if (!status) {
                            return status;
                        }
                        break;
                    }
                }
                nodeIndex = node.nextSibling;
            }
            return Result<void>::Success();
        }
    };

    Formatter formatter{*this, args, language};
    NumericValue noPlural{};
    auto status = formatter.FormatList(m_rootFirst, out, false, noPlural);
    if (!status) {
        return status.GetError();
    }
    return Result<String>::Success(std::move(out));
}

} // namespace nova::i18n
