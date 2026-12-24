#pragma once

#include <type_traits>

#include "device/rhi_types.hpp"
#if NOVA_RHI_ENABLE_TEST_HOOKS
#include "backends/null/null_device.hpp"
#endif
#include "binding/binding.hpp"
#include "binding/pipeline.hpp"
#include "binding/pipeline_cache.hpp"
#include "commands/command_encoder.hpp"
#include "commands/command_stream.hpp"
#include "device/backend_index.hpp"
#include "device/device.hpp"
#include "device/device_base.hpp"
#include "device/device_factory.hpp"
#include "device/frame_preflight.hpp"
#include "device/handles.hpp"
#include "device/release_owner.hpp"
#include "device/resource_table.hpp"
#include "device/surface.hpp"
#include "resources/deferred_deletion.hpp"
#include "resources/descriptors.hpp"
#include "resources/format.hpp"
#include "resources/upload_ring.hpp"
#include "sync/barrier_compiler.hpp"
#include "sync/resource_state.hpp"
#include "sync/tracker.hpp"

namespace nova::rhi {

inline constexpr u32 kRhiUmbrellaApiVersion = 1u;

// Cross-header public RHI umbrella ABI / ownership invariants.
static_assert(NOVA_RHI_ENABLE_TEST_HOOKS == 0 || NOVA_RHI_ENABLE_TEST_HOOKS == 1,
              "NOVA_RHI_ENABLE_TEST_HOOKS must be a boolean 0/1 macro");
static_assert(kMaxRenderPassColorAttachments == kDefaultMaxColorAttachments,
              "RenderPass color attachment cap must match RHI default limit");
static_assert(kMaxFramesInFlight >= 2u, "RHI must support at least double buffering");
static_assert(sizeof(BufferHandle) == 8u && sizeof(TextureHandle) == 8u && sizeof(TextureViewHandle) == 8u &&
                      sizeof(SamplerHandle) == 8u && sizeof(ShaderModuleHandle) == 8u &&
                      sizeof(BindGroupLayoutHandle) == 8u && sizeof(BindGroupHandle) == 8u &&
                      sizeof(PipelineLayoutHandle) == 8u && sizeof(RenderPipelineHandle) == 8u &&
                      sizeof(FenceHandle) == 8u && sizeof(SwapchainHandle) == 8u,
              "All RHI resource handles must remain 64-bit packed generational values");
static_assert(std::is_abstract_v<IDevice> && std::has_virtual_destructor_v<IDevice>,
              "IDevice must remain a polymorphic interface with a virtual destructor");
static_assert(std::is_base_of_v<IDevice, DeviceBase>, "DeviceBase must derive from IDevice");
#if NOVA_RHI_ENABLE_TEST_HOOKS
static_assert(std::is_base_of_v<DeviceBase, NullDevice>, "NullDevice must derive from DeviceBase");
#endif
static_assert(std::is_trivially_copyable_v<SubmissionToken> && std::is_standard_layout_v<SubmissionToken>,
              "SubmissionToken must remain trivially copyable and standard layout");
static_assert(!std::is_copy_constructible_v<CommandStream> && !std::is_copy_constructible_v<CommandEncoder> &&
                      !std::is_copy_constructible_v<ResourceStateTracker>,
              "Stateful RHI recording and tracking owners must be non-copyable");

} // namespace nova::rhi
