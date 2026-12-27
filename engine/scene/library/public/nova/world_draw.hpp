#pragma once
#include <nova/frame.hpp>
#include <nova/world.hpp>

namespace nova::world {

enum class DrawOrder : uint32_t { Painter, TransparentDepth };

// Sort by canvasOrder, canvasCreation, canvas, sortingLayer, zIndex and
// groupOrder. A group declares one mode. Painter preserves declaration order.
// TransparentDepth sorts from far (1) to near (0), breaking ties by that order.
struct DrawGroup {
    uint64_t canvas = 1;
    int32_t canvasOrder = 0;
    uint64_t canvasCreation = 1;
    int32_t sortingLayer = 0;
    int32_t zIndex = 0;
    int32_t groupOrder = 0;
    DrawOrder mode = DrawOrder::Painter;
};

struct DrawStyle {
    uint64_t tag = 0;            // Optional project identity. Never a sort key.
    uint32_t rgba = 0xffffffffu; // 0xRRGGBBAA, independent of component opacity.
    float depth = 0;
};

// Direct records need no World. A batch kept across calls owns its input
// storage and a live lease for each referenced binding until the final use.
struct DirectDraw {
    Matrix transform{};
    Binding texture{};
    DrawStyle style{};
};

// Resolve from this immutable snapshot, including its world matrix and
// retained texture. A zero opacityField selects 1, otherwise read a float in [0,1].
struct SceneDraw {
    Snapshot snapshot{};
    ComponentRef component{};
    uint64_t textureField = 0;
    uint64_t opacityField = 0;
    DrawStyle style{};
};

// Either one scene lookup, or a nonempty array of direct instances in declaration order.
struct DrawSpan {
    DrawGroup group{};
    SceneDraw scene{};
    const DirectDraw* direct = nullptr;
    uint32_t count = 0;
};

// Nonzero viewport, target and targetGeneration plus pass identify a partition.
// Supply one or more spans. Different partitions never merge. Texture slots
// are 1, 2, 4 or 8. Capacity applies to the expanded record count.
struct DrawView {
    uint64_t viewport = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    uint32_t pass = 0;
    const DrawSpan* spans = nullptr;
    uint32_t spanCount = 0;
    uint32_t textureSlots = 1;
    uint32_t maxRecords = UINT32_MAX;
};

// One or more partitions in presentation order. Supply the frame token saved
// by the game, nonempty build identity, selected version and nonzero submission.
struct DrawRequest {
    FrameToken frame{};
    uint8_t buildId[32]{};
    Version version{};
    uint64_t submission = 0;
    const DrawView* views = nullptr;
    uint32_t viewCount = 0;
};

// stableOrder starts at 1 in each partition, advancing once per expanded
// record. span and item refer to the original request. Direct records have
// empty scene identities. The receiver must copy any origin sites it keeps.
struct DrawRecord {
    DrawGroup group{};
    DrawStyle style{};
    Matrix transform{};
    float opacity = 1;
    Binding texture{};
    TextureView image{};
    uint64_t stableOrder = 0;
    uint32_t textureSlot = 0;
    uint32_t span = 0;
    uint32_t item = 0;
    Snapshot snapshot{};
    ComponentRef component{};
    uint64_t localId = 0;
    uint64_t textureField = 0;
    Origin origin{};
};

// All array offsets are zero-based and frame-relative. A run covers adjacent
// records in one group. Texture slots are assigned in order of first use.
struct DrawRun {
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t slotCount = 0;
};

struct DrawPartition {
    uint64_t viewport = 0;
    uint64_t target = 0;
    uint64_t targetGeneration = 0;
    uint32_t pass = 0;
    uint32_t first = 0;
    uint32_t count = 0;
    uint32_t firstRun = 0;
    uint32_t runCount = 0;
};

struct DrawFrame {
    FrameToken frame{};
    uint8_t buildId[32]{};
    Version version{};
    uint64_t submission = 0;
    const DrawPartition* views = nullptr;
    uint32_t viewCount = 0;
    const DrawRecord* records = nullptr;
    uint32_t recordCount = 0;
    const DrawRun* runs = nullptr;
    uint32_t runCount = 0;
};

// Error coordinates are zero-based. UINT32_MAX means not applicable.
// records and runs are published only when the complete submission succeeds.
struct DrawResult {
    Outcome outcome{};
    uint32_t view = UINT32_MAX;
    uint32_t span = UINT32_MAX;
    uint32_t item = UINT32_MAX;
    uint32_t records = 0;
    uint32_t runs = 0;
};

// Call from FrameWork.submit with that callback's frame. The application retains
// input snapshots and direct leases through return. The receiver sees the entire
// immutable frame exactly once after preflight. Its borrowed arrays, textures and
// origin chains expire on return. Only Ok acknowledges the entire frame. A
// failed receiver must leave its prior output intact. To keep a resource
// beyond the call, retain it separately through the originating Resources.
using DrawSink = Status (*)(void*, const DrawFrame&) noexcept;
[[nodiscard]] DrawResult SubmitDraws(Store&, FrameToken current, const DrawRequest&, void* context, DrawSink) noexcept;

} // namespace nova::world
