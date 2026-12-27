#include <nova/coreclr.hpp>

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <atomic>
#include <string.h>
#include <wchar.h>

namespace nova::coreclr {
namespace {

// Native hosting state survives hostfxr_close. Unloading the DLL after loading
// CoreCLR loses that state, including on a subsequent assembly lookup failure.
// One image owns one process-lifetime reference, never one per game session.
constexpr size_t kPathCapacity = 32768;
constinit HMODULE resident = nullptr;
constinit wchar_t residentPath[kPathCapacity]{};
constinit std::atomic<DWORD> loadingThread{0};

class LoadGuard {
public:
    LoadGuard() noexcept {
        const DWORD current = GetCurrentThreadId();
        DWORD owner = 0;
        if (!loadingThread.compare_exchange_strong(owner, current, std::memory_order_acquire)) {
            m_status = owner == current ? NOVA_LANG_REENTRANT : NOVA_LANG_CONFLICT;
        }
    }

    LoadGuard(const LoadGuard&) = delete;
    LoadGuard& operator=(const LoadGuard&) = delete;

    ~LoadGuard() {
        if (m_status == NOVA_LANG_OK) {
            loadingThread.store(0, std::memory_order_release);
        }
    }

    uint32_t Status() const noexcept { return m_status; }

private:
    uint32_t m_status = NOVA_LANG_OK;
};

bool Absolute(const wchar_t* path) noexcept {
    if (!path || !path[0]) {
        return false;
    }
    if (path[0] == L'\\' && path[1] == L'\\') {
        return path[2] != 0;
    }
    const bool drive = (path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z');
    return drive && path[1] == L':' && (path[2] == L'/' || path[2] == L'\\');
}

template <typename Function>
bool Resolve(HMODULE library, const char* name, Function& target) noexcept {
    const FARPROC address = GetProcAddress(library, name);
    if (!address) {
        return false;
    }
    static_assert(sizeof(target) == sizeof(address));
    memcpy(&target, &address, sizeof(target));
    return true;
}

Result Bind(NovaLangEntryFn entry, NovaLangGame& out) noexcept {
    // Verify native headers against the linked image independently of the
    // managed handshake. Never dereference pointers supplied by an invalid table.
    uint32_t words[NOVA_LANG_WORD_COUNT]{};
    const uint32_t count = NovaLangLayout(words, NOVA_LANG_WORD_COUNT);
    const NovaLangApi* api = nullptr;
    uint32_t badWord = UINT32_MAX;
    const uint32_t bound = NovaLangBind(words, count, &api, &badWord);
    if (bound != NOVA_LANG_OK || !api) {
        return {NOVA_LANG_INCOMPATIBLE, Stage::Bind, static_cast<int32_t>(badWord)};
    }
    NovaLangGame candidate{};
    const uint32_t status = entry(&NovaLangBind, &candidate);
    if (status != NOVA_LANG_OK) {
        return {status == NOVA_LANG_PENDING ? NOVA_LANG_INVALID : status, Stage::Bind};
    }
    if (candidate.version != NOVA_LANG_VERSION || candidate.bytes != sizeof(NovaLangGame) ||
        candidate.api != api || !candidate.start || !candidate.frame || !candidate.stop ||
        !candidate.deliver || !candidate.settle) {
        return {NOVA_LANG_INCOMPATIBLE, Stage::Table};
    }
    out = candidate;
    return {};
}

Result LoadEntry(HMODULE library, const Config& config, NovaLangGame& out) noexcept {
    hostfxr_initialize_for_runtime_config_fn initialize = nullptr;
    hostfxr_get_runtime_delegate_fn getDelegate = nullptr;
    hostfxr_close_fn closeContext = nullptr;
    if (!Resolve(library, "hostfxr_initialize_for_runtime_config", initialize) ||
        !Resolve(library, "hostfxr_get_runtime_delegate", getDelegate) ||
        !Resolve(library, "hostfxr_close", closeContext)) {
        return {NOVA_LANG_UNAVAILABLE, Stage::Exports, static_cast<int32_t>(GetLastError())};
    }

    hostfxr_handle context = nullptr;
    const int32_t initialized = initialize(config.runtimeConfigPath, nullptr, &context);
    // 0 = initialized, 1 = already initialized and compatible. A different
    // runtime property set (2) must not silently reuse the process environment.
    if ((initialized != 0 && initialized != 1) || !context) {
        if (context) {
            closeContext(context);
        }
        return {NOVA_LANG_UNAVAILABLE, Stage::Initialize, initialized};
    }
    void* loader = nullptr;
    const int32_t acquired = getDelegate(context, hdt_load_assembly_and_get_function_pointer, &loader);
    // Even a failed delegate request can have started the runtime. Retain
    // the matching host before any further operation can return an error.
    if (!resident && (acquired == 0 || GetModuleHandleW(L"coreclr.dll"))) {
        resident = library;
    }
    const int32_t closed = closeContext(context);
    if (acquired != 0 || !loader || !GetModuleHandleW(L"coreclr.dll")) {
        return {NOVA_LANG_UNAVAILABLE, Stage::Delegate, acquired};
    }
    if (closed != 0) {
        return {NOVA_LANG_FAILED, Stage::Close, closed};
    }
    const auto load = reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loader);
    void* entry = nullptr;
    const int32_t loaded = load(config.assemblyPath, config.typeName, config.methodName,
                                UNMANAGEDCALLERSONLY_METHOD, nullptr, &entry);
    if (loaded != 0 || !entry) {
        return {NOVA_LANG_UNAVAILABLE, Stage::Lookup, loaded};
    }
    return Bind(reinterpret_cast<NovaLangEntryFn>(entry), out);
}

} // namespace

Result Load(const Config& config, NovaLangGame& out) noexcept {
    const LoadGuard guard;
    if (guard.Status() != NOVA_LANG_OK) {
        return {guard.Status(), Stage::Config};
    }
    if (out.version || out.bytes || out.api || out.start || out.frame || out.stop || out.deliver || out.settle) {
        return {NOVA_LANG_CONFLICT, Stage::Config};
    }
    if (!Absolute(config.hostfxrPath) || !Absolute(config.runtimeConfigPath) || !Absolute(config.assemblyPath) ||
        !config.typeName || !*config.typeName || !config.methodName || !*config.methodName || !config.buildId) {
        return {NOVA_LANG_INVALID, Stage::Config};
    }
    if (strcmp(config.buildId, NOVA_LANG_BUILD_ID) != 0) {
        return {NOVA_LANG_INCOMPATIBLE, Stage::Config};
    }
    if (resident) {
        if (wcscmp(residentPath, config.hostfxrPath) != 0) {
            return {NOVA_LANG_INCOMPATIBLE, Stage::Library};
        }
        // Check every runtime config through the same host, including retries.
        return LoadEntry(resident, config, out);
    }
    const size_t length = wcsnlen(config.hostfxrPath, kPathCapacity);
    if (length == kPathCapacity) {
        return {NOVA_LANG_INVALID, Stage::Config};
    }
    memcpy(residentPath, config.hostfxrPath, (length + 1) * sizeof(wchar_t));
    const HMODULE library = LoadLibraryExW(config.hostfxrPath, nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
        return {NOVA_LANG_UNAVAILABLE, Stage::Library, static_cast<int32_t>(GetLastError())};
    }
    const Result result = LoadEntry(library, config, out);
    if (!resident) {
        FreeLibrary(library);
    }
    return result;
}

} // namespace nova::coreclr
