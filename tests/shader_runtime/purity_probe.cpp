// Standalone public-header purity probe for nova_shader_runtime.
// Zero-STL C++20 (ADR-0012): validates NVSH v1/v2 layout, bounds, ownership,
// and runtime contract invariants with zero exceptions, zero RTTI, zero leaks.

#include "shader/shader.hpp"

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

namespace {

using namespace nova::shader;

// 1. NVSH v1 & v2 wire constants and bounds arithmetic guards.
static_assert(kShaderBundleMagic == 0x4853564Eu);
static_assert(kShaderBundleVersion == 1u);
static_assert(kMetalBundleVersion == 2u);
static_assert(kShaderBundleHeaderSize == 88u);
static_assert(kShaderEntryWireSize == 176u);
static_assert(kUniformBlockRemapWireSize == 20u);
static_assert(kCombinedSamplerRemapWireSize == 28u);
static_assert(kMaxBundleVariants == 4096u);
static_assert(kMaxBundleRemaps == 16384u);
static_assert(kMaxBundleBytes == 64u * 1024u * 1024u);
static_assert(kSpirvMagic == 0x07230203u);
static_assert(kDxbcMagic == 0x43425844u);
static_assert(kSha256Size == 32u);
static_assert(kShaderBundleHeaderSize == 56u + kSha256Size);
static_assert(kShaderBundleHeaderSize + static_cast<size_t>(kMaxBundleVariants) * kShaderEntryWireSize <
              kMaxBundleBytes);
static_assert(static_cast<size_t>(kMaxBundleRemaps) * kUniformBlockRemapWireSize < kMaxBundleBytes);
static_assert(static_cast<size_t>(kMaxBundleRemaps) * kCombinedSamplerRemapWireSize < kMaxBundleBytes);

// Overflow-safe section bounds helper (mirrors NVSH v1/v2 wire slicing).
[[nodiscard]] constexpr bool CheckWireSlice(size_t total, size_t offset, size_t count) noexcept {
    return offset <= total && count <= (total - offset);
}
static_assert(CheckWireSlice(kShaderBundleHeaderSize, 56u, kSha256Size));
static_assert(CheckWireSlice(kShaderBundleHeaderSize, kShaderBundleHeaderSize, 0u));
static_assert(!CheckWireSlice(kShaderBundleHeaderSize, kShaderBundleHeaderSize + 1u, 0u));
static_assert(!CheckWireSlice(kShaderBundleHeaderSize, 56u, kSha256Size + 1u));
static_assert(!CheckWireSlice(kShaderBundleHeaderSize, 1u, SIZE_MAX));

// 2. ABI / layout / value-type traits across public shader runtime headers.
static_assert(sizeof(Digest32) == 32u && alignof(Digest32) == 1u);
static_assert(std::is_standard_layout_v<Digest32>);
static_assert(std::is_trivially_copyable_v<Digest32>);
static_assert(std::is_trivially_destructible_v<Digest32>);

static_assert(sizeof(PackageLeaseToken) == 8u && alignof(PackageLeaseToken) == 4u);
static_assert(offsetof(PackageLeaseToken, id) == 0u && offsetof(PackageLeaseToken, generation) == 4u);
static_assert(std::is_standard_layout_v<PackageLeaseToken>);
static_assert(std::is_trivially_copyable_v<PackageLeaseToken>);
static_assert(std::is_trivially_destructible_v<PackageLeaseToken>);
static_assert(!PackageLeaseToken{}.IsValid());
static_assert(!PackageLeaseToken{1u, 0u}.IsValid());
static_assert(!PackageLeaseToken{0u, 1u}.IsValid());
static_assert(PackageLeaseToken{1u, 1u}.IsValid());

static_assert(sizeof(ShaderPayloadFormat) == 1u && alignof(ShaderPayloadFormat) == 1u);
static_assert(sizeof(ShaderSurfaceKind) == 1u && alignof(ShaderSurfaceKind) == 1u);
static_assert(sizeof(ShaderEntryFlags) == 4u && alignof(ShaderEntryFlags) == 4u);
static_assert(sizeof(WarmupTier) == 1u && alignof(WarmupTier) == 1u);
static_assert(sizeof(BlendPreset) == 1u && alignof(BlendPreset) == 1u);
static_assert(sizeof(ShaderPackageErrorCode) == 1u && alignof(ShaderPackageErrorCode) == 1u);
static_assert(sizeof(ShaderPipelinePurpose) == 1u && alignof(ShaderPipelinePurpose) == 1u);
static_assert(sizeof(MissingVariantPolicy) == 1u && alignof(MissingVariantPolicy) == 1u);

// 3. Schema limits, frozen pipeline strides, and constexpr resource/flag invariants.
static_assert(kWarmupManifestSchemaVersion == 1u);
static_assert(kMaxWarmupManifestBytes == 4u * 1024u * 1024u && kMaxWarmupEntries == 4096u);
static_assert(kShaderPackageSchemaVersion == 2u && kShaderPackageUnifiedSchemaVersion == 3u);
static_assert(kShaderPackageEngineCacheVersion == 1u);
static_assert(kMaxShaderPackageBytes == 4u * 1024u * 1024u && kMaxShaderPackageTableItems == 4096u);
static_assert(kMaxVertexInputLocations == 16u && kMaxDescriptorGroups == 4u && kMaxDescriptorBindings == 16u);
static_assert(kMaxComputeWorkgroupThreads == 1024u && kMaxComputeSharedMemoryBytes == 65536u);
static_assert(sizeof(kRuntime2DBuiltins) / sizeof(kRuntime2DBuiltins[0]) == 4u);
static_assert(kQuadInstanceStrideBytes == 48u && kQuadInlineParamStrideBytes == 4u);
static_assert(kMeshVertexStrideBytes == 20u && kMeshTwoColorTintStrideBytes == 4u);
static_assert(kAnalyticBirthStrideBytes == 64u);
static_assert(kViewportUboByteSize == 32u && kAnalyticEmitterUboByteSize == 128u);
static_assert(kMaterialMaxFixedTextures == 4u && kMaterialMaxFixedConstantBytes == 256u);
static_assert(kCurveTextureExpectedWidth == 256u && kCurveTextureMaxRecordsPerRow == 64u);

static_assert(HasEntryFlag(ShaderEntryFlags::Compiled | ShaderEntryFlags::FixupClipspace, ShaderEntryFlags::Compiled));
static_assert(!HasEntryFlag(ShaderEntryFlags::Compiled, ShaderEntryFlags::FlipVertY));
static_assert(IsBufferResourceKind(ReflectionResourceKind::Buffer) &&
              IsBufferResourceKind(ReflectionResourceKind::StorageBufferReadWrite) &&
              !IsBufferResourceKind(ReflectionResourceKind::Texture));
static_assert(IsTextureResourceKind(ReflectionResourceKind::Texture) &&
              IsTextureResourceKind(ReflectionResourceKind::StorageTextureReadWrite));
static_assert(IsStorageResourceKind(ReflectionResourceKind::StorageBufferRead) &&
              !IsStorageResourceKind(ReflectionResourceKind::Sampler));
static_assert(IsWritableResourceKind(ReflectionResourceKind::StorageBufferReadWrite) &&
              !IsWritableResourceKind(ReflectionResourceKind::StorageBufferRead));
static_assert(ResourceAccessForKind(ReflectionResourceKind::StorageTextureReadWrite) == ResourceAccess::ReadWrite &&
              ResourceAccessForKind(ReflectionResourceKind::StorageTextureRead) == ResourceAccess::ReadOnly);
static_assert(MetalWireKindForResource(ReflectionResourceKind::Buffer) == 1u &&
              MetalWireKindForResource(ReflectionResourceKind::Texture) == 2u &&
              MetalWireKindForResource(ReflectionResourceKind::Sampler) == 3u);
static_assert(HasComputeCapability(ComputeCapabilityBits::Compute | ComputeCapabilityBits::StorageBuffer,
                                   ComputeCapabilityBits::StorageBuffer));
static_assert(!HasComputeCapability(ComputeCapabilityBits::Compute, ComputeCapabilityBits::IndirectIndexed));

// 4. Owning runtime containers must remain non-copyable (prevent accidental buffer/span aliasing).
static_assert(!std::is_copy_constructible_v<ShaderArtifactBundle> &&
              !std::is_copy_assignable_v<ShaderArtifactBundle> &&
              std::is_move_constructible_v<ShaderArtifactBundle> &&
              std::is_move_assignable_v<ShaderArtifactBundle>);
static_assert(!std::is_copy_constructible_v<ShaderPackageManifest> &&
              !std::is_copy_assignable_v<ShaderPackageManifest> &&
              std::is_move_constructible_v<ShaderPackageManifest> &&
              std::is_move_assignable_v<ShaderPackageManifest>);
static_assert(!std::is_copy_constructible_v<WarmupManifest> &&
              !std::is_copy_assignable_v<WarmupManifest> &&
              std::is_move_constructible_v<WarmupManifest> &&
              std::is_move_assignable_v<WarmupManifest>);
static_assert(!std::is_copy_constructible_v<PreparedPipelineProgramDesc> &&
              !std::is_copy_assignable_v<PreparedPipelineProgramDesc> &&
              std::is_move_constructible_v<PreparedPipelineProgramDesc> &&
              std::is_move_assignable_v<PreparedPipelineProgramDesc>);
static_assert(!std::is_copy_constructible_v<ShaderLibrary> && !std::is_copy_assignable_v<ShaderLibrary>);
static_assert(!std::is_copy_constructible_v<LeaseRegistry> && !std::is_copy_assignable_v<LeaseRegistry>);
static_assert(!std::is_copy_constructible_v<MaterialBindingCache> &&
              !std::is_copy_assignable_v<MaterialBindingCache>);

} // namespace

int main() {
    using namespace nova::shader;

    const uint8_t sample[] = {0x6eu, 0x6fu, 0x76u, 0x61u};
    const Digest32 d = ComputeSha256(nova::Span<const uint8_t>(sample, sizeof(sample)));
    const uint64_t h = ComputeCanonicalVariantHash64(
            nova::StringView("sprite"), nova::StringView("v0"), nova::StringView("fragmentMain"),
            nova::rhi::ShaderStage::Fragment, nova::rhi::BackendType::Vulkan,
            ShaderPayloadFormat::Spirv13, ShaderSurfaceKind::Direct, d, d);
    nova::rhi::BackendType parsed = nova::rhi::BackendType::Null;
    bool ok = ParseBackendTypeName(nova::StringView("Vulkan"), parsed) &&
              parsed == nova::rhi::BackendType::Vulkan && h != 0u && !d.IsZero();

    // Digest hex round-trip and malformed hex rejection.
    char hex[65]{};
    FormatDigestHex(d, hex);
    Digest32 parsedDigest{};
    Digest32 badDigest{};
    ok = ok && ParseDigestHex(nova::StringView(hex, 64u), parsedDigest) && parsedDigest == d;
    ok = ok && !ParseDigestHex(nova::StringView("zzzz"), badDigest);

    // Backend capability and target-profile tuple resolution.
    ok = ok && IsSupportedShaderBackend(nova::rhi::BackendType::Vulkan) &&
         IsSupportedShaderBackend(nova::rhi::BackendType::WebGL2) &&
         IsSupportedShaderBackend(nova::rhi::BackendType::D3D12) &&
         IsSupportedShaderBackend(nova::rhi::BackendType::Metal) &&
         !IsSupportedShaderBackend(nova::rhi::BackendType::Null) &&
         IsSupportedNvshV1Backend(nova::rhi::BackendType::D3D12) &&
         !IsSupportedNvshV1Backend(nova::rhi::BackendType::Metal);
    ok = ok && ExpectedPayloadFormatForBackend(nova::rhi::BackendType::Vulkan) == ShaderPayloadFormat::Spirv13 &&
         ExpectedPayloadFormatForBackend(nova::rhi::BackendType::WebGL2) == ShaderPayloadFormat::GlslEs300 &&
         ExpectedPayloadFormatForBackend(nova::rhi::BackendType::D3D12) == ShaderPayloadFormat::Dxil &&
         ExpectedPayloadFormatForBackend(nova::rhi::BackendType::Metal) == ShaderPayloadFormat::MetalLibrary;

    TargetBackendProfile profile{};
    ok = ok && ResolveTargetBackendProfile(nova::StringView("web"), nova::StringView("WebGL2"), profile) &&
         profile.nvshVersion == 1u && profile.isEssl && !profile.isMetal;
    ok = ok && ResolveTargetBackendProfile(nova::StringView("ios"), nova::StringView("Metal"), profile) &&
         profile.nvshVersion == 2u && profile.isMetal && !profile.isEssl;
    ok = ok && ResolveTargetBackendProfile(nova::StringView("windows"), nova::StringView("D3D12"), profile) &&
         profile.nvshVersion == 1u && profile.payloadFormat == ShaderPayloadFormat::Dxil;
    ok = ok && !ResolveTargetBackendProfile(nova::StringView("ios"), nova::StringView("Vulkan"), profile);
    ok = ok && !ResolveTargetBackendProfile(nova::StringView("web"), nova::StringView("GLES3"), profile);

    // Package path & buildId bounds guards.
    ok = ok && IsValidPackageRelativePath(nova::StringView("shaders/web/WebGL2/builtin.nvsh")) &&
         !IsValidPackageRelativePath(nova::StringView("../escape.nvsh")) &&
         !IsValidPackageRelativePath(nova::StringView("/abs/path.nvsh")) &&
         IsValidBuildId(nova::StringView("build-2026-purity")) &&
         !IsValidBuildId(nova::StringView(""));

    // Pipeline contract numerical bounds (overflow-safe vertex stream, param page, curve texture, int width).
    ok = ok && ValidateVertexStreamRange(480u, 0u, 48u, 10u).IsOk() &&
         ValidateVertexStreamRange(480u, 48u, 48u, 10u).IsErr() &&
         ValidateVertexStreamRange(480u, 0u, 0u, 1u).IsErr() &&
         ValidateVertexStreamRange(480u, 0u, 3u, 1u).IsErr();
    ok = ok && ValidateParamPageRange(4u, 8u, 64u, 4u, 0u, 4u).IsOk() &&
         ValidateParamPageRange(16u, 8u, 64u, 4u, 0u, 4u).IsErr() &&
         ValidateParamPageRange(4u, 8u, 64u, 4u, 3u, 2u).IsErr();
    ok = ok && ValidateCurveTextureContract(256u, 4u, nova::rhi::Format::R32Float, 0u, 64u).IsOk() &&
         ValidateCurveTextureContract(128u, 4u, nova::rhi::Format::R32Float, 0u, 1u).IsErr() &&
         ValidateCurveTextureContract(256u, 4u, nova::rhi::Format::RGBA8Unorm, 0u, 1u).IsErr();
    ok = ok && ValidateIntegerAttributeWidth(PackageVertexFormat::Uint32, ReflectionScalar::U32, 1u, 32u).IsOk() &&
         ValidateIntegerAttributeWidth(PackageVertexFormat::Float32, ReflectionScalar::U32, 1u, 32u).IsErr() &&
         ValidateIntegerAttributeWidth(PackageVertexFormat::Uint16x2, ReflectionScalar::U32, 2u, 32u).IsErr();

    // Fail-closed NVSH load with zero allocator leaks.
    nova::HeapAllocator heap;
    {
        ShaderArtifactBundle bundle;
        const uint8_t truncated[4] = {'N', 'V', 'S', 'H'};
        ok = ok && bundle.LoadFromBytes(heap.Context(), nova::Span<const uint8_t>(truncated, sizeof(truncated))).IsErr();
        ok = ok && !bundle.IsLoaded() && bundle.Version() == 0u && bundle.VariantCount() == 0u;
    }
    ok = ok && heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u &&
         heap.InvalidDeallocationCount() == 0u && heap.CrossContextDeallocationCount() == 0u;

    return ok ? 0 : 1;
}
