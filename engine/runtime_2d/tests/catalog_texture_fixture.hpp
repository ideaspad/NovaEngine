#pragma once

#include "backends/null/null_device.hpp"
#include "presentation/assembly/runtime_presentation_bridge.hpp"
#include "runtime_app.hpp"

namespace nova::runtime2d::test_catalog {

using nova::rhi::NullDevice;

inline constexpr uint64_t kFirst = 1001u;
inline constexpr uint64_t kSecond = UINT64_C(0x100000000) + kFirst;

// Arm only after the first texture submitted. The next CPU allocation belongs to
// the next upload or the cleanup of the preceding one. The GPU must see one
// success and exactly one refusal, even if the staging implementation changes.
struct UploadFault {
    AllocatorContext parent{};
    NullDevice* device = nullptr;
    uint64_t after = 0u;
    bool fired = false;

    AllocatorContext Context() noexcept {
        return {this, [](void* ctx, size_t n, size_t a) noexcept -> void* {
            auto& fault = *static_cast<UploadFault*>(ctx);
            if (fault.device && !fault.fired && fault.device->Stats().submissionsSucceeded == fault.after) {
                fault.fired = true;
                fault.device->SimulateNextSubmitFailure();
            }
            return fault.parent.AllocateRaw(n, a);
        }, [](void* ctx, void* ptr, size_t n, size_t a) noexcept {
            return static_cast<UploadFault*>(ctx)->parent.DeallocateRaw(ptr, n, a);
        }, parent.instanceId};
    }
};

inline void WriteLe16(Array<uint8_t>& dst, uint16_t v) noexcept {
    (void)dst.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
}

inline void WriteLe32(Array<uint8_t>& dst, uint32_t v) noexcept {
    (void)dst.TryPushBack(static_cast<uint8_t>(v & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 8u) & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 16u) & 0xFFu));
    (void)dst.TryPushBack(static_cast<uint8_t>((v >> 24u) & 0xFFu));
}

inline void WriteLe64(Array<uint8_t>& dst, uint64_t v) noexcept {
    WriteLe32(dst, static_cast<uint32_t>(v & 0xFFFFFFFFu));
    WriteLe32(dst, static_cast<uint32_t>(v >> 32u));
}

struct Catalog {
    Array<uint8_t> bytes;
    Array<uint8_t> payload;

    explicit Catalog(AllocatorContext alloc) noexcept : bytes(alloc), payload(alloc) {}

    bool Build(uint64_t first, uint32_t count, uint32_t variant, uint64_t version, uint16_t width,
               uint64_t stride = UINT64_C(0x100000000)) noexcept {
        bytes.Clear();
        payload.Clear();
        const uint32_t recordSize = 8u + 4u * width;
        if (count > 65u || !width || width >= 32u) return false;
        if (!bytes.Reserve(32u + count * 84u) || !payload.Reserve(count * recordSize)) return false;
        WriteLe32(bytes, presentation::kNpacMagic);
        WriteLe16(bytes, presentation::kNpacMajorV1);
        WriteLe16(bytes, presentation::kNpacMinorV1);
        WriteLe32(bytes, 0u);
        WriteLe32(bytes, count);
        WriteLe32(bytes, 0u);
        WriteLe32(bytes, count);
        WriteLe64(bytes, 0u);
        for (uint32_t i = 0; i < count; ++i) {
            const auto offset = payload.Size();
            WriteLe32(payload, 0x3147524eu); // NRG1
            WriteLe16(payload, width);
            WriteLe16(payload, 1u);
            for (uint16_t j = 0; j < width; ++j) {
                WriteLe32(payload, 0xff10a400u | i);
            }
            const auto digest = presentation::ComputeSha256({payload.Data() + offset, recordSize});
            WriteLe64(bytes, first + i * stride);
            WriteLe32(bytes, variant);
            WriteLe16(bytes, static_cast<uint16_t>(presentation::PresentationAssetKind::Nrg1Texture));
            WriteLe16(bytes, 1u);
            WriteLe64(bytes, version);
            WriteLe64(bytes, offset);
            WriteLe32(bytes, recordSize);
            WriteLe32(bytes, 0u);
            WriteLe32(bytes, 0u);
            WriteLe32(bytes, 0u);
            for (uint32_t j = 0; j < 32u; ++j) {
                if (!bytes.TryPushBack(digest.bytes[j])) return false;
            }
        }
        for (uint32_t i = 0; i < count; ++i) WriteLe32(bytes, i);
        return bytes.Size() == 32u + count * 84u && payload.Size() == count * recordSize;
    }

    PresentationAutoMountRequest Request(bool compute) const noexcept {
        PresentationAutoMountRequest request{};
        request.catalogBytes = bytes.AsSpan();
        request.payloadBytes = payload.AsSpan();
        request.enableCompute = compute;
        return request;
    }
};

} // namespace nova::runtime2d::test_catalog
