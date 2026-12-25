#pragma once

// Formal Runtime2D C02/C12 asset residency, budget configuration, transactional project
// texture hot-reload, and explicit host memory trim public interface (CORE-04 / C12-01).
//
// Strictly zero-STL (ADR-0012), zero RmlUi/daScript/Spine/OS/GPU-backend header leakage.
// External consumers linking `nova_runtime_2d` include this header directly without hand-declaring
// any free functions or including internal headers.

#include <stdint.h>

#include "accounting/host_memory_trim.hpp"
#include "accounting/memory_residency.hpp"
#include "../asset/asset_manager.hpp"
#include "runtime_app.hpp"

namespace nova::runtime2d {

// ============================================================================
// Production Public APIs (available in Development and Shipping builds)
// ============================================================================

// Triggers explicit priority-ordered host memory reclaim across Runtime2D pools
// (scratch -> asset cache -> renderer sprites; skips pinned pools and pools with
// in-flight reload transactions) and drains retained owner memory blocks.
// Threading: owner thread only.
[[nodiscard]] MemoryTrimResult TrimRuntime2DHostMemory(Runtime2DApp& app, uint64_t targetBytes = UINT64_MAX) noexcept;

// Returns a trivially-copyable snapshot of live, pinned, high-priority, staged,
// retired-lease, and budget byte counters from Runtime2D's underlying AssetManager.
// Returns a zeroed breakdown when `app` is not initialized.
[[nodiscard]] asset::AssetManager::ResidencyBreakdown QueryRuntime2DAssetResidencyBreakdown(
    const Runtime2DApp& app) noexcept;

// Copies the per-domain residency & allocation-size histogram report for `app` into `outReport`.
// Returns false and resets `outReport` when `app` is not initialized.
[[nodiscard]] bool QueryRuntime2DMemoryResidencyReport(const Runtime2DApp& app,
                                                       MemoryDomainResidencyReport& outReport) noexcept;

// Atomically updates the underlying AssetManager total residency and pinned byte budgets
// (0 = unlimited for either field; fails closed with OutOfCapacity / InvalidArgument when
// current usage exceeds the requested limits or maxPinnedBytes > totalBudgetBytes).
// Threading: owner thread only.
[[nodiscard]] Result<void> ConfigureRuntime2DAssetBudget(Runtime2DApp& app, uint64_t totalBudgetBytes,
                                                         uint64_t maxPinnedBytes) noexcept;

// Sets the eviction residency tier (Evictable / HighPriority / Pinned) of a tracked project texture.
// Promoting to Pinned fails closed with OutOfCapacity if it would exceed maxPinnedBytes.
// Threading: owner thread only.
[[nodiscard]] Result<void> SetRuntime2DProjectTextureResidencyTier(Runtime2DApp& app, uint64_t assetId,
                                                                   asset::AssetResidencyTier tier) noexcept;

// Queries the current residency tier of a tracked project texture.
// Returns InvalidState if uninitialized or InvalidHandle if `assetId` is not tracked.
[[nodiscard]] Result<asset::AssetResidencyTier> GetRuntime2DProjectTextureResidencyTier(
    const Runtime2DApp& app, uint64_t assetId) noexcept;

// Acquires an immutable RAII CPU read lease for the currently published version of `assetId`.
// Active leases keep their own published payload alive across hot-reload commits and rollbacks;
// retired bytes drop to zero once the final old lease is destroyed.
// Ownership: release all leases before Runtime2DApp::Shutdown() (or while the injected allocator lives).
// Use nova::asset::DecodeNrg1View(lease.Bytes()) to obtain a zero-copy RGBA8 pixel span.
[[nodiscard]] Result<asset::ReadLease> AcquireRuntime2DProjectTextureLease(Runtime2DApp& app,
                                                                           uint64_t assetId) noexcept;

// Stages a candidate RGBA8 replacement for a tracked project texture while leaving the active
// GPU texture, live CPU payload, and existing ReadLeases untouched. Protects the asset cache
// pool from eviction while the reload transaction is in flight.
// Fails closed with InvalidState during script transactions or OutOfCapacity on budget/limit overshoot.
// Threading: owner thread only.
[[nodiscard]] Result<asset::ReloadTransaction> BeginRuntime2DProjectTextureReload(
    Runtime2DApp& app, uint64_t assetId, uint32_t width, uint32_t height, Span<const uint8_t> rgbaPixels,
    bool premultiplied = false) noexcept;

// Atomically publishes a staged project texture reload to both GPU and AssetManager,
// incrementing the asset version exactly once and retiring the prior live CPU payload
// (preserved for any active old ReadLeases). Duplicate commits or commits after rollback
// return ErrorCode::StaleLease.
// Threading: owner thread only, outside script transactions.
[[nodiscard]] Result<asset::AssetVersion> CommitRuntime2DProjectTextureReload(
    Runtime2DApp& app, const asset::ReloadTransaction& tx) noexcept;

// Aborts an uncommitted project texture reload transaction, releasing staged bytes and
// leaving the active texture, GPU handle, version, and old ReadLeases untouched.
// Duplicate rollbacks or rollbacks after commit return ErrorCode::StaleLease.
// Threading: owner thread only.
[[nodiscard]] Result<void> RollbackRuntime2DProjectTextureReload(Runtime2DApp& app,
                                                                 const asset::ReloadTransaction& tx) noexcept;

#if !defined(NOVA_SHIPPING) || !NOVA_SHIPPING
// ============================================================================
// Non-Shipping Diagnostic & Test-Only Hooks (compiled out in Shipping builds)
// ============================================================================

// Directly injects a validated raw cache asset payload into Runtime2D's internal AssetManager
// for eviction, residency-tier, and budget-pressure testing. Not exposed in Shipping builds.
[[nodiscard]] Result<void> RegisterRuntime2DCacheAsset(
    Runtime2DApp& app, asset::AssetKey key, Span<const uint8_t> payloadBytes,
    asset::AssetResidencyTier tier = asset::AssetResidencyTier::Evictable) noexcept;

// Pins or unpins the entire Runtime2D asset cache pool in the HostMemoryTrimCoordinator
// for diagnostic trim-policy testing. Production code should use per-asset Pinned tiers
// and transactional BeginRuntime2DProjectTextureReload protection instead.
[[nodiscard]] Result<void> SetRuntime2DAssetPoolPinned(Runtime2DApp& app, bool pinned) noexcept;
#endif

} // namespace nova::runtime2d
