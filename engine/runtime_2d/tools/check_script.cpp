// Development-only Runtime2D compiler front end. No frame, inputs or game save.
#include "script_host_2d.hpp"

#include <stdio.h>

#if defined(_WIN32)
#include <fcntl.h>
#include <io.h>
#endif

namespace {

using namespace nova;
using namespace nova::runtime2d;

constexpr size_t kScriptLimit = 1024u * 1024u;
char g_source[kScriptLimit + 1u]{};

int Report(int code, StringView message) noexcept {
    printf("\nNOVA_SCRIPT_CHECK {\"ok\":%s,\"diagnostic\":\"", code == 0 ? "true" : "false");
    for (size_t i = 0u; i < message.Size(); ++i) {
        const unsigned char c = static_cast<unsigned char>(message.Data()[i]);
        if (c < 0x20u) {
            printf("\\u%04x", static_cast<unsigned int>(c));
        } else {
            if (c == '\\' || c == '"') {
                putchar('\\');
            }
            putchar(c);
        }
    }
    puts("\"}");
    return code;
}

} // namespace

int main() {
#if defined(_WIN32)
    if (_setmode(_fileno(stdin), _O_BINARY) == -1) {
        return Report(2, StringView("cannot read binary input"));
    }
#endif
    const size_t bytes = fread(g_source, 1u, sizeof(g_source), stdin);
    if (ferror(stdin) || bytes == 0u || bytes > kScriptLimit) {
        return Report(2, StringView("expected 1 to 1048576 source bytes"));
    }
    HeapAllocator heap;
    DasScriptHost2D host;
    if (host.Initialize(heap.Context()).IsErr()) {
        return Report(2, StringView("cannot initialize Runtime2D script host"));
    }
    // Use the runtime's actual policies, argument types, on_step and on_reset checks.
    const auto compiled = host.LoadSource(StringView("main.das"), StringView(g_source, bytes));
    return Report(compiled.IsOk() ? 0 : 1, host.LastDiagnostic());
}
