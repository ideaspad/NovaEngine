#pragma once

// CROSS-03/04: same-instance bundle swap host (A -> B -> A) driving the
// verified asset/input/scene/rhi modules. Frozen shell; bundles are
// provided at runtime through VirtualFs. Zero-STL.

#include <foundation.hpp>

#include "asset.hpp"
#include "bundle_package.hpp"
#include "game_sim.hpp"
#include "device/device.hpp"

namespace nova::bundle_test {

struct RenderAdapter {
    rhi::IDevice* device = nullptr;
    void* context = nullptr;
    // Clears/renders the active bundle tint on the backend; null means no-op.
    Result<void> (*clear)(void*, uint8_t r, uint8_t g, uint8_t b) noexcept = nullptr;
};

struct HostResult {
    uint32_t checks = 0;
    uint32_t failures = 0;
    uint64_t renderFrames = 0;
    uint64_t renderBytes = 0;
    bool renderFailed = false;
    bool ok = false;
};

class BundleHost {
public:
    BundleHost(AllocatorContext allocator, VirtualFs& files, RenderAdapter renderer) noexcept;
    ~BundleHost();
    BundleHost(const BundleHost&) = delete;
    BundleHost& operator=(const BundleHost&) = delete;
    BundleHost(BundleHost&&) = delete;
    BundleHost& operator=(BundleHost&&) = delete;

    // Transactional candidate activation: package validation (path traversal,
    // missing dynamic dependencies, SHA-256), engine Manifest + AssetManager
    // candidate bind/publish, rules parse, and atomic swap. On any error the
    // previous active bundle and live session stay untouched.
    [[nodiscard]] Result<void> ActivateBundle(StringView bundle) noexcept;
    [[nodiscard]] Result<void> StartSession() noexcept;
    [[nodiscard]] Result<void> CreatePendingUpload(Span<const uint8_t> payload,
                                                   asset::LoadTicket& outTicket) noexcept;
    [[nodiscard]] Result<void> CompleteLateUpload(asset::LoadTicket ticket,
                                                 Span<const uint8_t> payload) noexcept;
    [[nodiscard]] bool ActiveAssetsIntact() const noexcept;
    [[nodiscard]] bool RenderActive() noexcept;

    [[nodiscard]] const GameSession* Session() const noexcept { return m_session.Get(); }
    [[nodiscard]] GameSession* Session() noexcept { return m_session.Get(); }
    [[nodiscard]] bool HasActiveBundle() const noexcept { return static_cast<bool>(m_active); }
    [[nodiscard]] bool IsSwitching() const noexcept { return m_switching; }
    [[nodiscard]] StringView ActiveBundle() const noexcept { return m_activeName.View(); }
    [[nodiscard]] StringView ActiveGameId() const noexcept;
    [[nodiscard]] uint32_t SuccessfulSwaps() const noexcept { return m_successfulSwaps; }
    [[nodiscard]] uint32_t FailedSwaps() const noexcept { return m_failedSwaps; }
    [[nodiscard]] uint64_t RenderFrames() const noexcept { return m_result.renderFrames; }
    [[nodiscard]] uint64_t RenderBytes() const noexcept { return m_result.renderBytes; }

private:
    struct Loaded {
        BundlePackage package;
        GameRules rules;
        // Destruction order invariant: bindings (ReadLeases) MUST be declared after
        // assets so leases are released before AssetManager is destroyed.
        Unique<asset::AssetManager> assets;
        Array<asset::ReadLease> bindings;
        explicit Loaded(AllocatorContext allocator) noexcept : package(allocator), bindings(allocator) {}
        Loaded(const Loaded&) = delete;
        Loaded& operator=(const Loaded&) = delete;
        Loaded(Loaded&&) = delete;
        Loaded& operator=(Loaded&&) = delete;
        [[nodiscard]] const asset::ReadLease* Binding(asset::AssetGUID guid) const noexcept;
    };

    [[nodiscard]] Result<void> BuildCandidate(StringView bundle, Unique<Loaded>& out) noexcept;
    [[nodiscard]] Result<void> ReadActiveRules(GameRules& out) const noexcept;

    AllocatorContext m_allocator;
    VirtualFs& m_files;
    RenderAdapter m_renderer;
    Unique<Loaded> m_active;
    Unique<GameSession> m_session;
    String m_activeName;
    HostResult m_result{};
    uint32_t m_successfulSwaps = 0;
    uint32_t m_failedSwaps = 0;
    uint64_t m_nextSession = 1;
    uint32_t m_worldGeneration = 0;
    bool m_switching = false;
};

[[nodiscard]] HostResult RunCrossScenario(AllocatorContext allocator, VirtualFs& files,
                                          RenderAdapter renderer) noexcept;
void PrintHostSummary(const HostResult& result, uint64_t activeBlocks, uint64_t activeBytes) noexcept;

} // namespace nova::bundle_test
