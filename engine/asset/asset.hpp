#pragma once

// NovaEngine Asset core umbrella header (AssetManager, ReadLease, Manifest).
// Strictly zero-STL (ADR-0012) and zero RHI/Scene/UI/Platform dependency (RFC-0012 Pillar 4 / G05).
// GPU texture hydration lives in the separated header-only bridge (texture_hydrator.hpp / hydration.hpp).

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

#include "asset_manager.hpp"
#include "bundle.hpp"

namespace nova::asset {

static_assert(std::is_same_v<AssetGUID, uint64_t> && sizeof(AssetGUID) == 8u,
              "AssetGUID ABI width invariant");
static_assert(std::is_same_v<AssetVersion, uint64_t> && sizeof(AssetVersion) == 8u,
              "AssetVersion ABI width invariant");
static_assert(sizeof(AssetType) == 1u && sizeof(AssetResidencyTier) == 1u && sizeof(State) == 1u,
              "Asset enum ABI width invariant");
static_assert(static_cast<uint32_t>(AssetType::UIStyle) + 1u == kAssetTypeCount,
              "AssetType count invariant");
static_assert(static_cast<uint8_t>(AssetResidencyTier::Evictable) == 0u &&
                  static_cast<uint8_t>(AssetResidencyTier::HighPriority) == 1u &&
                  static_cast<uint8_t>(AssetResidencyTier::Pinned) == 2u,
              "AssetResidencyTier ordering invariant");
static_assert(Blob::kType == AssetType::Blob && Texture::kType == AssetType::Texture &&
                  Scene::kType == AssetType::Scene && Script::kType == AssetType::Script &&
                  UIDocument::kType == AssetType::UIDocument && UIStyle::kType == AssetType::UIStyle,
              "AssetTag mapping invariant");

static_assert(std::is_trivially_copyable_v<AssetHandle<Blob>> && std::is_standard_layout_v<AssetHandle<Blob>> &&
                  sizeof(AssetHandle<Blob>) == 8u && alignof(AssetHandle<Blob>) == 4u,
              "AssetHandle<Blob> ABI layout invariant");
static_assert(std::is_trivially_copyable_v<AssetHandle<Texture>> &&
                  std::is_standard_layout_v<AssetHandle<Texture>> && sizeof(AssetHandle<Texture>) == 8u &&
                  alignof(AssetHandle<Texture>) == 4u,
              "AssetHandle<Texture> ABI layout invariant");
static_assert(std::is_trivially_copyable_v<AssetKey> && std::is_standard_layout_v<AssetKey> &&
                  sizeof(AssetKey) == 16u && alignof(AssetKey) == alignof(uint64_t),
              "AssetKey ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Content> && std::is_standard_layout_v<Content> &&
                  sizeof(Content) == 24u && alignof(Content) == alignof(uint64_t),
              "Content ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Domain> && std::is_standard_layout_v<Domain> &&
                  sizeof(Domain) == 24u && alignof(Domain) == alignof(uint64_t),
              "Domain ABI layout invariant");
static_assert(std::is_trivially_copyable_v<LoadTicket> && std::is_standard_layout_v<LoadTicket> &&
                  sizeof(LoadTicket) == 64u && alignof(LoadTicket) == alignof(uint64_t),
              "LoadTicket ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Subscription> && std::is_standard_layout_v<Subscription> &&
                  sizeof(Subscription) == 72u && alignof(Subscription) == alignof(uint64_t),
              "Subscription ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Request<Texture>> && std::is_standard_layout_v<Request<Texture>>,
              "Request<T> ABI invariant");
static_assert(std::is_trivially_copyable_v<Status> && std::is_standard_layout_v<Status>,
              "Status ABI invariant");
static_assert(std::is_trivially_copyable_v<Limits> && std::is_standard_layout_v<Limits> &&
                  sizeof(Limits) == 32u && alignof(Limits) == alignof(uint64_t),
              "Limits ABI layout invariant");
static_assert(std::is_trivially_copyable_v<ReloadTransaction> && std::is_standard_layout_v<ReloadTransaction> &&
                  sizeof(ReloadTransaction) == 88u && alignof(ReloadTransaction) == alignof(uint64_t),
              "ReloadTransaction ABI layout invariant");
static_assert(std::is_trivially_copyable_v<Nrg1View> && std::is_standard_layout_v<Nrg1View>,
              "Nrg1View ABI layout invariant");
static_assert(std::is_trivially_copyable_v<ReadSource> && std::is_standard_layout_v<ReadSource> &&
                  std::is_trivially_copyable_v<ContentValidator> && std::is_standard_layout_v<ContentValidator>,
              "Asset callback structs must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<AssetManager::ReclaimStats> &&
                  std::is_trivially_copyable_v<AssetManager::MemoryBreakdown> &&
                  std::is_trivially_copyable_v<AssetManager::CategoryResidencyStats> &&
                  std::is_trivially_copyable_v<AssetManager::ResidencyBreakdown>,
              "AssetManager telemetry snapshots must remain trivially copyable");
static_assert(std::is_trivially_copyable_v<BundleEntry> && std::is_standard_layout_v<BundleEntry> &&
                  std::is_trivially_copyable_v<DependencyDiagnostic> &&
                  std::is_standard_layout_v<DependencyDiagnostic>,
              "BundleEntry and DependencyDiagnostic must remain trivially copyable");

static_assert(std::is_copy_constructible_v<ReadLease> && std::is_move_constructible_v<ReadLease> &&
                  !std::is_trivially_copyable_v<ReadLease>,
              "ReadLease RAII ownership invariant");
static_assert(!std::is_copy_constructible_v<AssetManager> && !std::is_copy_assignable_v<AssetManager> &&
                  !std::is_move_constructible_v<AssetManager> && !std::is_move_assignable_v<AssetManager>,
              "AssetManager must be non-copyable and non-movable");
static_assert(!std::is_copy_constructible_v<Manifest> && !std::is_copy_assignable_v<Manifest> &&
                  std::is_move_constructible_v<Manifest> && std::is_move_assignable_v<Manifest>,
              "Manifest must be move-only");

static_assert(AssetManager::kCapacity == 4096u && AssetManager::kMaxReadersPerLoad == 16u &&
                  AssetManager::ResidencyBreakdown::kCategoryCount == kAssetTypeCount &&
                  DependencyDiagnostic::kMaxChain == 64u,
              "Asset core capacity constants invariant");

} // namespace nova::asset
