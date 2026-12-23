#pragma once

// Included by the S3 fixture. Only the wire structure is simulated here.
// Native shader signing, function lookup and GPU execution require their own gates.
void CheckNativeDigest(Span<const uint8_t> bytes, StringView expected) noexcept {
    char hex[65];
    FormatDigestHex(ComputeSha256(bytes), hex);
    CHECK(StringView(hex) == expected);
}

class ModuleRecorder final : public rhi::DeviceBase {
public:
    ModuleRecorder(AllocatorContext allocator, rhi::BackendType backend) noexcept
        : DeviceBase(allocator, rhi::DeviceCaps{backend}, rhi::DeviceDesc{backend}) {}

    const ShaderVariantInput* expected = nullptr;
    const ShaderArtifactBundle* bundle = nullptr;
    uint32_t calls = 0;

    Result<rhi::ShaderModuleHandle> CreateShaderModule(const rhi::ShaderModuleDesc& desc) override {
        ++calls;
        CHECK(expected || bundle);
        if (expected) {
            CHECK(desc.stage == expected->stage && desc.entryPoint == expected->entryPoint);
            CHECK(desc.source.Size() == expected->payload.Size() &&
                  memcmp(desc.source.Data(), expected->payload.Data(), desc.source.Size()) == 0);
            CHECK(desc.metalBindings.Size() == 0u && desc.payloadDigest.Size() == 0u);
        } else if (bundle) {
            const auto* entry = bundle->FindVariant(desc.label, GetBackendType(), desc.stage);
            CHECK(entry && desc.entryPoint == entry->entryPoint);
            if (entry) {
                CHECK(desc.source.Size() == entry->payload.Size() &&
                      memcmp(desc.source.Data(), entry->payload.Data(), desc.source.Size()) == 0);
                CHECK(desc.metalBindings.Size() == entry->metalBindings.Size());
                for (size_t i = 0; i < desc.metalBindings.Size() && i < entry->metalBindings.Size(); ++i) {
                    const auto& a = desc.metalBindings[i];
                    const auto& b = entry->metalBindings[i];
                    CHECK(a.group == b.group && a.binding == b.binding && a.element == b.element &&
                          a.kind == b.kind && a.index == b.index);
                }
                if (GetBackendType() == rhi::BackendType::Metal) {
                    CHECK(desc.payloadDigest.Size() == 32u &&
                          memcmp(desc.payloadDigest.Data(), entry->payloadSha256.bytes, 32u) == 0);
                } else {
                    CHECK(desc.payloadDigest.Size() == 0u);
                }
            }
        }
        return DeviceBase::CreateShaderModule(desc);
    }
};

void CheckDxilModule(AllocatorContext allocator, Span<const uint8_t> bytes,
                     const ShaderVariantInput& input) noexcept {
    auto device = MakeUnique<ModuleRecorder>(allocator, allocator, rhi::BackendType::D3D12);
    CHECK(device && device->IsInitialized());
    if (!device || !device->IsInitialized()) return;
    device->expected = &input;
    ShaderLibrary lib;
    ShaderLibraryConfig config{};
    config.targetBackend = rhi::BackendType::D3D12;
    CHECK(lib.Initialize(allocator, *device, config).IsOk());
    CHECK(lib.MountBundle(bytes).IsOk());
    CHECK(lib.AcquireVariant(input.variantKey, input.stage).IsOk());
    CHECK(lib.AcquireVariant(input.variantKey, input.stage).IsOk());
    CHECK(device->calls == 1u);
    lib.Shutdown();
    device->CollectGarbage();
    CHECK(device->LiveShaderCount() == 0u);
}

void SealMetalFixture(uint8_t* data, size_t size) noexcept {
    memset(data + 56, 0, 32);
    memcpy(data + 56, ComputeSha256(data, size).bytes, 32);
}

uint64_t CheckMetalWire(AllocatorContext allocator) noexcept {
    // RFC-0014 §6.1 handoff vector. Fixed offsets are independent of the decoder.
    constexpr uint32_t minIos = 0x000f0000u;
    constexpr uint32_t msl = 0x00020400u;
    constexpr uint32_t librarySize = 180;
    uint8_t wire[424 + librarySize] = {
        'N','V','S','H', 2,0,0,0, 88,0,0,0, 5,1,1,0, 92,2,0,0,
        2,0,0,0, 88,0,0,0, 1,0,0,0, 88,1,0,0, 1,0,0,0, 136,1,0,0,
        156,1,0,0, 12,0,0,0, 168,1,0,0,
    };
    for (uint8_t i = 0; i < 2; ++i) {
        uint8_t* row = wire + 88 + 128 * i;
        memset(row, i ? 0x22 : 0x11, 32);
        memset(row + 32, 0x21 + i, 32);
        memset(row + 64, 0x31 + i, 32);
        row[96] = i + 1;
        WriteLe16(row + 104, i ? 418 : 412);
        row[108] = 6;
        row[112] = i;
        row[116] = 1 - i;
    }
    memcpy(wire + 412, "vsMainfsMain", 12);
    // Minimal MTLB envelope with two named function records and dummy module bytes.
    uint8_t* lib = wire + 424;
    memcpy(lib, "MTLB", 4);
    lib[4] = 1;
    lib[6] = 2;
    lib[8] = 6;
    lib[11] = 0x82;
    lib[12] = 15;
    lib[16] = librarySize;
    lib[24] = 88;
    lib[32] = 84;
    lib[72] = 176;
    lib[80] = 4;
    lib[88] = 2;
    for (uint8_t i = 0; i < 2; ++i) {
        uint8_t* record = lib + 92 + 42 * i;
        record[0] = 42;
        memcpy(record + 4, "VERS", 4);
        record[8] = 8;
        record[10] = 2;
        record[12] = 4;
        record[14] = 2;
        record[16] = 4;
        memcpy(record + 18, "NAME", 4);
        record[22] = 7;
        memcpy(record + 24, i ? "fsMain" : "vsMain", 7);
        memcpy(record + 31, "TYPE", 4);
        record[35] = 1;
        record[37] = i;
        memcpy(record + 38, "ENDT", 4);
    }
    memcpy(wire + 344, ComputeSha256(lib, librarySize).bytes, 32);
    WriteLe16(wire + 376, 424);
    wire[380] = librarySize;
    wire[386] = 15;
    wire[389] = 4;
    wire[390] = 2;
    wire[404] = 1;
    wire[408] = 2;
    SealMetalFixture(wire, sizeof(wire));
    const Span<const uint8_t> bytes(wire, sizeof(wire));
    CheckNativeDigest(bytes, "e4807ec641e4f64cb9a0bc14c65dca6cf5307b124ce22e1f9e4417ac63d300b9");

    ShaderArtifactBundle bundle;
    BundleLoadOptions opts{};
    opts.expectedBackend = rhi::BackendType::Metal;
    opts.metalMinIosVersion = minIos;
    opts.metalMslVersion = msl;
    CHECK(bundle.LoadFromBytes(allocator, bytes, opts).IsOk());
    CHECK(bundle.Version() == 2u && bundle.BundleBackend() == rhi::BackendType::Metal);
    CHECK(bundle.MetalLibraryCount() == 1u && bundle.VariantCount() == 2u);
    const auto* vs = bundle.FindVariant(StringView("1111111111111111111111111111111111111111111111111111111111111111"),
                                        rhi::BackendType::Metal, rhi::ShaderStage::Vertex);
    const auto* fs = bundle.FindVariant(StringView("2222222222222222222222222222222222222222222222222222222222222222"),
                                        rhi::BackendType::Metal, rhi::ShaderStage::Fragment);
    CHECK(vs && fs && vs == bundle.Entry(0) && fs == bundle.Entry(1));
    if (!vs || !fs) return 0;
    CHECK(vs->entryPoint == StringView("vsMain") && fs->entryPoint == StringView("fsMain"));
    CHECK(vs->payloadFormat == ShaderPayloadFormat::MetalLibrary && fs->payloadFormat == vs->payloadFormat);
    CHECK(vs->payload.Data() == fs->payload.Data() && vs->payload.Size() == librarySize &&
          memcmp(vs->payload.Data(), lib, librarySize) == 0);
    CHECK(vs->metalMinIosVersion == minIos && vs->metalMslVersion == msl && vs->metalLibraryIndex == 0u);
    CHECK(vs->metalBindings.Size() == 1u && fs->metalBindings.Size() == 0u);
    if (vs->metalBindings.Size()) {
        const auto& b = vs->metalBindings[0];
        CHECK(b.group == 0u && b.binding == 0u && b.element == 0u && b.kind == 1u && b.index == 2u);
    }
    const Digest32 original = bundle.BundleSha256();
    uint64_t rejected = 0;
    const auto reject = [&](Span<const uint8_t> candidate, const BundleLoadOptions& options) noexcept {
        CHECK(bundle.LoadFromBytes(allocator, candidate, options).IsErr());
        CHECK(bundle.Entry(0) == vs && bundle.Entry(1) == fs && bundle.BundleSha256() == original);
        ++rejected;
    };
    reject(bytes, BundleLoadOptions{});
    auto wrong = opts;
    wrong.expectedBackend = rhi::BackendType::D3D12;
    reject(bytes, wrong);
    wrong = opts;
    wrong.metalMslVersion = 0;
    reject(bytes, wrong);
    wrong = opts;
    ++wrong.metalMinIosVersion;
    reject(bytes, wrong);
    reject({wire, 7u}, opts);

    struct Change { uint16_t offset; uint8_t value; };
    constexpr Change cases[] = {
        {4,1}, {6,1}, {12,4}, {13,2}, {14,2}, {15,1}, // version, backend, simulator, ABI
        {20,0}, {23,255}, {24,87}, {28,3}, {32,0}, {39,255}, {40,0}, {44,0}, {51,255}, {52,0},
        {184,3}, {185,2}, {186,1}, {188,1}, {192,0}, {196,5}, {200,1}, {204,2}, {215,1},
        {313,1}, {320,156}, {324,7}, {328,0}, // fragment orientation, alias, truncation, empty map cursor
        {344,0}, {376,169}, {380,8}, {383,255}, {386,0}, {390,0},
        {400,1}, {404,4}, {408,0}, {408,3}, // array, kind, reserved vertex buffer, skipped slot
        {412,0}, {412,0xc0}, {417,0xe2}, {418,'v'}, // NUL, invalid UTF-8, conflicting entry
    };
    uint8_t changed[sizeof(wire)];
    // Recompute both checksums so only the actual MTLB target or layout is wrong.
    constexpr Change libraryCases[] = {
        {0,0}, {11,0x87}, {12,27}, {14,1}, {15,1}, {16,0}, {31,255}, {39,255},
        {72,0}, {80,0}, {88,1}, {92,255}, {96,0}, {100,9}, {106,3}, {108,3}, {130,0},
        {110,'Z'}, {123,'Z'}, {152,'Z'}, {165,'Z'}, // Missing NAME or TYPE in either function.
        {116,'w'}, {129,1}, {158,'v'}, // Wrong entry, wrong stage, duplicate name.
    };
    for (const auto& change : libraryCases) {
        memcpy(changed, wire, sizeof(wire));
        CHECK(changed[424 + change.offset] != change.value);
        changed[424 + change.offset] = change.value;
        memcpy(changed + 344, ComputeSha256(changed + 424, librarySize).bytes, 32);
        SealMetalFixture(changed, sizeof(changed));
        reject({changed, sizeof(changed)}, opts);
    }
    for (const auto& change : cases) {
        memcpy(changed, wire, sizeof(wire));
        CHECK(changed[change.offset] != change.value);
        changed[change.offset] = change.value;
        SealMetalFixture(changed, sizeof(changed));
        reject({changed, sizeof(changed)}, opts);
    }
    memcpy(changed, wire, sizeof(wire));
    memcpy(changed + 216, changed + 88, 32); // Duplicate variant key.
    SealMetalFixture(changed, sizeof(changed));
    reject({changed, sizeof(changed)}, opts);
    wire[56] ^= 1u;
    reject(bytes, opts);
    return rejected;
}
