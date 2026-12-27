#include "catalog.hpp"

namespace nova::resources::detail {
namespace {
bool InPackage(const Entry& entry, File file, uint64_t start, uint64_t end) noexcept {
    return entry.pack == file && entry.offset >= start && entry.offset <= end && entry.bytes != 0 &&
           entry.bytes <= kMaxBlock && entry.bytes <= end - entry.offset;
}

uint8_t TargetCode(Target target) noexcept {
    switch (target) {
    case Target::Windows:
        return 1;
    case Target::Web:
        return 2;
    case Target::Android:
        return 3;
    case Target::Ios:
        return 4;
    case Target::None:
    default:
        return 0;
    }
}

// The first pass must cover exactly the packed index, without holes or overlapping ranges.
Result CheckOrder(const Directory& directory, File file, const Package& pack) noexcept {
    const Range order = pack.order;
    if (order.first > directory.packed.Size() || order.count > directory.packed.Size() - order.first ||
        order.count > kMaxAssets) {
        return Fail(Status::Invalid, Fault::Pack, file);
    }
    uint64_t next = kPackHeader;
    for (uint32_t i = 0; i < order.count; ++i) {
        const uint32_t index = directory.packed[order.first + i];
        if (index >= directory.entries.Size()) {
            return Fail(Status::Invalid, Fault::Pack, file, 0, next);
        }
        const Entry& entry = directory.entries[index];
        if (entry.offset != next || !InPackage(entry, file, next, pack.bytes)) {
            return Fail(Status::Invalid, Fault::Pack, file, entry.guid, next);
        }
        next += entry.bytes;
    }
    if (next != pack.bytes) {
        return Fail(Status::Invalid, Fault::Pack, file, 0, next);
    }
    return {};
}

Result ReadHeader(const Directory& directory, File file, uint64_t job, uint32_t count, HashStream& hash,
                  IoStats& io) noexcept {
    static_assert(kPackHeader == 80);
    uint8_t header[kPackHeader];
    const Result read = Fetch(directory.source, file, job, 0, header, kPackHeader, io);
    if (read.status != Status::Ok) {
        return read;
    }

    const uint8_t targetCode = TargetCode(directory.info.target);
    if (!targetCode) {
        return Fail(Status::Invalid, Fault::Argument, file);
    }

    // NPK1 v1 encodes a little-endian count, four reserved zero bytes and two independent pins.
    uint8_t expected[kPackHeader] = {'N', 'P', 'K', '1', 1, 0};
    expected[6] = targetCode;
    expected[7] = file == File::Startup ? 1 : 2;
    for (uint32_t i = 0; i < 4; ++i) {
        expected[8 + i] = static_cast<uint8_t>(count >> (8 * i));
    }
    for (uint32_t i = 0; i < 32; ++i) {
        expected[16 + i] = directory.info.compatibility.bytes[i];
        expected[48 + i] = directory.binding.bytes[i];
    }
    for (uint32_t i = 0; i < kPackHeader; ++i) {
        if (header[i] != expected[i]) {
            return Fail(Status::Invalid, Fault::Pack, file, 0, i);
        }
    }
    hash.Update(header, kPackHeader);
    return {};
}

// Adjacent unrequested blocks share reads. Only retained blocks need their own payload storage.
Result HashRange(const Source& source, File file, uint64_t job, uint64_t start, uint64_t end, HashStream& hash,
                 IoStats& io) noexcept {
    constexpr uint32_t kChunk = 4096;
    uint8_t scratch[kChunk];
    while (start < end) {
        const uint64_t remaining = end - start;
        const uint32_t count = remaining < kChunk ? static_cast<uint32_t>(remaining) : kChunk;
        const Result read = Fetch(source, file, job, start, scratch, count, io);
        if (read.status != Status::Ok) {
            return read;
        }
        hash.Update(scratch, count);
        start += count;
    }
    return {};
}
} // namespace

Result ReadPackage(const Directory& directory, File file, uint64_t job, const Output* outputs, uint32_t count,
                   bool verified, IoStats& io) noexcept {
    if ((file != File::Startup && file != File::OnDemand) || (count && !outputs) ||
        !TargetCode(directory.info.target)) {
        return Fail(Status::Invalid, Fault::Argument, file);
    }
    const Package& pack = file == File::Startup ? directory.startup : directory.onDemand;
    if (count > pack.order.count || (!verified && file == File::Startup && count != pack.order.count)) {
        return Fail(Status::Invalid, Fault::Argument, file);
    }
    if (file == File::OnDemand && !pack.order.count && !pack.bytes) {
        return {};
    }

    uint64_t bytes = 0;
    const Result size = Size(directory.source, file, bytes);
    if (size.status != Status::Ok) {
        return size;
    }
    if (bytes < pack.bytes) {
        return Fail(Status::Invalid, Fault::Truncated, file, 0, bytes, pack.bytes - bytes);
    }
    if (bytes > pack.bytes) {
        return Fail(Status::Invalid, Fault::Trailing, file, 0, pack.bytes);
    }

    // A verified immutable source allows a direct range lookup after eviction.
    HashStream hash;
    if (!verified) {
        const Result order = CheckOrder(directory, file, pack);
        if (order.status != Status::Ok) {
            return order;
        }
        const Result header = ReadHeader(directory, file, job, pack.order.count, hash, io);
        if (header.status != Status::Ok) {
            return header;
        }
    }

    uint64_t next = kPackHeader;
    for (uint32_t i = 0; i < count; ++i) {
        const Output& output = outputs[i];
        if (!output.data || output.entry >= directory.entries.Size()) {
            return Fail(Status::Invalid, Fault::Argument, file);
        }
        const Entry& entry = directory.entries[output.entry];
        if (!InPackage(entry, file, next, pack.bytes)) {
            return Fail(Status::Invalid, Fault::Pack, file, entry.guid, entry.offset);
        }
        if (!verified && next < entry.offset) {
            const Result gap = HashRange(directory.source, file, job, next, entry.offset, hash, io);
            if (gap.status != Status::Ok) {
                return gap;
            }
        }
        Result read = Fetch(directory.source, file, job, entry.offset, output.data, entry.bytes, io);
        if (read.status != Status::Ok) {
            read.guid = entry.guid;
            return read;
        }
        const Result block = ValidateBlock(directory, output.entry, output.data, entry.bytes);
        if (block.status != Status::Ok) {
            return block;
        }
        if (!verified) {
            hash.Update(output.data, entry.bytes);
        }
        next = entry.offset + entry.bytes;
    }
    if (!verified) {
        if (next < pack.bytes) {
            const Result tail = HashRange(directory.source, file, job, next, pack.bytes, hash, io);
            if (tail.status != Status::Ok) {
                return tail;
            }
        }
        if (hash.Finish() != pack.hash) {
            return Fail(Status::Invalid, Fault::Digest, file);
        }
    }
    return {};
}
} // namespace nova::resources::detail
