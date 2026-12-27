#include "internal.hpp"

#include <errno.h>
#include <new>
#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

namespace nova::app {
namespace {
using resources::File;
constexpr const char* kFiles[] = {"delivery.json", "catalog.json", "startup.pack", "onDemand.pack"};
static_assert(static_cast<uint32_t>(File::OnDemand) == sizeof(kFiles) / sizeof(kFiles[0]));

bool Decode(const char* hex, resources::Digest& digest) noexcept {
    if (!hex) {
        return false;
    }
    for (uint8_t& byte : digest.bytes) {
        uint32_t value = 0;
        for (uint32_t i = 0; i < 2; ++i) {
            const char c = *hex++;
            if (c >= '0' && c <= '9') {
                value = value * 16 + static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value = value * 16 + static_cast<uint32_t>(c - 'a' + 10);
            } else {
                return false;
            }
        }
        byte = static_cast<uint8_t>(value);
    }
    return !*hex;
}

Status MakePath(const char* directory, const char* name, Delivery::Character*& path) noexcept {
    const size_t suffix = strlen(name) + 1;
#if defined(_WIN32)
    const int count = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory, -1, nullptr, 0);
    if (!count) {
        return Status::Invalid;
    }
    const size_t units = static_cast<size_t>(count);
#else
    const size_t units = strlen(directory) + 1;
#endif
    if (units > SIZE_MAX / sizeof(*path) - suffix) {
        return Status::Capacity;
    }
    path = new (std::nothrow) Delivery::Character[units + suffix];
    if (!path) {
        return Status::Capacity;
    }
#if defined(_WIN32)
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, directory, -1, path, count) != count) {
        return Status::Invalid;
    }
#else
    memcpy(path, directory, units);
#endif
    path[units - 1] = '/';
    for (size_t i = 0; i < suffix; ++i) {
        path[units + i] = name[i];
    }
    return Status::Ok;
}

// Only the owner changes source lifetimes. Each read opens its own stream,
// so reads of immutable files cannot change another request's offset.
Status Retain(void* context) noexcept {
    Delivery& source = *static_cast<Delivery*>(context);
    if (source.references == UINT32_MAX) {
        return Status::Capacity;
    }
    ++source.references;
    return Status::Ok;
}

void Drop(void* context) noexcept {
    Delivery& source = *static_cast<Delivery*>(context);
    if (source.references) {
        --source.references;
    } else {
        source.releaseError = true;
    }
}

Status Stream(void* context, File file, FILE*& stream) noexcept {
    if (file < File::Delivery || file > File::OnDemand) {
        return Status::Invalid;
    }
    const Delivery& source = *static_cast<const Delivery*>(context);
    const Delivery::Character* path = source.paths[static_cast<uint32_t>(file) - 1];
#if defined(_WIN32)
    const int error = _wfopen_s(&stream, path, L"rb");
#else
    stream = fopen(path, "rb");
    const int error = errno;
#endif
    if (!stream) {
        return error == ENOENT || error == ENOTDIR ? Status::Unavailable : Status::Failed;
    }
    return Status::Ok;
}

Status Size(void* context, File file, uint64_t& bytes) noexcept {
    bytes = 0;
    FILE* stream = nullptr;
    const Status status = Stream(context, file, stream);
    if (status != Status::Ok) {
        return status;
    }
#if defined(_WIN32)
    const int64_t length = _fseeki64(stream, 0, SEEK_END) == 0 ? _ftelli64(stream) : -1;
#else
    const int64_t length = fseeko(stream, 0, SEEK_END) == 0 ? ftello(stream) : -1;
#endif
    if (fclose(stream) != 0 || length < 0) {
        return Status::Failed;
    }
    bytes = static_cast<uint64_t>(length);
    return Status::Ok;
}

Status Read(void* context, File file, uint64_t, uint64_t offset, uint8_t* data, uint32_t count,
            uint32_t& actual) noexcept {
    actual = 0;
    if ((!data && count) || offset > static_cast<uint64_t>(INT64_MAX) - count) {
        return Status::Invalid;
    }
    FILE* stream = nullptr;
    const Status status = Stream(context, file, stream);
    if (status != Status::Ok) {
        return status;
    }
#if defined(_WIN32)
    const int error = _fseeki64(stream, static_cast<int64_t>(offset), SEEK_SET);
#else
    const int error = fseeko(stream, static_cast<int64_t>(offset), SEEK_SET);
#endif
    const size_t read = !error && count ? fread(data, 1, count, stream) : 0;
    const bool failed = error || ferror(stream);
    if (fclose(stream) != 0 || failed) {
        return Status::Failed;
    }
    actual = static_cast<uint32_t>(read);
    return Status::Ok;
}
} // namespace

Delivery::~Delivery() noexcept {
    for (Character* path : paths) {
        delete[] path;
    }
}

Status Prepare(Delivery& source, const Config& config, const Package& package) noexcept {
    resources::MountInput& input = source.mount;
    if (!package.directory || !*package.directory || !Decode(package.compatibility, input.compatibility) ||
        !Decode(package.delivery, input.delivery)) {
        return Status::Invalid;
    }
    for (uint32_t i = 0; i < sizeof(kFiles) / sizeof(kFiles[0]); ++i) {
        const Status status = MakePath(package.directory, kFiles[i], source.paths[i]);
        if (status != Status::Ok) {
            return status;
        }
    }
    input.target = config.target;
    input.profile = config.profile;
    input.abi = config.abi;
    input.source = {&source, Retain, Drop, Size, Read, nullptr};
    return Status::Ok;
}
} // namespace nova::app
