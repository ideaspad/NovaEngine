#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <coreclr_delegates.h>
#include <hostfxr.h>
#include <stdio.h>
#include <string.h>

namespace {
template <typename Function>
bool Resolve(HMODULE library, const char* name, Function& target) {
    const FARPROC address = GetProcAddress(library, name);
    if (address == nullptr) {
        fprintf(stderr, "Missing hostfxr export %s\n", name);
        return false;
    }
    // The typed signatures come directly from the matching .NET host pack.
    static_assert(sizeof(target) == sizeof(address));
    memcpy(&target, &address, sizeof(target));
    return true;
}

int Run(HMODULE library, const wchar_t* config, const wchar_t* assembly, const wchar_t* method) {
    hostfxr_initialize_for_runtime_config_fn initialize = nullptr;
    hostfxr_get_runtime_delegate_fn getDelegate = nullptr;
    hostfxr_close_fn closeContext = nullptr;
    if (!Resolve(library, "hostfxr_initialize_for_runtime_config", initialize) ||
        !Resolve(library, "hostfxr_get_runtime_delegate", getDelegate) ||
        !Resolve(library, "hostfxr_close", closeContext)) {
        return 2;
    }

    hostfxr_handle context = nullptr;
    const int32_t initialized = initialize(config, nullptr, &context);
    if (initialized < 0 || !context) {
        fprintf(stderr, "Invalid runtime config 0x%08x\n", static_cast<uint32_t>(initialized));
        if (context) {
            closeContext(context);
        }
        return 3;
    }

    void* loader = nullptr;
    const int32_t acquired = getDelegate(context, hdt_load_assembly_and_get_function_pointer, &loader);
    // Closing the host context does not unload the process-owned CoreCLR.
    const int32_t closed = closeContext(context);
    if (acquired != 0 || closed != 0 || !loader || !GetModuleHandleW(L"coreclr.dll")) {
        fprintf(stderr, "CoreCLR startup failed delegate=0x%08x close=0x%08x\n",
                static_cast<uint32_t>(acquired), static_cast<uint32_t>(closed));
        return 4;
    }
    puts("CoreCLR loaded");
    const auto load = reinterpret_cast<load_assembly_and_get_function_pointer_fn>(loader);
    void* entry = nullptr;
    const int loaded = load(assembly, L"Nova.Probe.WindowsEntry, Probe", method,
                            UNMANAGEDCALLERSONLY_METHOD, nullptr, &entry);
    if (loaded != 0 || !entry) {
        fprintf(stderr, "Managed entry lookup failed 0x%08x\n", static_cast<uint32_t>(loaded));
        return 5;
    }
    using ManagedEntry = int32_t(__cdecl*)();
    const int32_t result = reinterpret_cast<ManagedEntry>(entry)();
    if (result != 0) {
        fprintf(stderr, "Managed dispatch failed %d\n", result);
        return 6;
    }
    puts("Host completed");
    return 0;
}
} // namespace

int wmain(int argc, wchar_t** argv) {
    if (argc != 5) {
        fprintf(stderr, "Expected hostfxr.dll, runtimeconfig.json, Probe.dll and entry name\n");
        return 1;
    }
    const HMODULE library = LoadLibraryExW(argv[1], nullptr,
                                          LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!library) {
        fprintf(stderr, "hostfxr load failed %lu\n", GetLastError());
        return 2;
    }
    const int status = Run(library, argv[2], argv[3], argv[4]);
    FreeLibrary(library);
    return status;
}
