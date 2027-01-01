#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <hostfxr.h>
#include <nova/language.h>

// This test executable exports the two symbols resolved by the Windows GameHost.
// It only borrows input and sprite buffers during the synchronous frame call.
namespace {
constexpr uint32_t kProtocol = 0x4e470002;
constexpr uint32_t kInputWords = 9 + 4 * 64;
constexpr uint32_t kOutputWords = 3 + 10 * 128;

struct Exchange {
    const NovaLangScope& owner;
    const uint32_t* input;
    uint32_t* output;
    uint32_t* calls;
};
thread_local Exchange* current = nullptr;

bool Matches(const NovaLangScope* scope) {
    return current && scope && scope->id == current->owner.id && scope->generation == current->owner.generation &&
           scope->registration == current->owner.registration && scope->frameId == current->owner.frameId;
}

uint32_t NOVA_LANG_CALL Batch(const NovaLangScope*, const NovaLangBatch*, NovaLangResult*) {
    return NOVA_LANG_UNSUPPORTED;
}
uint32_t NOVA_LANG_CALL Text(const NovaLangScope*, const NovaLangText*, NovaLangTextResult*) {
    return NOVA_LANG_UNSUPPORTED;
}
uint32_t NOVA_LANG_CALL Begin(const NovaLangScope*, NovaLangRequest*) {
    return NOVA_LANG_UNSUPPORTED;
}
uint32_t NOVA_LANG_CALL Cancel(const NovaLangRequest*) {
    return NOVA_LANG_UNSUPPORTED;
}
uint32_t NOVA_LANG_CALL Post(const NovaLangRequest*, uint64_t) {
    return NOVA_LANG_UNSUPPORTED;
}
uint32_t NOVA_LANG_CALL Stop(const NovaLangScope*) {
    return NOVA_LANG_UNSUPPORTED;
}
constexpr NovaLangApi kApi = {NOVA_LANG_VERSION, sizeof(NovaLangApi), Batch, Text, Begin, Cancel, Post, Stop};
} // namespace

#define PORT_EXPORT extern "C" __declspec(dllexport) uint32_t NOVA_LANG_CALL

PORT_EXPORT PortBind(const uint32_t* words, uint32_t count, const NovaLangApi** out, uint32_t* index) {
    if (!words || !out || !index || count != NOVA_LANG_WORD_COUNT) {
        return NOVA_LANG_INVALID;
    }
    *out = nullptr;
    uint32_t layout[NOVA_LANG_WORD_COUNT]{};
    NovaLangLayout(layout, count);
    for (uint32_t i = 0; i < count; ++i) {
        if (layout[i] != words[i]) {
            *index = i;
            return NOVA_LANG_INCOMPATIBLE;
        }
    }
    *index = UINT32_MAX;
    *out = &kApi;
    return NOVA_LANG_OK;
}

PORT_EXPORT NovaGameInput(const NovaLangScope* scope, uint32_t* words, uint32_t count) {
    if (!Matches(scope) || !words || count != kInputWords || words[0] != kProtocol || ++current->calls[0] != 1) {
        return NOVA_LANG_INVALID;
    }
    for (uint32_t i = 0; i < count; ++i) {
        words[i] = current->input[i];
    }
    return NOVA_LANG_OK;
}

PORT_EXPORT NovaGameDraw(const NovaLangScope* scope, const uint32_t* words, uint32_t count) {
    if (!Matches(scope) || !words || count < 3 || count > kOutputWords || words[0] != kProtocol ||
        words[2] > 128 || count != 3 + 10 * words[2] || current->calls[0] != 1 || ++current->calls[1] != 1) {
        return NOVA_LANG_INVALID;
    }
    for (uint32_t i = 0; i < count; ++i) {
        current->output[i] = words[i];
    }
    return NOVA_LANG_OK;
}

PORT_EXPORT PortFrame(NovaLangFrameFn frame, const NovaLangScope* scope, uint64_t now, uint64_t elapsed,
                      const uint32_t* input, uint32_t* output, uint32_t* calls) {
    if (current || !frame || !scope || !input || !output || !calls) {
        return NOVA_LANG_INVALID;
    }
    Exchange exchange{*scope, input, output, calls};
    current = &exchange;
    const uint32_t status = frame(scope, now, elapsed);
    current = nullptr;
    return status;
}

int wmain(int argc, wchar_t** argv) {
    // Explicit hostfxr path, .NET root and application DLL, all from run.py.
    if (argc != 4) {
        return 2;
    }
    constexpr DWORD kSearch = LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32;
    const HMODULE fxr = LoadLibraryExW(argv[1], nullptr, kSearch);
    if (!fxr) {
        return 3;
    }
    const FARPROC symbol = GetProcAddress(fxr, "hostfxr_main_startupinfo");
    if (!symbol) {
        return 4;
    }
    hostfxr_main_startupinfo_fn start = nullptr;
    static_assert(sizeof(start) == sizeof(symbol));
    CopyMemory(&start, &symbol, sizeof(start));
    const wchar_t* args[] = {argv[0]};
    return start(1, args, argv[0], argv[2], argv[3]);
}
