#include "io.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <new>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace sample {
namespace {
using nova::Status;
using nova::resources::File;
using nova::resources::Kind;

constexpr const char* kNames[] = {"", "delivery.json", "catalog.json", "startup.pack", "onDemand.pack"};

constexpr bool Valid(File file) noexcept {
    return file >= File::Delivery && file <= File::OnDemand;
}

bool ParseAbi(const char* text, uint32_t& number) noexcept {
    if (*text == '0') {
        return false;
    }
    for (; *text; ++text) {
        if (*text < '0' || *text > '9') {
            return false;
        }
        const auto digit = static_cast<uint32_t>(*text - '0');
        if (number > (UINT32_MAX - digit) / 10) {
            return false;
        }
        number = number * 10 + digit;
    }
    return number != 0;
}

bool ParseHash(const char* text, nova::resources::Digest& hash) noexcept {
    for (auto& byte : hash.bytes) {
        for (int i = 0; i < 2; ++i) {
            const char c = *text++;
            if (c >= '0' && c <= '9') {
                byte = static_cast<uint8_t>(byte * 16 + c - '0');
            } else if (c >= 'a' && c <= 'f') {
                byte = static_cast<uint8_t>(byte * 16 + c - 'a' + 10);
            } else {
                return false;
            }
        }
    }
    return *text == '\0';
}

#if defined(_WIN32)
using NativeChar = wchar_t;
#else
using NativeChar = char;
#endif

NativeChar* MakePath(const char* root, const char* name) noexcept {
    const size_t suffix = std::strlen(name) + 1;
#if defined(_WIN32)
    const int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, root, -1, nullptr, 0);
    if (units <= 0) {
        return nullptr;
    }
    const size_t size = static_cast<size_t>(units);
#else
    const size_t size = std::strlen(root) + 1;
#endif
    if (size > SIZE_MAX / sizeof(NativeChar) - suffix) {
        return nullptr;
    }
    auto* path = new (std::nothrow) NativeChar[size + suffix];
    if (!path) {
        return nullptr;
    }
#if defined(_WIN32)
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, root, -1, path, units) != units) {
        delete[] path;
        return nullptr;
    }
#else
    std::memcpy(path, root, size);
#endif
    path[size - 1] = '/';
    for (size_t i = 0; i < suffix; ++i) {
        path[size + i] = name[i];
    }
    return path;
}

Status Open(const NativeChar* path, FILE*& stream) noexcept {
#if defined(_WIN32)
    const int error = _wfopen_s(&stream, path, L"rb");
#else
    stream = std::fopen(path, "rb");
    const int error = errno;
#endif
    if (stream) {
        return Status::Ok;
    }
    return error == ENOENT || error == ENOTDIR ? Status::Unavailable : Status::Failed;
}

bool Seek(FILE* stream, int64_t offset, int origin) noexcept {
#if defined(_WIN32)
    return _fseeki64(stream, offset, origin) == 0;
#else
    return fseeko(stream, offset, origin) == 0;
#endif
}
} // namespace

struct FileAccess {
    // Build names only. The first read or size request opens its own independent stream.
    static bool Configure(Files& files, const char* root) noexcept {
        Files next;
        for (uint32_t i = 1; i <= static_cast<uint32_t>(File::OnDemand); ++i) {
            next.m_paths[i] = MakePath(root, kNames[i]);
            if (!next.m_paths[i]) {
                return false;
            }
        }
        for (uint32_t i = 1; i <= static_cast<uint32_t>(File::OnDemand); ++i) {
            auto* old = files.m_paths[i];
            files.m_paths[i] = next.m_paths[i];
            next.m_paths[i] = old;
        }
        return true;
    }

    static Status Retain(void* context) noexcept {
        auto& files = *static_cast<Files*>(context);
        if (files.failRetain || files.refs == UINT32_MAX) {
            return Status::Failed;
        }
        ++files.refs;
        ++files.retains;
        return Status::Ok;
    }

    static void Release(void* context) noexcept {
        auto& files = *static_cast<Files*>(context);
        ++files.releases;
        if (files.refs != 0) {
            --files.refs;
        }
    }

    static Status Size(void* context, File file, uint64_t& bytes) noexcept {
        bytes = 0;
        if (!Valid(file)) {
            return Status::Invalid;
        }
        auto& files = *static_cast<Files*>(context);
        const auto index = static_cast<uint32_t>(file);
        ++files.m_counts[index].sizes;
        if (files.missing == file) {
            return Status::Unavailable;
        }
        FILE* stream = nullptr;
        const Status status = Open(files.m_paths[index], stream);
        if (status != Status::Ok) {
            return status;
        }
        int64_t length = -1;
        if (Seek(stream, 0, SEEK_END)) {
#if defined(_WIN32)
            length = _ftelli64(stream);
#else
            length = ftello(stream);
#endif
        }
        if (std::fclose(stream) != 0 || length < 0) {
            return Status::Failed;
        }
        bytes = static_cast<uint64_t>(length) + (files.trailing == file ? 1u : 0u);
        return Status::Ok;
    }

    static Status Read(void* context, File file, uint64_t job, uint64_t offset, uint8_t* dst, uint32_t count,
                       uint32_t& actual) noexcept {
        actual = 0;
        if (!Valid(file) || (!dst && count) || offset > static_cast<uint64_t>(INT64_MAX) - count) {
            return Status::Invalid;
        }
        auto& files = *static_cast<Files*>(context);
        const auto index = static_cast<uint32_t>(file);
        auto& counter = files.m_counts[index];
        ++counter.reads;
        if (files.beforeRead) {
            files.beforeRead(files.hookContext, file, job, offset, count);
        }
        if (files.missing == file) {
            return Status::Unavailable;
        }
        FILE* stream = nullptr;
        const Status status = Open(files.m_paths[index], stream);
        if (status != Status::Ok) {
            return status;
        }
        const uint64_t at = files.at;
        uint64_t relative = 0;
        if (at != UINT64_MAX) {
            relative = at >= offset ? at - offset : UINT64_MAX;
        }
        const bool selected = relative < count;
        const uint32_t wanted = selected && files.shortRead == file ? count - 1 : count;
        const bool ready = Seek(stream, static_cast<int64_t>(offset), SEEK_SET);
        if (ready && wanted) {
            actual = static_cast<uint32_t>(std::fread(dst, 1, wanted, stream));
        }
        const bool failed = !ready || std::ferror(stream) != 0;
        if (std::fclose(stream) != 0 || failed || (selected && files.failRead == file)) {
            actual = 0;
            return Status::Failed;
        }
        if (relative < actual && files.corrupt == file) {
            dst[relative] ^= 1;
        }
        counter.bytes += actual;
        return Status::Ok;
    }

    static void Cancel(void* context, uint64_t job) noexcept {
        auto& files = *static_cast<Files*>(context);
        files.cancelledJob = job;
        ++files.cancels;
        if (files.onCancel) {
            files.onCancel(files.hookContext, job);
        }
    }
};

Files::~Files() noexcept {
    for (auto* path : m_paths) {
        delete[] path;
    }
}

Counts Files::Count(File file) const noexcept {
    if (!Valid(file)) {
        return {};
    }
    const auto& counter = m_counts[static_cast<uint32_t>(file)];
    return {counter.sizes, counter.reads, counter.bytes};
}

bool Parse(const char* const* args, Files& files, nova::resources::MountInput& out) noexcept {
    using nova::resources::Profile;
    using nova::resources::Target;
    if (!args || files.refs != 0) {
        return false;
    }
    for (uint32_t i = 0; i < 6; ++i) {
        if (!args[i] || !*args[i]) {
            return false;
        }
    }
    nova::resources::MountInput next{};
    if (std::strcmp(args[1], "windows") == 0) {
        next.target = Target::Windows;
    } else if (std::strcmp(args[1], "web") == 0) {
        next.target = Target::Web;
    } else {
        return false;
    }
    if (std::strcmp(args[2], "development") == 0) {
        next.profile = Profile::Development;
    } else if (std::strcmp(args[2], "shipping") == 0) {
        next.profile = Profile::Shipping;
    } else {
        return false;
    }
    if (!ParseAbi(args[3], next.abi) || !ParseHash(args[4], next.compatibility) || !ParseHash(args[5], next.delivery) ||
        !FileAccess::Configure(files, args[0])) {
        return false;
    }
    next.source = {&files,           FileAccess::Retain, FileAccess::Release,
                   FileAccess::Size, FileAccess::Read,   FileAccess::Cancel};
    out = next;
    return true;
}

bool Supports(void*, uint64_t typeGuid, const nova::resources::FieldSpec* fields, uint32_t count) noexcept {
    if (!fields && count) {
        return false;
    }
    if (typeGuid == 0xf100000000001005ull) {
        return count == 0 || (count == 1 && fields[0].id == 5 && fields[0].kind == Kind::UInt32);
    }
    if (typeGuid != 0xa001002003004005ull || count == 0 || count > 2 || fields[0].id != 1 ||
        fields[0].kind != Kind::Texture) {
        return false;
    }
    if (count == 1) {
        return true;
    }
    float opacity;
    static_assert(sizeof(opacity) == sizeof(fields[1].bits));
    std::memcpy(&opacity, &fields[1].bits, sizeof(opacity));
    return fields[1].id == 2 && fields[1].kind == Kind::Float32 && opacity >= 0.0f && opacity <= 1.0f;
}
} // namespace sample
