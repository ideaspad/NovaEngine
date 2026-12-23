#pragma once

#include <math.h>
#include "metal_compute_draw.hpp"
#include "presentation/vfx/live_vfx_backend.hpp"
#include "sequence/array.hpp"

namespace nova::ios_host {

struct BurstParameters {
    uint32_t count, age, lifetime, hz;
    float vx, vy, width, height;
    float angularVelocity, speedLimit, inverseSide;
    uint32_t firstStep, capacity, pointLife;
    float spacing, historyWidth;
    uint32_t keepTail, reserved[3];
};
static_assert(sizeof(BurstParameters) == rhi::metal::kParameterBytes);
static_assert(offsetof(BurstParameters, firstStep) == 44 && offsetof(BurstParameters, keepTail) == 64);

// One output per (instance, generation). The device owns retries after transfer,
// including while the renderer still holds a separate sampling view.
template <class Device>
class BurstBackend {
    using Request = runtime2d::LiveVfxDispatch;
    using Image = runtime2d::LiveVfxImage;
    struct Lease {
        uint64_t id = 0, generation = 0, asset = 0, world = 0;
        uint32_t play = 0, side = 0, count = 0;
        uint32_t first = 0, capacity = 0, life = 0, pointLife = 0;
        bool keepTail = false;
        rhi::TextureHandle texture{};
        rhi::TextureViewHandle view{};
        rhi::BufferHandle state{}, arguments{};
        bool retiring = false;
    };

public:
    [[nodiscard]] runtime2d::LiveVfxBackend Bind(Device& device, AllocatorContext allocator, bool indirect) noexcept {
        if (!Reset()) return {};
        m_device = &device;
        m_indirect = indirect;
        m_leases = Array<Lease>(allocator);
        return {
            this,
            [](void* ctx, const Request& req) noexcept { return static_cast<BurstBackend*>(ctx)->Prepare(req); },
            [](void* ctx, const Request& req) noexcept { return static_cast<BurstBackend*>(ctx)->Draw(req); },
            [](void* ctx, uint64_t id, uint32_t play) noexcept {
                auto& self = *static_cast<BurstBackend*>(ctx);
                if (Lease* lease = self.Find(id, play)) {
                    self.Release(*lease);
                }
            },
            true
        };
    }

    // Refused transfers stay with this adapter. Never route old handles to a new device.
    [[nodiscard]] bool Reset() noexcept {
        bool detached = true;
        for (size_t i = 0; i < m_leases.Size(); ++i) {
            if (m_leases[i].id) {
                Release(m_leases[i]);
                if (m_leases[i].id) detached = false;
            }
        }
        if (!detached) return false;
        ForgetDevice();
        return true;
    }

    // Only after the old device has actually been destroyed.
    void OnDeviceDestroyed() noexcept { ForgetDevice(); }

private:
    void ForgetDevice() noexcept {
        m_leases.Reset();
        m_device = nullptr;
    }

    Device* m_device = nullptr;
    Array<Lease> m_leases;
    bool m_indirect = false;

    [[nodiscard]] static bool Valid(const Request& req) noexcept {
        if (req.IsTimed() && (req.particleCount != 1 || req.EndStep() > 4096)) return false;
        if (req.historyCapacity) {
            if (req.historyCapacity < 2 || req.historyCapacity > 256 ||
                !req.historyLifetimeSteps || req.historyLifetimeSteps > 4096 ||
                !isfinite(req.historySpacing) || !isfinite(req.historyWidth) ||
                req.historySpacing <= 0 || req.historyWidth <= 0) return false;
        } else if (req.historyLifetimeSteps || req.keepTail || req.historyWidth != 0 || req.historySpacing != 0) {
            return false;
        }
        return req.instanceId && req.playGeneration && req.textureSide && req.textureSide <= 1024 &&
               req.stepHz && req.lifetimeSteps && req.particleCount && req.particleCount <= 4096 &&
               isfinite(req.velocityX) && isfinite(req.velocityY) && isfinite(req.angularVelocity) &&
               isfinite(req.speedLimit) && isfinite(req.sizeX) && isfinite(req.sizeY);
    }

    Lease* Find(uint64_t id, uint32_t play) noexcept {
        for (size_t i = 0; i < m_leases.Size(); ++i) {
            auto& item = m_leases[i];
            if (!item.retiring && item.id == id && item.play == play && id) {
                return &item;
            }
        }
        return nullptr;
    }

    void Release(Lease& item) noexcept {
        item.retiring = true;
        if (item.texture && m_device->RetireOffscreenTexture(item.texture, item.view)) {
            item.texture = {};
            item.view = {};
        }
        if (item.state && m_device->RetireBuffer(item.state)) item.state = {};
        if (item.arguments && m_device->RetireBuffer(item.arguments)) item.arguments = {};
        if (!item.view && !item.texture && !item.state && !item.arguments) item = {};
    }

    Result<void> Allocate(Lease& item) noexcept {
        rhi::TextureDesc color{};
        color.extent = {item.side, item.side, 1};
        color.format = rhi::Format::RGBA8Unorm;
        color.mipLevels = 1;
        color.usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::CopySrc;
        auto target = m_device->CreateTexture(color);
        if (!target) return target.GetError();
        item.texture = target.Value();
        auto view = m_device->CreateTextureView(item.texture, {});
        if (!view) return view.GetError();
        item.view = view.Value();
        rhi::BufferDesc desc{};
        desc.usage = rhi::BufferUsage::Storage;
        desc.size = uint64_t(item.count) * rhi::metal::kInstanceStride;
        auto state = m_device->CreateBuffer(desc);
        if (!state) return state.GetError();
        item.state = state.Value();
        if (m_indirect) desc.usage = desc.usage | rhi::BufferUsage::Indirect;
        desc.size = rhi::metal::kIndirectBytes;
        auto args = m_device->CreateBuffer(desc);
        if (!args) return args.GetError();
        item.arguments = args.Value();
        return Result<void>::Success();
    }

    Result<void> Prepare(const Request& req) noexcept {
        if (!m_device || !Valid(req) || Find(req.instanceId, req.playGeneration)) {
            return Error{ErrorCode::InvalidArgument, "iOS.Burst", "invalid or duplicate prepare"};
        }
        Lease* slot = nullptr;
        for (size_t i = 0; i < m_leases.Size(); ++i) {
            Lease& candidate = m_leases[i];
            if (candidate.retiring) Release(candidate);
            if (!candidate.id && !slot) slot = &candidate;
        }
        if (!slot) {
            if ((m_leases.Size() == m_leases.Capacity() && !m_leases.Reserve(m_leases.Size() + 8)) ||
                !m_leases.TryPushBack(Lease{})) {
                return Error{ErrorCode::OutOfMemory, "iOS.Burst", "lease table full"};
            }
            slot = m_leases.Data() + m_leases.Size() - 1;
        }
        slot->id = req.instanceId;
        slot->play = req.playGeneration;
        slot->generation = req.deviceGeneration;
        slot->world = req.worldKey;
        slot->asset = req.assetGuid;
        slot->side = req.textureSide;
        slot->count = req.historyCapacity ? req.historyCapacity - 1u : req.particleCount;
        slot->capacity = req.historyCapacity;
        slot->first = req.firstStep;
        slot->life = req.lifetimeSteps;
        slot->pointLife = req.historyLifetimeSteps;
        slot->keepTail = req.keepTail;
        auto ready = Allocate(*slot);
        if (!ready) Release(*slot);
        return ready;
    }

    Result<Image> Draw(const Request& req) noexcept {
        Lease* lease = Find(req.instanceId, req.playGeneration);
        if (!m_device || !lease || !Valid(req) || lease->generation != req.deviceGeneration ||
            lease->capacity != req.historyCapacity || lease->first != req.firstStep ||
            lease->life != req.lifetimeSteps || lease->pointLife != req.historyLifetimeSteps ||
            lease->keepTail != req.keepTail || lease->side != req.textureSide ||
            (!req.historyCapacity && lease->count != req.particleCount) ||
            lease->asset != req.assetGuid || lease->world != req.worldKey) {
            return Error{ErrorCode::InvalidState, "iOS.Burst", "stale compute lease"};
        }
        const uint32_t step = static_cast<uint32_t>(req.step >= req.EndStep() ? req.EndStep() : req.step);
        const BurstParameters block{lease->count, step, req.lifetimeSteps, req.stepHz, req.velocityX,
                                    req.velocityY, req.sizeX, req.sizeY, req.angularVelocity, req.speedLimit,
                                    1.0f / static_cast<float>(req.textureSide), req.firstStep, req.historyCapacity,
                                    req.historyLifetimeSteps, req.historySpacing, req.historyWidth,
                                    req.keepTail ? 1u : 0u, {}};
        const rhi::metal::ComputeDraw draw{lease->state, lease->arguments, lease->view, lease->count, m_indirect,
                                          {reinterpret_cast<const uint8_t*>(&block), sizeof(block)}};
        const auto submitted = m_device->ExecuteComputeDraw(draw);
        if (!submitted) return submitted.GetError();
        if (!m_device->IsTextureSubresourceWritten(lease->texture, 0, 0, rhi::TextureAspect::Color)) {
            return Error{ErrorCode::InvalidState, "iOS.Burst", "unpublished compute draw"};
        }
        return Image{lease->texture, 1, 1, req.instanceId, req.step, req.deviceGeneration, req.playGeneration};
    }
};

} // namespace nova::ios_host
