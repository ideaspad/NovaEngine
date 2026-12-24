#pragma once

#include "asset_manager.hpp"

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
    Manifest() noexcept = default;
    Manifest(const Manifest&) = delete;
    Manifest& operator=(const Manifest&) = delete;
    Manifest(Manifest&& other) noexcept;
    Manifest& operator=(Manifest&& other) noexcept;

    [[nodiscard]] static Result<Manifest> Parse(AllocatorContext allocator, StringView json,
                                                bool layoutAvailable = false,
                                                DependencyDiagnostic* diagnostic = nullptr);
    StringView GameId() const {
        return m_gameId;
    }
    StringView EntryScript() const {
        return m_script;
    }
    StringView InitialScene() const {
        return m_scene;
    }
    Span<const BundleEntry> Entries() const {
        return m_entries.AsSpan();
    }
    Span<const uint32_t> Closure() const {
        const size_t count = m_required <= m_order.Size() ? m_required : m_order.Size();
        return {m_order.Data(), count};
    }
    const BundleEntry* Find(AssetGUID guid) const;
    [[nodiscard]] Result<String> SaveKey(AllocatorContext allocator, StringView key) const;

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
} // namespace nova::asset
