#include "coreclr_launcher.hpp"

#include "game_identity.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <bcrypt.h>
#include <string.h>
#include <wchar.h>

namespace nova::coreclr {
namespace {

constexpr DWORD kCapacity = 32768;
using Path = wchar_t[kCapacity];

bool ResolvePath(const wchar_t* relative, Path& out) noexcept {
    const DWORD length = GetModuleFileNameW(nullptr, out, kCapacity);
    if (!length || length >= kCapacity) {
        return false;
    }
    const wchar_t* separator = wcsrchr(out, L'\\');
    if (!separator) {
        return false;
    }
    const size_t start = static_cast<size_t>(separator - out) + 1;
    const size_t count = wcslen(relative) + 1;
    if (count > kCapacity - start) {
        return false;
    }
    memcpy(out + start, relative, count * sizeof(wchar_t));
    return true;
}

// Bind the verified managed entry to the build that compiled its Cdecl
// signature. Keep the input files open without write sharing through Load.
class VerifiedFile {
public:
    VerifiedFile() = default;
    VerifiedFile(const VerifiedFile&) = delete;
    VerifiedFile& operator=(const VerifiedFile&) = delete;
    ~VerifiedFile() {
        if (m_file != INVALID_HANDLE_VALUE) {
            CloseHandle(m_file);
        }
    }

    [[nodiscard]] Result Open(const wchar_t* path, const unsigned char (&expected)[32]) noexcept {
        m_file =
            CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (m_file == INVALID_HANDLE_VALUE) {
            return {NOVA_LANG_UNAVAILABLE, Stage::Config, static_cast<int32_t>(GetLastError())};
        }
        LARGE_INTEGER bytes{};
        if (!GetFileSizeEx(m_file, &bytes) || bytes.QuadPart <= 0 || bytes.QuadPart > UINT32_MAX) {
            return {NOVA_LANG_INVALID, Stage::Config, ERROR_FILE_INVALID};
        }
        const HANDLE mapping = CreateFileMappingW(m_file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        if (!mapping) {
            return {NOVA_LANG_UNAVAILABLE, Stage::Config, static_cast<int32_t>(GetLastError())};
        }
        unsigned char* data = static_cast<unsigned char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        const DWORD error = data ? ERROR_SUCCESS : GetLastError();
        CloseHandle(mapping);
        if (!data) {
            return {NOVA_LANG_UNAVAILABLE, Stage::Config, static_cast<int32_t>(error)};
        }
        unsigned char actual[32]{};
        const NTSTATUS status = BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, data,
                                           static_cast<ULONG>(bytes.QuadPart), actual, sizeof(actual));
        UnmapViewOfFile(data);
        if (status < 0) {
            return {NOVA_LANG_FAILED, Stage::Config, status};
        }
        if (memcmp(actual, expected, sizeof(actual)) != 0) {
            return {NOVA_LANG_INCOMPATIBLE, Stage::Config, ERROR_CRC};
        }
        return {};
    }

private:
    HANDLE m_file = INVALID_HANDLE_VALUE;
};

} // namespace

Result LoadGame(NovaLangGame& out) noexcept {
    Path host;
    Path config;
    Path assembly;
    if (!ResolvePath(L"Game.deps.json", host) || !ResolvePath(L"Game.runtimeconfig.json", config) ||
        !ResolvePath(L"Game.dll", assembly)) {
        return {NOVA_LANG_INVALID, Stage::Config, ERROR_BAD_PATHNAME};
    }
    VerifiedFile dependencies;
    VerifiedFile settings;
    VerifiedFile game;
    Result result = dependencies.Open(host, kDependenciesDigest);
    if (result.status == NOVA_LANG_OK) {
        result = settings.Open(config, kSettingsDigest);
    }
    if (result.status == NOVA_LANG_OK) {
        result = game.Open(assembly, kAssemblyDigest);
    }
    if (result.status != NOVA_LANG_OK) {
        return result;
    }
    if (!ResolvePath(kHostFxrRelative, host)) {
        return {NOVA_LANG_INVALID, Stage::Config, ERROR_BAD_PATHNAME};
    }
    const Config input{host, config, assembly, L"Desktop.Game, Game", L"Enter", NOVA_LANG_BUILD_ID};
    return Load(input, out);
}

} // namespace nova::coreclr
