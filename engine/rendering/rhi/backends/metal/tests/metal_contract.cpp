#include "../metal_contract.hpp"
#include "../metal_device.hpp"

using namespace nova::rhi;
using namespace nova::rhi::metal;

static_assert(FirstPresentation(false, 1.0) == Completion::Pending);
static_assert(FirstPresentation(true, -1.0) == Completion::Pending);
static_assert(FirstPresentation(true, 0.0) == Completion::Fault);
static_assert(FirstPresentation(true, 1.0) == Completion::Ready);

static_assert(CheckCompletion(2, 5, 2, 6, false, 0) == Completion::Pending);
static_assert(CheckCompletion(2, 5, 2, 6, false, 1) == Completion::Ready);
static_assert(CheckCompletion(2, 5, 2, 6, false, -1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 1, 6, false, 1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 2, 7, false, 1) == Completion::Fault);
static_assert(CheckCompletion(2, 5, 2, 5, true, 1) == Completion::Ready);
static_assert(CheckCompletion(2, 5, 2, 6, true, 1) == Completion::Fault);
static_assert(CheckCompletion(2, UINT64_MAX, 2, 0, false, 1) == Completion::Fault);

int main() {
    nova::HeapAllocator heap;
    nova::Array<u64> table(heap.Context());
    u64* first = EnsureSlot(table, 0);
    if (!first) {
        return 6;
    }
    *first = 42;
    if (!EnsureSlot(table, 15) || !EnsureSlot(table, 16) || !EnsureSlot(table, 4095) || EnsureSlot(table, 4096) ||
        table.Size() != 4096 || *table.TryGet(0) != 42) {
        return 7;
    }
    nova::Array<u64> missingAllocator;
    if (EnsureSlot(missingAllocator, 1) || !missingAllocator.IsEmpty()) {
        return 8;
    }
    MetalBindingRemap entries[] = {{0, 0, 0, 1, 2}, {1, 2, 0, 2, 0}, {1, 3, 0, 3, 0}, {2, 0, 0, 1, 3}};
    const nova::Span<const MetalBindingRemap> mapping(entries, 4);
    const Limits limits{};
    if (!ValidMapping(ShaderStage::Vertex, mapping, limits) || ValidMapping(ShaderStage::Fragment, mapping, limits)) {
        return 1;
    }
    entries[0].index = 0;
    entries[3].index = 1;
    if (!ValidMapping(ShaderStage::Fragment, mapping, limits) || ValidMapping(ShaderStage::Vertex, mapping, limits)) {
        return 2;
    }
    const MetalBindingRemap invalid[] = {
        {1, 2, 0, 3, 0}, {1, 3, 0, 3, 16}, {1, 3, 1, 3, 0}, {1, 3, 0, 4, 0}, {3, 3, 0, 3, 0}};
    for (const MetalBindingRemap& entry : invalid) {
        entries[2] = entry;
        if (ValidMapping(ShaderStage::Fragment, mapping, limits)) {
            return 3;
        }
    }
    u8 rows[512] = {11, 22, 33, 44, 1, 2, 3, 4};
    rows[256] = 77;
    rows[263] = 88;
    u8 pixels[16]{};
    if (!Unpack({rows, sizeof(rows)}, {pixels, sizeof(pixels)}, 2, 2, Format::BGRA8Unorm) || pixels[0] != 33 ||
        pixels[1] != 22 || pixels[2] != 11 || pixels[3] != 44 || pixels[4] != 3 || pixels[10] != 77 ||
        pixels[15] != 88) {
        return 4;
    }
    if (!Unpack({rows, 512}, {pixels, 16}, 2, 2, Format::RGBA8Unorm) || pixels[0] != 11 || pixels[8] != 77 ||
        Unpack({rows, 511}, {pixels, 16}, 2, 2, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 15}, 2, 2, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 16}, UINT32_MAX, UINT32_MAX, Format::RGBA8Unorm) ||
        Unpack({rows, 512}, {pixels, 16}, 2, 2, Format::R8Unorm)) {
        return 5;
    }
    return 0;
}
