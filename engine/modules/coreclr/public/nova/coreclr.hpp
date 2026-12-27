#pragma once

#include <nova/language_host.hpp>

namespace nova::coreclr {

// The trusted host checks the game artifact and NovaLangEntryFn signature before
// loading. All strings are null-terminated and borrowed only until Load returns.
// Supply absolute Windows paths and the game's full NovaLanguage build id.
struct Config {
    const wchar_t* hostfxrPath = nullptr;
    const wchar_t* runtimeConfigPath = nullptr;
    const wchar_t* assemblyPath = nullptr;
    const wchar_t* typeName = nullptr; // Assembly-qualified name.
    const wchar_t* methodName = nullptr;
    const char* buildId = nullptr;
};

enum class Stage : uint32_t {
    None, Config, Library, Exports, Initialize, Delegate, Close, Lookup, Bind, Table
};

struct Result {
    uint32_t status = NOVA_LANG_OK;
    Stage stage = Stage::None;
    int32_t detail = 0; // Win32 or hostfxr code where available.
};

// Use a single, process-resident adapter image. Once CoreCLR starts, one hostfxr
// reference is held until process exit, even if lookup or binding fails. Retry
// with the same absolute hostfxrPath spelling and a compatible runtime config.
// Concurrent Load returns Conflict, recursive Load returns Reentrant. Neither
// waits for managed code. Pass a separate empty output, unchanged on failure.
// The host owns Attach, dispatch, Quiesce, stop and Detach. Keep callback targets
// resident through Detach. Dropping the game table does not unload CoreCLR.
[[nodiscard]] Result Load(const Config& config, NovaLangGame& out) noexcept;

} // namespace nova::coreclr
