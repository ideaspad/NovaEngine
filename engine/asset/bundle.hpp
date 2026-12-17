#pragma once
#include "hydration.hpp"
#include "world/world.hpp"

namespace nova::asset {
struct BundleEntry {
    AssetKey key{};
    StringView path;
    AssetGUID dependencies[16]{};
    uint32_t dependencyCount = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool preload = false;
};
struct DependencyDiagnostic {
    static constexpr uint32_t kMaxChain = 64;
    AssetGUID chain[kMaxChain]{};
    uint32_t count = 0;
    bool truncated = false;
    AssetGUID ownerGuid = 0;
    AssetGUID missingGuid = 0;
};
// Owns its JSON bytes. Entries and closure are borrowed until destruction.
// Development source manifest v1, canonical res:// paths and GUID dependencies.
class Manifest {
public:
    [[nodiscard]] static Result<Manifest> Parse(AllocatorContext allocator, StringView json,
                                                bool layoutAvailable = false,
                                                DependencyDiagnostic* diagnostic = nullptr);
    StringView GameId() const {
        return m_gameId;
    }
    Span<const BundleEntry> Entries() const {
        return m_entries.AsSpan();
    }
    Span<const uint32_t> Closure() const {
        return {m_order.Data(), m_required};
    }
    const BundleEntry* Find(AssetGUID guid) const;

private:
    friend class ManifestReader;
    Result<void> Resolve(DependencyDiagnostic* diagnostic);
    String m_text;
    StringView m_gameId;
    StringView m_script;
    StringView m_scene;
    Array<BundleEntry> m_entries;
    FlatHashMap<AssetGUID, uint32_t> m_byGuid;
    Array<uint32_t> m_order;
    uint32_t m_required = 0;
};

class Mount {
public:
    Mount(AllocatorContext allocator, Domain domain, Manifest&& manifest)
        : m_manifest(std::move(manifest)), m_world(domain.world, allocator), m_assets(allocator, domain),
          m_visual(allocator, m_assets), m_bindings(allocator) {}
    const Manifest& Registry() const {
        return m_manifest;
    }
    SceneWorld& World() {
        return m_world;
    }
    AssetManager& Assets() {
        return m_assets;
    }
    Hydration& Visual() {
        return m_visual;
    }
    [[nodiscard]] Result<String> SaveKey(AllocatorContext allocator, StringView key) const;
    const ReadLease* Binding(AssetGUID guid) const;

private:
    friend class BundleRuntime;
    Manifest m_manifest;
    SceneWorld m_world;
    AssetManager m_assets;
    Hydration m_visual;
    Array<ReadLease> m_bindings;
};

struct Binder {
    void* context = nullptr;
    Result<ReadLease> (*bind)(void*, Mount&, const BundleEntry&) = nullptr;
    Result<void> (*finalize)(void*, Mount&) = nullptr;
};
// Owner thread only. Callbacks only mutate the candidate and must not retain
// its address or reenter this transaction. Active() is borrowed until commit.
// Route late IO through Complete instead of holding pointers to retired mounts.
class BundleRuntime {
public:
    BundleRuntime(AllocatorContext allocator, uint64_t session) : m_allocator(allocator), m_session(session) {}
    Mount* Active() const {
        return m_active.Get();
    }
    [[nodiscard]] Result<void> Prepare(StringView json, bool layoutAvailable = false);
    [[nodiscard]] Result<void> Bind(Binder binder);
    [[nodiscard]] Result<void> AtomicCommit();
    [[nodiscard]] Result<void> Complete(LoadTicket ticket, Span<const uint8_t> bytes);
    void Rollback();

private:
    AllocatorContext m_allocator;
    uint64_t m_session = 0;
    Unique<Mount> m_active;
    Unique<Mount> m_candidate;
    bool m_bound = false;
    bool m_binding = false;
};
} // namespace nova::asset
