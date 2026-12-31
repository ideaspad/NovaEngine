#pragma once
#include <nova/world_resources.hpp>

namespace nova::world {

struct Store;
struct WorldRef {
    RuntimeToken runtime{};
    uint64_t store = 0;
    uint32_t slot = 0;
    uint32_t generation = 0;
    constexpr bool operator==(const WorldRef&) const noexcept = default;
};
struct CollectionRef {
    WorldRef world{};
    uint32_t slot = 0;
    uint32_t generation = 0;
    constexpr bool operator==(const CollectionRef&) const noexcept = default;
};
struct EntityRef {
    WorldRef world{};
    uint32_t slot = 0;
    uint32_t generation = 0;
    constexpr bool operator==(const EntityRef&) const noexcept = default;
};
struct ComponentRef {
    EntityRef entity{};
    uint64_t type = 0;
    uint32_t slot = 0;
    uint32_t generation = 0;
    constexpr bool operator==(const ComponentRef&) const noexcept = default;
};

enum class Reason : uint32_t {
    None, WrongRuntime, WrongWorld, StaleRuntime, StaleWorld, StaleEntity, StaleComponent, StaleCollection, StaleEdit,
    StaleSnapshot, Missing, Busy, Cycle, Singular, Ambiguous, Duplicate, Field, Resource, Capacity
};
struct Outcome {
    Status status = Status::Ok;
    Reason reason = Reason::None;
    uint32_t index = UINT32_MAX;
    uint64_t field = 0;
    // The applicable existing identity or prefix. New draft slots are private
    // to the failed edit and can be reused, so only the published prefix is set.
    ComponentRef origin{};
};

struct Edit {
    WorldRef world{};
    uint64_t serial = 0;
    constexpr bool operator==(const Edit&) const noexcept = default;
};
enum class Kind : uint32_t { None, Collection, Entity, Component };
struct Draft {
    Edit edit{};
    Kind kind = Kind::None;
    uint32_t index = 0;
    constexpr bool operator==(const Draft&) const noexcept = default;
};
// Select a live reference or a draft in this edit. An empty owner selects
// the World and an empty parent selects the root.
struct EntityTarget { EntityRef ref{}; Draft draft{}; };
struct CollectionTarget { CollectionRef ref{}; Draft draft{}; };
struct Published { Draft draft{}; CollectionRef collection{}; EntityRef entity{}; ComponentRef component{}; };

struct Matrix {
    float m00 = 1; float m01 = 0; float m02 = 0;
    float m10 = 0; float m11 = 1; float m12 = 0;
};
struct Origin {
    uint64_t root = 0;
    uint64_t asset = 0;
    uint64_t node = 0;
    const uint64_t* sites = nullptr;
    uint32_t siteCount = 0;
};
struct EntityDesc { CollectionTarget owner{}; EntityTarget parent{}; Matrix local{}; Origin origin{}; };
enum class ParentMode : uint32_t { KeepLocal, KeepWorld };
enum class FieldKind : uint32_t { Float32, Texture, Entity, UInt32 };
// The tag selects exactly one value. UInt32 uses integer throughout creation,
// overrides and readback. It never passes through the floating-point member.
// Entity fields are weak references. After target removal, a provider may
// preserve the same reference in an unchanged field. Explicit writes still
// require a live target or an entity draft from the current edit.
struct Field {
    uint64_t id = 0;
    FieldKind kind = FieldKind::Float32;
    float scalar = 0;
    TextureKey texture{};
    EntityTarget target{};
    uint32_t integer = 0;
};
struct ComponentDesc {
    EntityTarget entity{};
    uint64_t type = 0;
    uint64_t localId = 0;
    const Field* fields = nullptr;
    uint32_t fieldCount = 0;
};

// Prepare a distinct private object. Previous is borrowed unchanged during
// updates. Creates supply the complete definition and updates supply deltas.
// The provider unwinds a failed prepare. The World retires each successful one.
// Read returns immutable, fully resolved fields borrowed until retire.
struct TypeOps {
    uint64_t type = 0;
    bool multiple = false;
    void* context = nullptr;
    Status (*prepare)(void*, const void* previous, const Field*, uint32_t, void*& fresh,
                      uint64_t& failedField) noexcept = nullptr;
    Status (*read)(void*, const void*, const Field*&, uint32_t&) noexcept = nullptr;
    void (*retire)(void*, void*) noexcept = nullptr;
};
// One stable configuration per Runtime, kept alive through service cleanup.
// Keep provider contexts valid until Stopped. Resources may be omitted for
// projects without texture fields. Use only on the Runtime owner thread.
struct ServiceConfig {
    const TypeOps* types = nullptr;
    uint32_t typeCount = 0;
    Resources resources{};
    Store* store = nullptr; // Set by service start, cleared by cleanup.
};
[[nodiscard]] Status WorldService(void* config, RuntimeToken runtime, Stage stage, bool& owns) noexcept;

struct WorldInfo {
    uint32_t collections = 0;
    uint32_t entities = 0;
    uint32_t components = 0;
    uint64_t revision = 0;
    uint64_t advances = 0;
};
struct EntityView { EntityRef ref{}; CollectionRef owner{}; EntityRef parent{}; Matrix local{}; Matrix world{}; Origin origin{}; };
struct BoundField { uint64_t field = 0; Binding binding{}; };
struct ComponentView {
    ComponentRef ref{};
    uint64_t localId = 0;
    const Field* fields = nullptr;
    uint32_t fieldCount = 0;
    const BoundField* bindings = nullptr;
    uint32_t bindingCount = 0;
};
struct Snapshot { WorldRef world{}; uint64_t serial = 0; };
struct SnapshotView {
    WorldInfo info{};
    const EntityView* entities = nullptr;
    const ComponentView* components = nullptr;
};

[[nodiscard]] Outcome OpenWorld(Store&, WorldRef&) noexcept;
[[nodiscard]] Outcome CloseWorld(Store&, WorldRef) noexcept;
[[nodiscard]] Outcome QueryWorld(Store&, WorldRef, WorldInfo&) noexcept;
// A World admits one edit at a time. Staging copies fields and site chains.
// No changes are visible until Commit. Stage operations can be retried.
[[nodiscard]] Outcome Begin(Store&, WorldRef, Edit&) noexcept;
[[nodiscard]] Outcome StageCollection(Store&, Edit, uint64_t asset, Draft&) noexcept;
[[nodiscard]] Outcome StageEntity(Store&, Edit, const EntityDesc&, Draft&) noexcept;
[[nodiscard]] Outcome StageComponent(Store&, Edit, const ComponentDesc&, Draft&) noexcept;
[[nodiscard]] Outcome StageParent(Store&, Edit, EntityTarget child, EntityTarget parent, ParentMode) noexcept;
// Replace a live or draft entity's local matrix in command order. Commit
// rejects non-finite matrices and publishes descendant transforms atomically.
[[nodiscard]] Outcome StageTransform(Store&, Edit, EntityTarget target, Matrix local) noexcept;
[[nodiscard]] Outcome StageField(Store&, Edit, ComponentRef, const Field&) noexcept;
[[nodiscard]] Outcome StageRemove(Store&, Edit, ComponentRef) noexcept;
[[nodiscard]] Outcome StageRemove(Store&, Edit, EntityRef) noexcept;
[[nodiscard]] Outcome StageUnload(Store&, Edit, CollectionRef) noexcept;
// Published entries correspond to creates in Draft.index order. Insufficient
// output capacity writes only required. Retry after Capacity or Busy. Discard
// a semantically rejected edit. Outcome.index is the zero-based command index.
[[nodiscard]] Outcome Commit(Store&, Edit, Published*, uint32_t capacity, uint32_t& required) noexcept;
[[nodiscard]] Outcome Discard(Store&, Edit) noexcept;

// Live views borrow immutable data until the next successful commit, resource
// rebind or close. Reacquire a component view after a resource switch.
[[nodiscard]] Outcome ReadEntity(Store&, EntityRef, EntityView&) noexcept;
[[nodiscard]] Outcome ReadComponent(Store&, ComponentRef, ComponentView&) noexcept;
[[nodiscard]] Outcome FindSingle(Store&, EntityRef, uint64_t type, ComponentRef&) noexcept;
[[nodiscard]] Outcome ListComponents(Store&, EntityRef, uint64_t type, ComponentRef*, uint32_t capacity,
                                     uint32_t& required) noexcept;
// A snapshot owns an immutable copy including retained resource leases.
// Views keep their captured version across resource switches and World close
// until ReleaseSnapshot. Return snapshots even during shutdown so the owning
// Runtime can complete its drain.
[[nodiscard]] Outcome Capture(Store&, WorldRef, Snapshot&) noexcept;
[[nodiscard]] Outcome ReadSnapshot(Store&, Snapshot, SnapshotView&) noexcept;
[[nodiscard]] Outcome ReleaseSnapshot(Store&, Snapshot) noexcept;
using BindingVisitor = Status (*)(void*, ComponentRef, const BoundField&) noexcept;
// Synchronous callbacks borrow each live binding. Structural operations
// return Busy while the traversal runs. Success writes the count visited.
[[nodiscard]] Outcome VisitBindings(Store&, void* context, BindingVisitor, uint64_t& coverage) noexcept;
[[nodiscard]] Outcome Advance(Store&, WorldRef, uint64_t deltaNs) noexcept;

namespace detail {

// The WorldResources bridge records every live binding in VisitBindings order.
struct BindingRow {
    ComponentRef component{};
    uint64_t field = 0;
    Binding binding{};
};

class BindingExchange final {
    friend struct BindingPublisher;
    [[nodiscard]] static Outcome Rebind(Store&, const Resources& owner, const Version& baseline, const Version& target,
                                        const BindingRow* rows, uint32_t count) noexcept;
};

} // namespace detail
} // namespace nova::world
