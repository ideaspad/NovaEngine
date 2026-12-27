#pragma once

#include <nova/resources_change.hpp>

// Source-private interface shared by the Resources and Graphics producers.
// Never reinterpret Store across packages. A missing v1 symbol is a link error.
namespace nova::resources::detail {
struct TextureImage {
    Key key{}; // Whole image. A slice never owns a second physical texture.
    Digest block{};
    Priority priority = Priority::Normal;
    View view{};
};
struct TexturePort {
    void* context = nullptr;
    void (*poll)(void*) noexcept = nullptr;
    // Called while the candidate remains private. Pending keeps all verified
    // bytes. A previously ready ticket can be rechecked without new uploads.
    Result (*prepare)(void*, Change, const MountInfo&) noexcept = nullptr;
    // No allocation, application callback or I/O in the publication hook.
    bool (*ready)(void*, Change) noexcept = nullptr;
    void (*publish)(void*, Change, const Version&) noexcept = nullptr;
    void (*discard)(void*, Change) noexcept = nullptr;
    // The owner must keep context alive until cleanup. Drain can take
    // multiple host ticks. Cleanup runs exactly once, before Store destruction.
    Status (*stop)(void*, Stage) noexcept = nullptr;
};

Result AttachTexturesV1(Store&, const TexturePort&) noexcept;
// Current catalog for an empty ticket, otherwise the sole preparing image.
// Enumerate with MountInfo.entries. Ok with an empty image skips a nontexture
// or a nonresident block. Pointers expire on return from the enclosing call.
Result ImageAt(Store&, Change, uint32_t index, TextureImage&) noexcept;
Result ImageByKey(Store&, const Version&, const Key&, TextureImage&) noexcept;
// Whole physical block, including readers of every slice. A previously
// retired catalog that has already been collected has no remaining readers.
Result ImageReaders(Store&, const Version&, uint64_t guid, uint32_t& count) noexcept;
} // namespace nova::resources::detail
