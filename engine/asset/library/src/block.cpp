#include "catalog.hpp"

namespace nova::resources::detail {
namespace {

static_assert(static_cast<uint32_t>(Kind::Texture) == 1 && static_cast<uint32_t>(Kind::Prefab) == 2 &&
              static_cast<uint32_t>(Kind::Float32) == 3 && static_cast<uint32_t>(Kind::UInt32) == 4);

// Compare the canonical little-endian representation in place. No offset or
// count read from the block is used to address either table.
struct Block {
    const uint8_t* data;
    uint32_t size;
    uint32_t pos = 0;

    bool Little(uint64_t value, uint32_t bytes) noexcept {
        if (bytes > size - pos) {
            return false;
        }
        for (uint32_t i = 0; i < bytes; ++i) {
            if (data[pos] != static_cast<uint8_t>(value)) {
                return false;
            }
            ++pos;
            value >>= 8;
        }
        return true;
    }
};

bool InBounds(Range range, size_t size) noexcept {
    return range.first <= size && range.count <= size - range.first;
}

bool Texture(Block& block, const Directory& directory, const Entry& entry) noexcept {
    const uint64_t pixels = static_cast<uint64_t>(entry.width) * entry.height;
    if (!pixels || pixels > kMaxBlock / 4 || !InBounds(entry.slices, directory.slices.Size()) ||
        !block.Little(entry.width, 4) || !block.Little(entry.height, 4) || !block.Little(entry.slices.count, 4) ||
        !block.Little(pixels * 4, 4)) {
        return false;
    }
    for (uint32_t i = 0; i < entry.slices.count; ++i) {
        const Slice& slice = directory.slices[entry.slices.first + i];
        if (!block.Little(slice.localId, 8) || !block.Little(slice.x, 4) || !block.Little(slice.y, 4) ||
            !block.Little(slice.width, 4) || !block.Little(slice.height, 4)) {
            return false;
        }
    }
    // RGBA8 bytes are covered by the block digest. Only an odd pixel count
    // needs a four-byte zero pad to reach the next eight-byte boundary.
    const uint32_t payload = static_cast<uint32_t>(pixels * 4);
    if (payload > block.size - block.pos) {
        return false;
    }
    block.pos += payload;
    return block.Little(0, payload % 8);
}

// Directory ranges are global. NBL1 numbers rows from zero in each prefab.
bool Include(Range& rows, Range next, size_t limit) noexcept {
    if (!InBounds(next, limit)) {
        return false;
    }
    if (!rows.count) {
        rows.first = next.first;
    }
    if (next.first != rows.first + rows.count) {
        return false;
    }
    rows.count += next.count;
    return true;
}

bool Field(Block& block, const FieldSpec& field, const Key& key) noexcept {
    const bool reference = field.kind == Kind::Texture || field.kind == Kind::Prefab;
    if (reference) {
        if (!key.guid || key.type != field.kind || key.variant || key.hasLocalId > 1 ||
            (!key.hasLocalId && key.localId)) {
            return false;
        }
    } else if ((field.kind != Kind::Float32 && field.kind != Kind::UInt32) || key != Key{}) {
        return false;
    }
    // Compare scalar bit patterns as integers, including the upper zero word.
    const uint64_t value = reference ? key.localId : field.bits;
    return block.Little(field.id, 8) && block.Little(key.guid, 8) && block.Little(value, 8) &&
           block.Little(static_cast<uint32_t>(field.kind), 1) && block.Little(key.hasLocalId, 1) && block.Little(0, 6);
}

bool Prefab(Block& block, const Directory& directory, const Entry& entry) noexcept {
    const Range nodes = entry.nodes;
    if (!InBounds(nodes, directory.nodes.Size())) {
        return false;
    }
    Range components{};
    for (uint32_t i = 0; i < nodes.count; ++i) {
        const Range rows = directory.nodes[nodes.first + i].components;
        if (!rows.count || !Include(components, rows, directory.components.Size())) {
            return false;
        }
    }
    Range fields{};
    for (uint32_t i = 0; i < components.count; ++i) {
        const Range rows = directory.components[components.first + i].fields;
        if (!Include(fields, rows, directory.fields.Size())) {
            return false;
        }
    }
    if (!InBounds(fields, directory.references.Size()) || !block.Little(nodes.count, 4) ||
        !block.Little(components.count, 4) || !block.Little(fields.count, 4) || !block.Little(0, 4)) {
        return false;
    }
    for (uint32_t i = 0; i < nodes.count; ++i) {
        const Node& node = directory.nodes[nodes.first + i];
        if (!block.Little(node.localId, 8) || !block.Little(node.components.first - components.first, 4) ||
            !block.Little(node.components.count, 4)) {
            return false;
        }
    }
    uint32_t first = 0;
    for (uint32_t i = 0; i < components.count; ++i) {
        const Component& component = directory.components[components.first + i];
        if (!block.Little(component.type, 8) || !block.Little(first, 4) || !block.Little(component.fields.count, 4)) {
            return false;
        }
        first += component.fields.count;
    }
    for (uint32_t i = 0; i < fields.count; ++i) {
        const uint32_t index = fields.first + i;
        if (!Field(block, directory.fields[index], directory.references[index])) {
            return false;
        }
    }
    return true;
}
} // namespace

Result ValidateBlock(const Directory& directory, uint32_t index, const uint8_t* data, uint32_t bytes) noexcept {
    if (index >= directory.entries.Size() || !data) {
        return Fail(Status::Invalid, Fault::Argument);
    }
    const Entry& entry = directory.entries[index];
    if (bytes != entry.bytes || bytes < 40 || bytes > kMaxBlock || bytes % 8 || !entry.guid ||
        (entry.type != Kind::Texture && entry.type != Kind::Prefab)) {
        return Fail(Status::Invalid, Fault::Block, entry.pack, entry.guid, entry.offset);
    }
    Block block{data, bytes};
    constexpr uint32_t kMagic = 0x314c424e; // NBL1
    if (!block.Little(kMagic, 4) || !block.Little(1, 2) || !block.Little(static_cast<uint32_t>(entry.type), 1) ||
        !block.Little(0, 1) || !block.Little(entry.guid, 8) || !block.Little(bytes, 4) || !block.Little(0, 4) ||
        !(entry.type == Kind::Texture ? Texture(block, directory, entry) : Prefab(block, directory, entry)) ||
        block.pos != bytes) {
        return Fail(Status::Invalid, Fault::Block, entry.pack, entry.guid, entry.offset + block.pos);
    }
    if (Hash(data, bytes) != entry.hash) {
        return Fail(Status::Invalid, Fault::Digest, entry.pack, entry.guid, entry.offset);
    }
    return {};
}
} // namespace nova::resources::detail
