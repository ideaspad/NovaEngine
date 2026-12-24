#include "detail.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <stdio.h>
#include <string.h>

namespace nova::probe::detail {
using namespace script;
namespace {
// Closed grammar for the local score bundle. Parse whole tokens and reject
// unconsumed text before passing even an isolated candidate to a VM.
struct Parser {
    StringView src;
    size_t pos = 0;
    static bool Word(char c) noexcept {
        return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }
    static bool IsSpace(char c) noexcept {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    }
    void Space() noexcept {
        if (src.Data() == nullptr) {
            return;
        }
        while (pos < src.Size() && IsSpace(src[pos])) {
            ++pos;
        }
    }
    bool Take(StringView s) noexcept {
        if (s.Size() == 0 || s.Data() == nullptr || (src.Size() > 0 && src.Data() == nullptr)) {
            return false;
        }
        Space();
        if (pos > src.Size() || src.Size() - pos < s.Size()) {
            return false;
        }
        if (!StringView(src.Data() + pos, src.Size() - pos).StartsWith(s)) {
            return false;
        }
        const size_t end = pos + s.Size();
        if (Word(s[s.Size() - 1]) && end < src.Size() && Word(src[end])) {
            return false;
        }
        pos = end;
        return true;
    }
    bool Number(int& result, int max) noexcept {
        if (max < 0 || (src.Size() > 0 && src.Data() == nullptr)) {
            return false;
        }
        Space();
        const size_t first = pos;
        int64_t value = 0;
        while (pos < src.Size() && src[pos] >= '0' && src[pos] <= '9') {
            value = value * 10 + static_cast<int64_t>(src[pos] - '0');
            if (value > static_cast<int64_t>(max) || (pos > first && src[first] == '0')) {
                return false;
            }
            ++pos;
        }
        if (pos == first) {
            return false;
        }
        result = static_cast<int>(value);
        return true;
    }
    bool End() noexcept {
        Space();
        return pos == src.Size();
    }
    bool LineBreak() noexcept {
        const size_t first = pos;
        Space();
        return pos > first && src.Data() != nullptr && memchr(src.Data() + first, '\n', pos - first) != nullptr;
    }
    bool Script(int& factor) noexcept {
        const char* prefix[] = {"options", "gen2", "require", "nova_host", "[", "export",     "]", "def",  "hit", "(",
                                "var",     "host", ":",       "HostState", ";", "delta",      ":", "int",  ")",   ":",
                                "int",     "{",    "let",     "score",     "=", "read_field", "(", "host", ",",   "7",
                                ")",       "+",    "delta",   "*"};
        for (auto token : prefix) {
            const bool directive = StringView(token) == "gen2" || StringView(token) == "nova_host";
            if (!Take(token) || (directive && !LineBreak())) {
                return false;
            }
        }
        int parsedFactor = 0;
        if (!Number(parsedFactor, 999) || !LineBreak()) {
            return false;
        }
        const char* tail[] = {"write_field", "(", "host", ",", "7", ",", "score", ")", "return", "score", "}"};
        for (auto token : tail) {
            if (!Take(token) || (StringView(token) == ")" && !LineBreak())) {
                return false;
            }
        }
        if (!End()) {
            return false;
        }
        factor = parsedFactor;
        return true;
    }
    bool Ui(bool& outBindScore) noexcept {
        if (!Take("<rml><body><span id=\"score\">")) {
            return false;
        }
        bool bindScore = false;
        if (Take("{{score}}")) {
            bindScore = true;
        } else if (Take("0")) {
            bindScore = false;
        } else {
            return false;
        }
        if (!Take("</span><button id=\"hit\">Hit</button></body></rml>") || !End()) {
            return false;
        }
        outBindScore = bindScore;
        return true;
    }
    void Location(Diagnostic& d) const noexcept {
        if (src.Data() == nullptr) {
            return;
        }
        const size_t limit = pos < src.Size() ? pos : src.Size();
        for (size_t i = 0; i < limit; ++i) {
            if (src[i] == '\n') {
                ++d.line;
                d.column = 1;
            } else {
                ++d.column;
            }
        }
    }
};
struct RuleContext final : ScriptContext {
    int factor;
    RuleContext(const ScriptAsset& a, uint64_t version, WorldKey key, int n)
        : ScriptContext(a, version, key), factor(n) {}
    Result<int32_t> Invoke(HostState host, ScriptStateBlock& state, int32_t delta,
                           ScriptDiagnostic&) noexcept override {
        const int field = state.Index(7);
        if (field < 0 || field >= static_cast<int>(script::kFields) || host.owner.world != world || !host.Resolve()) {
            return script::Fail(ErrorCode::InvalidHandle, "score owner");
        }
        const int64_t value = int64_t(delta) * factor + state.fields[field].value;
        if (value > INT32_MAX || value < INT32_MIN) {
            return script::Fail(ErrorCode::Overflow, "score");
        }
        return state.fields[field].value = int32_t(value);
    }
};
struct RuleLanguage final : IScriptLanguage {
    uint32_t Id() const noexcept override {
        return 1;
    }
    StringView Name() const noexcept override {
        return "score-gen2";
    }
    bool SupportsMigration() const noexcept override {
        return true;
    }
    Result<ScriptContext*> Prepare(const ScriptAsset& a, uint64_t version, WorldKey key,
                                   ScriptDiagnostic&) noexcept override {
        if (a.source.Data() == nullptr || a.source.Size() == 0 || a.source.Size() > kMaxBytes ||
            memchr(a.source.Data(), 0, a.source.Size()) != nullptr) {
            return script::Fail(ErrorCode::InvalidEncoding, "invalid score rule source");
        }
        int factor = 0;
        if (!Parser{a.source}.Script(factor)) {
            return script::Fail(ErrorCode::CompileFailed, "expected int score rule");
        }
        ScriptContext* ctx = new (std::nothrow) RuleContext(a, version, key, factor);
        if (!ctx) {
            return script::Fail(ErrorCode::OutOfMemory, "score rule");
        }
        return ctx;
    }
};
void Digest(uint64_t& digest, StringView bytes) noexcept {
    if (bytes.Data() == nullptr) {
        return;
    }
    for (size_t i = 0; i < bytes.Size(); ++i) {
        digest = (digest ^ uint8_t(bytes[i])) * 1099511628211ull;
    }
    digest *= 1099511628211ull;
}
} // namespace

IScriptLanguage& Rules() {
    static RuleLanguage rules;
    return rules;
}
ScriptAsset Asset(IScriptLanguage& lang, StringView source) {
    return {41, lang.Id(), "res://patch/game.das", source, {12, 1, {{7, 0, Observe | Save}}}};
}

CompileCheckReport Validate(Span<const FileUpdate> files, Patch& patch, IScriptLanguage& lang, WorldKey key) {
    CompileCheckReport report;
    if (files.Data() == nullptr || !files.Size() || files.Size() > kMaxFiles) {
        report.diagnostics[0] = {"<batch>", 1, 1, ErrorCode::QuotaExceeded, "expected 1..4 patch files"};
        report.count = 1;
        return report;
    }
    for (size_t i = 0; i < files.Size(); ++i) {
        auto [path, source] = files[i];
        Diagnostic& d = report.diagnostics[report.count];
        Parser parser{source};
        const char* reason = "path outside patch allowlist";
        ErrorCode code = ErrorCode::InvalidArgument;
        bool ok = false, dup = false;
        for (size_t j = 0; j < i; ++j) {
            dup |= files[j].virtualPath == path;
        }
        if (dup) {
            reason = "duplicate path";
            code = ErrorCode::DuplicateKey;
        } else if (!source.Size() || source.Size() > kMaxBytes) {
            reason = "expected 1..4096 bytes";
            code = ErrorCode::QuotaExceeded;
        } else if (source.Data() == nullptr) {
            reason = "null source buffer";
            code = ErrorCode::InvalidArgument;
        } else if (memchr(source.Data(), 0, source.Size()) != nullptr) {
            reason = "embedded NUL";
            code = ErrorCode::InvalidEncoding;
        } else if (path == "res://patch/game.das") {
            int factor = 0;
            code = ErrorCode::CompileFailed;
            reason = "expected gen2 hit rule with int multiplier in [0,999]";
            if (parser.Script(factor)) {
                ScriptDiagnostic diagnostic{};
                auto compiled = lang.Prepare(Asset(lang, source), 1, key, diagnostic);
                if (compiled) {
                    delete compiled.Value();
                    memcpy(patch.source, source.Data(), source.Size());
                    patch.source[source.Size()] = '\0';
                    patch.script = true;
                    ok = true;
                } else {
                    parser.pos = 0;
                    d.line = diagnostic.error.position ? diagnostic.error.position : 1;
                    d.column = diagnostic.column ? diagnostic.column : 1;
                    diagnostic.detail[sizeof(diagnostic.detail) - 1] = '\0';
                    if (diagnostic.detail[0] != '\0') {
                        snprintf(d.message, sizeof d.message, "%s", diagnostic.detail);
                    }
                }
            }
        } else if (path == "res://patch/hud.rml") {
            bool bindScore = patch.bindScore;
            ok = parser.Ui(bindScore);
            if (ok) {
                patch.bindScore = bindScore;
            }
            reason = "expected score span and hit button";
            code = ErrorCode::CompileFailed;
        } else if (path == "res://patch/hud.rcss") {
            int left = patch.left;
            ok = parser.Take("#hit") && parser.Take("{") && parser.Take("left") && parser.Take(":") &&
                 parser.Number(left, 999) && parser.Take("px") && parser.Take(";") && parser.Take("}") &&
                 parser.End();
            if (ok) {
                patch.left = left;
            }
            reason = "expected #hit left in pixels";
            code = ErrorCode::CompileFailed;
        } else if (path == "res://patch/game.json") {
            int delta = patch.delta;
            ok = parser.Take("{") && parser.Take("\"delta\"") && parser.Take(":") && parser.Number(delta, 100) &&
                 parser.Take("}") && parser.End();
            if (ok) {
                patch.delta = delta;
            }
            reason = "expected delta integer in [0,100]";
            code = ErrorCode::CompileFailed;
        }
        if (ok) {
            Digest(patch.digest, path);
            Digest(patch.digest, source);
            continue;
        }
        parser.Location(d);
        d.code = code;
        const size_t n = (path.Data() != nullptr)
                             ? (path.Size() < sizeof(d.file) - 1 ? path.Size() : sizeof(d.file) - 1)
                             : 0u;
        if (n > 0) {
            memcpy(d.file, path.Data(), n);
        }
        d.file[n] = '\0';
        if (!*d.message) {
            snprintf(d.message, sizeof d.message, "%s", reason);
        }
        ++report.count;
    }
    report.ok = report.count == 0;
    return report;
}
} // namespace nova::probe::detail
#endif // !NOVA_SHIPPING
