#pragma once

// Included by the S3 fixture. Only the wire structure is simulated here.
// Native shader signing, function lookup and GPU execution require their own gates.
// Zero-STL C++20 (ADR-0012): compile-time NVSH v1/v2 wire layout & bounds guards.

static_assert(kShaderBundleMagic == 0x4853564Eu, "NVSH little-endian wire magic");
static_assert(kShaderBundleVersion == 1u, "NVSH v1 wire version");
static_assert(kMetalBundleVersion == 2u, "NVSH v2 Metal wire version");
static_assert(kShaderBundleHeaderSize == 88u, "NVSH header wire size");
static_assert(kShaderEntryWireSize == 176u, "NVSH v1 entry wire size");
static_assert(kUniformBlockRemapWireSize == 20u, "NVSH v1 UBO remap wire size");
static_assert(kCombinedSamplerRemapWireSize == 28u, "NVSH v1 combined sampler remap wire size");
static_assert(kSha256Size == 32u && sizeof(Digest32) == 32u && alignof(Digest32) == 1u);
static_assert(std::is_standard_layout_v<Digest32> && std::is_trivially_copyable_v<Digest32> &&
              std::is_trivially_destructible_v<Digest32>);
static_assert(kShaderBundleHeaderSize == 56u + kSha256Size, "NVSH header checksum occupies [56..88)");
static_assert(kMaxBundleVariants == 4096u && kMaxBundleRemaps == 16384u && kMaxBundleBytes == 64u * 1024u * 1024u);
static_assert(kShaderBundleHeaderSize + static_cast<size_t>(kMaxBundleVariants) * kShaderEntryWireSize <
              kMaxBundleBytes);
static_assert(static_cast<size_t>(kMaxBundleRemaps) * kCombinedSamplerRemapWireSize < kMaxBundleBytes);
static_assert(kSpirvMagic == 0x07230203u && kDxbcMagic == 0x43425844u);
static_assert(sizeof(ShaderPayloadFormat) == 1u && sizeof(ShaderSurfaceKind) == 1u && sizeof(ShaderEntryFlags) == 4u);
static_assert(HasEntryFlag(ShaderEntryFlags::Compiled | ShaderEntryFlags::FlipVertY, ShaderEntryFlags::Compiled));
static_assert(!HasEntryFlag(ShaderEntryFlags::Compiled, ShaderEntryFlags::FixupClipspace));

// RFC-0014 §6.1 NVSH v2 (Metal) fixture wire offsets & alignment guards.
inline constexpr uint32_t kMetalV2HeaderBytes = 88u;
inline constexpr uint32_t kMetalV2StageRowBytes = 128u;
inline constexpr uint32_t kMetalV2LibraryRowBytes = 48u;
inline constexpr uint32_t kMetalV2RemapRowBytes = 20u;
inline constexpr uint32_t kMetalV2FixtureStages = 2u;
inline constexpr uint32_t kMetalV2FixtureLibraries = 1u;
inline constexpr uint32_t kMetalV2FixtureRemaps = 1u;
inline constexpr uint32_t kMetalV2FixtureNamesBytes = 12u;
inline constexpr uint32_t kMetalV2FixtureLibraryOffset =
        kMetalV2HeaderBytes + kMetalV2StageRowBytes * kMetalV2FixtureStages;
inline constexpr uint32_t kMetalV2FixtureRemapOffset =
        kMetalV2FixtureLibraryOffset + kMetalV2LibraryRowBytes * kMetalV2FixtureLibraries;
inline constexpr uint32_t kMetalV2FixtureNamesOffset =
        kMetalV2FixtureRemapOffset + kMetalV2RemapRowBytes * kMetalV2FixtureRemaps;
inline constexpr uint32_t kMetalV2FixturePayloadOffset = kMetalV2FixtureNamesOffset + kMetalV2FixtureNamesBytes;
inline constexpr uint32_t kMetalV2FixtureLibrarySize = 180u;
inline constexpr uint32_t kMetalV2FixtureTotalSize = kMetalV2FixturePayloadOffset + kMetalV2FixtureLibrarySize;
static_assert(kMetalV2HeaderBytes == kShaderBundleHeaderSize);
static_assert(kMetalV2FixtureLibraryOffset == 344u);
static_assert(kMetalV2FixtureRemapOffset == 392u);
static_assert(kMetalV2FixtureNamesOffset == 412u);
static_assert(kMetalV2FixturePayloadOffset == 424u && (kMetalV2FixturePayloadOffset % 8u) == 0u);
static_assert(kMetalV2FixtureTotalSize == 604u);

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
    const Result<MountReport> mount = lib.MountBundle(bytes);
    CHECK(mount.IsOk() && mount.Value().acceptedForTarget == 1u && mount.Value().filteredOutOtherBackends == 0u);
    CHECK(lib.MountedBundleCount() == 1u);

    const Result<AcquiredShader> first = lib.AcquireVariant(input.variantKey, input.stage);
    CHECK(first.IsOk() && !first.Value().fromCache && !first.Value().usedFallback &&
          first.Value().backend == rhi::BackendType::D3D12 && first.Value().stage == input.stage);
    const Result<AcquiredShader> second = lib.AcquireVariant(input.variantKey, input.stage);
    CHECK(second.IsOk() && second.Value().fromCache && second.Value().handle == first.Value().handle);
    CHECK(device->calls == 1u && lib.CachedModuleCount() == 1u && lib.Stats().cacheHits == 1u);

    // Wrong stage filter must fail closed without creating a new shader module.
    const rhi::ShaderStage wrongStage =
            input.stage == rhi::ShaderStage::Vertex ? rhi::ShaderStage::Fragment : rhi::ShaderStage::Vertex;
    CHECK(lib.AcquireVariant(input.variantKey, wrongStage).IsErr());
    CHECK(device->calls == 1u);

    // ClearModuleCache destroys live module; re-acquire rebuilds cleanly.
    lib.ClearModuleCache();
    device->CollectGarbage();
    CHECK(lib.CachedModuleCount() == 0u && device->LiveShaderCount() == 0u);
    const Result<AcquiredShader> rebuilt = lib.AcquireVariant(input.variantKey, input.stage);
    CHECK(rebuilt.IsOk() && !rebuilt.Value().fromCache && device->calls == 2u);

    lib.Shutdown();
    device->CollectGarbage();
    CHECK(device->LiveShaderCount() == 0u && lib.CachedModuleCount() == 0u);
}

void SealMetalFixture(uint8_t* data, size_t size) noexcept {
    memset(data + 56, 0, 32);
    memcpy(data + 56, ComputeSha256(data, size).bytes, 32);
}

uint64_t CheckMetalWire(AllocatorContext allocator) noexcept {
    // RFC-0014 §6.1 handoff vector. Fixed offsets are independent of the decoder.
    constexpr uint32_t minIos = 0x000f0000u;
    constexpr uint32_t msl = 0x00020400u;
    constexpr uint32_t librarySize = kMetalV2FixtureLibrarySize;
    uint8_t wire[kMetalV2FixtureTotalSize] = {
        'N','V','S','H', 2,0,0,0, 88,0,0,0, 5,1,1,0, 92,2,0,0,
        2,0,0,0, 88,0,0,0, 1,0,0,0, 88,1,0,0, 1,0,0,0, 136,1,0,0,
        156,1,0,0, 12,0,0,0, 168,1,0,0,
    };
    for (uint8_t i = 0; i < 2; ++i) {
        uint8_t* row = wire + kMetalV2HeaderBytes + kMetalV2StageRowBytes * i;
        memset(row, i ? 0x22 : 0x11, 32);
        memset(row + 32, 0x21 + i, 32);
        memset(row + 64, 0x31 + i, 32);
        row[96] = i + 1;
        WriteLe16(row + 104, i ? 418 : 412);
        row[108] = 6;
        row[112] = i;
        row[116] = 1 - i;
    }
    memcpy(wire + kMetalV2FixtureNamesOffset, "vsMainfsMain", kMetalV2FixtureNamesBytes);
    // Minimal MTLB envelope with two named function records and dummy module bytes.
    uint8_t* lib = wire + kMetalV2FixturePayloadOffset;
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
    memcpy(wire + kMetalV2FixtureLibraryOffset, ComputeSha256(lib, librarySize).bytes, 32);
    WriteLe16(wire + 376, kMetalV2FixturePayloadOffset);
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

    // Bare ShaderLibrary::MountBundle must fail closed for Metal (requires verified v2 package + device lease),
    // and ModuleRecorder verifies direct Metal module desc handoff (metalBindings + 32B payloadDigest) with zero leaks.
    {
        auto metalDevice = MakeUnique<ModuleRecorder>(allocator, allocator, rhi::BackendType::Metal);
        CHECK(metalDevice && metalDevice->IsInitialized());
        if (metalDevice && metalDevice->IsInitialized()) {
            metalDevice->bundle = &bundle;
            ShaderLibrary metalLib;
            ShaderLibraryConfig wrongBackendCfg{};
            wrongBackendCfg.targetBackend = rhi::BackendType::D3D12;
            CHECK(metalLib.Initialize(allocator, *metalDevice, wrongBackendCfg).Code() ==
                  ErrorCode::IncompatibleContent);

            ShaderLibraryConfig metalCfg{};
            metalCfg.targetBackend = rhi::BackendType::Metal;
            metalCfg.metalMinIosVersion = minIos;
            metalCfg.metalMslVersion = msl;
            CHECK(metalLib.Initialize(allocator, *metalDevice, metalCfg).IsOk());
            const Result<MountReport> bareMount = metalLib.MountBundle(bytes, opts);
            CHECK(bareMount.IsErr() && bareMount.Code() == ErrorCode::IncompatibleContent);
            CHECK(metalLib.MountedBundleCount() == 0u && metalLib.CachedModuleCount() == 0u && metalDevice->calls == 0u);
            metalLib.Shutdown();

            rhi::ShaderModuleDesc vsDesc{};
            vsDesc.stage = vs->stage;
            vsDesc.entryPoint = vs->entryPoint;
            vsDesc.label = vs->variantKey;
            vsDesc.source = StringView(reinterpret_cast<const char*>(vs->payload.Data()), vs->payload.Size());
            vsDesc.metalBindings = vs->metalBindings;
            vsDesc.payloadDigest = Span<const uint8_t>(vs->payloadSha256.bytes, sizeof(vs->payloadSha256.bytes));
            const Result<rhi::ShaderModuleHandle> vsMod = metalDevice->CreateShaderModule(vsDesc);
            CHECK(vsMod.IsOk() && metalDevice->calls == 1u);
            if (vsMod.IsOk()) {
                CHECK(metalDevice->DestroyShaderModule(vsMod.Value()).IsOk());
            }
            metalDevice->CollectGarbage();
            CHECK(metalDevice->LiveShaderCount() == 0u);
        }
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
        {184,3}, {185,2}, {186,1}, {188,1}, {192,0}, {196,5}, {200,1}, {204,2}, {208,1}, {215,1},
        {313,1}, {314,1}, {320,156}, {324,7}, {328,0}, // fragment orientation, reserved, alias, truncation, empty map cursor
        {344,0}, {376,169}, {380,8}, {383,255}, {386,0}, {390,0},
        {392,4}, {396,16}, {400,1}, {404,0}, {404,4}, {408,0}, {408,3}, {408,31}, // group/binding/array/kind/slot bounds
        {412,0}, {412,0xc0}, {417,0xe2}, {418,'v'}, // NUL, invalid UTF-8, conflicting entry
    };
    uint8_t changed[sizeof(wire)];
    // Recompute both checksums so only the actual MTLB target or layout is wrong.
    constexpr Change libraryCases[] = {
        {0,0}, {10,1}, {11,0x87}, {12,27}, {14,1}, {15,1}, {16,0}, {31,255}, {39,255},
        {72,0}, {72,170}, {80,0}, {88,1}, {92,255}, {96,0}, {100,9}, {102,0}, {106,3}, {108,3}, {130,0},
        {110,'Z'}, {122,'x'}, {123,'Z'}, {127,2}, {129,3}, {152,'Z'}, {165,'Z'}, // Missing/malformed NAME or TYPE
        {116,'w'}, {116,0xc0}, {129,1}, {158,'v'}, // Wrong entry, invalid UTF-8 NAME, wrong stage, duplicate name
    };
    for (const auto& change : libraryCases) {
        memcpy(changed, wire, sizeof(wire));
        CHECK(changed[kMetalV2FixturePayloadOffset + change.offset] != change.value);
        changed[kMetalV2FixturePayloadOffset + change.offset] = change.value;
        memcpy(changed + kMetalV2FixtureLibraryOffset,
               ComputeSha256(changed + kMetalV2FixturePayloadOffset, librarySize).bytes, 32);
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
    // Zero variantKey, zero layoutSha256, and zero reflectionSha256 digests in stage 0 must fail closed.
    constexpr uint16_t zeroDigestOffsets[] = {88u, 120u, 152u};
    for (uint16_t zOff : zeroDigestOffsets) {
        memcpy(changed, wire, sizeof(wire));
        memset(changed + zOff, 0, 32u);
        SealMetalFixture(changed, sizeof(changed));
        reject({changed, sizeof(changed)}, opts);
    }
    // Duplicate variant key and strictly reversed stage sort order (row0 > row1).
    memcpy(changed, wire, sizeof(wire));
    memcpy(changed + 216, changed + 88, 32);
    SealMetalFixture(changed, sizeof(changed));
    reject({changed, sizeof(changed)}, opts);
    memcpy(changed, wire, sizeof(wire));
    memset(changed + 88, 0x33, 32);
    SealMetalFixture(changed, sizeof(changed));
    reject({changed, sizeof(changed)}, opts);
    wire[56] ^= 1u;
    reject(bytes, opts);
    return rejected;
}
