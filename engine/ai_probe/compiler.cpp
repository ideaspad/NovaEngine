#include "detail.hpp"
#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
#include <stdio.h>

namespace nova::probe::detail {
using namespace script;
namespace {
// Closed grammar for the local score bundle. Parse whole tokens and reject
// unconsumed text before passing even an isolated candidate to a VM.
struct Parser {
    StringView src;
    size_t pos = 0;
    static bool Word(char c) {
        return c == '_' || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9');
    }
    void Space() {
        while (pos < src.Size() && strchr(" \t\r\n", src[pos])) {
            ++pos;
        }
    }
    bool Take(StringView s) {
        Space();
        if (!StringView(src.Data() + pos, src.Size() - pos).StartsWith(s)) {
            return false;
        }
        size_t end = pos + s.Size();
        if (Word(s[s.Size() - 1]) && end < src.Size() && Word(src[end])) {
            return false;
        }
        pos = end;
        return true;
    }
    bool Number(int& result, int max) {
        Space();
        size_t first = pos;
        int value = 0;
        while (pos < src.Size() && src[pos] >= '0' && src[pos] <= '9') {
            value = value * 10 + src[pos] - '0';
            if (value > max || (pos > first && src[first] == '0')) {
                return false;
            }
            ++pos;
        }
        result = value;
        return pos > first;
    }
    bool End() {
        Space();
        return pos == src.Size();
    }
    bool LineBreak() {
        size_t first = pos;
        Space();
        return pos > first && memchr(src.Data() + first, '\n', pos - first);
    }
    bool Script(int& factor) {
        const char* prefix[] = {"options", "gen2", "require", "nova_host", "[", "export",     "]", "def",  "hit", "(",
                                "var",     "host", ":",       "HostState", ";", "delta",      ":", "int",  ")",   ":",
                                "int",     "{",    "let",     "score",     "=", "read_field", "(", "host", ",",   "7",
                                ")",       "+",    "delta",   "*"};
        for (auto token : prefix) {
            bool directive = StringView(token) == "gen2" || StringView(token) == "nova_host";
            if (!Take(token) || (directive && !LineBreak())) {
                return false;
            }
        }
        if (!Number(factor, 999) || !LineBreak()) {
            return false;
        }
        const char* tail[] = {"write_field", "(", "host", ",", "7", ",", "score", ")", "return", "score", "}"};
        for (auto token : tail) {
            if (!Take(token) || (StringView(token) == ")" && !LineBreak())) {
                return false;
            }
        }
        return End();
    }
    bool Ui(Patch& patch) {
        if (!Take("<rml><body><span id=\"score\">")) {
            return false;
        }
        if (Take("{{score}}")) {
            patch.bindScore = true;
        } else if (Take("0")) {
            patch.bindScore = false;
        } else {
            return false;
        }
        return Take("</span><button id=\"hit\">Hit</button></body></rml>") && End();
    }
    void Location(Diagnostic& d) {
        for (size_t i = 0; i < pos; ++i) {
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
        int field = state.Index(7);
        if (field < 0 || host.owner.world != world || !host.Resolve()) {
            return script::Fail(ErrorCode::InvalidHandle, "score owner");
        }
        int64_t value = int64_t(delta) * factor + state.fields[field].value;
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
void Digest(uint64_t& digest, StringView bytes) {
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
    if (!files.Size() || files.Size() > kMaxFiles) {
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
        } else if (memchr(source.Data(), 0, source.Size())) {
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
                    patch.source[source.Size()] = 0;
                    patch.script = true;
                    ok = true;
                } else {
                    parser.pos = 0;
                    d.line = diagnostic.error.position ? diagnostic.error.position : 1;
                    d.column = diagnostic.column ? diagnostic.column : 1;
                    if (*diagnostic.detail) {
                        snprintf(d.message, sizeof d.message, "%s", diagnostic.detail);
                    }
                }
            }
        } else if (path == "res://patch/hud.rml") {
            ok = parser.Ui(patch);
            reason = "expected score span and hit button";
            code = ErrorCode::CompileFailed;
        } else if (path == "res://patch/hud.rcss") {
            ok = parser.Take("#hit") && parser.Take("{") && parser.Take("left") && parser.Take(":") &&
                 parser.Number(patch.left, 999) && parser.Take("px") && parser.Take(";") && parser.Take("}") &&
                 parser.End();
            reason = "expected #hit left in pixels";
            code = ErrorCode::CompileFailed;
        } else if (path == "res://patch/game.json") {
            ok = parser.Take("{") && parser.Take("\"delta\"") && parser.Take(":") && parser.Number(patch.delta, 100) &&
                 parser.Take("}") && parser.End();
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
        size_t n = path.Size() < sizeof(d.file) - 1 ? path.Size() : sizeof(d.file) - 1;
        if (n) {
            memcpy(d.file, path.Data(), n);
        }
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
