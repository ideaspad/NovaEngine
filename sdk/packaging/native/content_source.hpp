#pragma once

#include "content.hpp"

#include <nova/resources.hpp>

#include <string.h>

namespace first_frame {
namespace res = nova::resources;
using nova::Status;

// The three immutable files are compiled into the application. They live
// until process exit, so retaining a source never needs an allocation.
struct FileView {
    const uint8_t* data = nullptr;
    uint64_t bytes = 0;
};

inline FileView Lookup(res::File file) noexcept {
    switch (file) {
        case res::File::Delivery:
            return {content::kDelivery, sizeof(content::kDelivery)};
        case res::File::Catalog:
            return {content::kCatalog, sizeof(content::kCatalog)};
        case res::File::Startup:
            return {content::kStartup, sizeof(content::kStartup)};
        default:
            return {};
    }
}

inline Status Retain(void*) noexcept {
    return Status::Ok;
}

inline void Release(void*) noexcept {}

inline Status Size(void*, res::File file, uint64_t& bytes) noexcept {
    const FileView view = Lookup(file);
    bytes = view.bytes;
    return view.data ? Status::Ok : Status::Unavailable;
}

inline Status Read(void*, res::File file, uint64_t, uint64_t offset, uint8_t* dst, uint32_t count,
                   uint32_t& actual) noexcept {
    actual = 0;
    const FileView view = Lookup(file);
    if (!view.data) {
        return Status::Unavailable;
    }
    if ((!dst && count) || offset > view.bytes) {
        return Status::Invalid;
    }
    const uint64_t remaining = view.bytes - offset;
    actual = remaining < count ? static_cast<uint32_t>(remaining) : count;
    if (actual) {
        memcpy(dst, view.data + offset, actual);
    }
    return Status::Ok;
}

inline res::MountInput Content() noexcept {
    const res::Source source{nullptr, Retain, Release, Size, Read};
    return {source, res::Target::Windows, res::Profile::Shipping, content::kAbi, content::kCompatibility,
            content::kDeliveryDigest};
}
} // namespace first_frame
