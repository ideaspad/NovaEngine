// GPU texture hydration bridge moved to header-only texture_hydrator.hpp / hydration.hpp
// so nova_asset core has zero compile or link dependency on nova_rhi (RFC-0012 Pillar 4 / G05).
//
// This translation unit is intentionally excluded from libnova_asset.a (CMakeLists.txt) and
// serves as a standalone compile-time ABI, ownership, and zero-STL (ADR-0012) contract check
// for the header-only GPU texture hydration bridge (texture_hydrator.hpp / hydration.hpp).

#include "hydration.hpp"

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace nova::asset {
namespace {

static_assert(std::is_trivially_copyable_v<GpuTexturePair> && std::is_standard_layout_v<GpuTexturePair> &&
                  sizeof(GpuTexturePair) == 16u && alignof(GpuTexturePair) == alignof(uint64_t),
              "GpuTexturePair ABI layout invariant");
static_assert(std::is_trivially_copyable_v<TextureVisual> && std::is_standard_layout_v<TextureVisual>,
              "TextureVisual ABI invariant");
static_assert(std::is_trivially_copyable_v<VisualRequest> && std::is_standard_layout_v<VisualRequest>,
              "VisualRequest ABI invariant");
static_assert(std::is_trivially_copyable_v<UploadTicket> && std::is_standard_layout_v<UploadTicket>,
              "UploadTicket ABI invariant");
static_assert(std::is_trivially_copyable_v<HydrationBudget> && std::is_standard_layout_v<HydrationBudget> &&
                  sizeof(HydrationBudget) == 16u && alignof(HydrationBudget) == alignof(uint64_t),
              "HydrationBudget ABI layout invariant");
static_assert(std::is_trivially_copyable_v<HydrationStats> && std::is_standard_layout_v<HydrationStats>,
              "HydrationStats ABI invariant");
static_assert(!std::is_copy_constructible_v<TextureHydrator> && !std::is_copy_assignable_v<TextureHydrator> &&
                  !std::is_move_constructible_v<TextureHydrator> && !std::is_move_assignable_v<TextureHydrator>,
              "TextureHydrator must be non-copyable and non-movable");
static_assert(!std::is_copy_constructible_v<Hydration> && !std::is_copy_assignable_v<Hydration> &&
                  !std::is_move_constructible_v<Hydration> && !std::is_move_assignable_v<Hydration>,
              "Hydration must be non-copyable and non-movable");

constexpr HydrationBudget kDefaultHydrationBudget{};
static_assert(kDefaultHydrationBudget.frameUploadBytes == UINT64_MAX &&
                  kDefaultHydrationBudget.gpuResidencyBytes == UINT64_MAX,
              "HydrationBudget defaults must be unbounded");

} // namespace
} // namespace nova::asset
