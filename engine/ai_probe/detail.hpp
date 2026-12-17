#pragma once
#include "ai_probe.hpp"
namespace nova::probe::detail {
inline Error Fail(ErrorCode code, StringView message) {
    return {code, "Probe", message};
}
constexpr char kDefault[] = R"(options gen2
require nova_host
[export]
def hit(var host : HostState; delta : int) : int {
    let score = read_field(host, 7) + delta * 1
    write_field(host, 7, score)
    return score
}
)";
struct Patch {
    uint64_t id = 0, digest = 0;
    bool script = false;
    int delta = 1, left = 2;
    bool bindScore = true;
    char source[kMaxBytes + 1]{};
};
script::ScriptAsset Asset(script::IScriptLanguage&, StringView);
script::IScriptLanguage& Rules();
CompileCheckReport Validate(Span<const FileUpdate>, Patch&, script::IScriptLanguage&, WorldKey);
Result<Array<uint8_t>> Png(AllocatorContext, const Pixels&);
} // namespace nova::probe::detail
