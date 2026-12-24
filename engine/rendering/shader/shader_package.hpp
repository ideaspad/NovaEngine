#pragma once

#include <stddef.h>
#include <stdint.h>
#include <utility>

#include "binding/pipeline.hpp"
#include "device/rhi_types.hpp"
#include "memory/allocator.hpp"
#include "sequence/array.hpp"
#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "shader/shader_artifact.hpp"
#include "shader/shader_digest.hpp"
#include "shader/shader_inspector.hpp"
#include "shader/warmup_manifest.hpp"
#include "text/string.hpp"
#include "text/string_view.hpp"

namespace nova::shader {

inline constexpr uint32_t kShaderPackageSchemaVersion = 2u;
inline constexpr uint32_t kShaderPackageUnifiedSchemaVersion = 3u;
inline constexpr uint32_t kShaderPackageEngineCacheVersion = 1u;
inline constexpr size_t kMaxShaderPackageBytes = 4u * 1024u * 1024u;
inline constexpr size_t kMaxShaderPackageTableItems = 4096u;
inline constexpr uint32_t kMaxVertexInputLocations = 16u;
inline constexpr uint32_t kMaxDescriptorGroups = 4u;
inline constexpr uint32_t kMaxDescriptorBindings = 16u;
inline constexpr uint32_t kMaxComputeWorkgroupThreads = 1024u;
inline constexpr uint32_t kMaxComputeSharedMemoryBytes = 65536u;

// Shared diagnostic codes ordered strictly by SHADER_PACKAGE.md §5.
enum class ShaderPackageErrorCode : uint8_t {
    None = 0,
    Artifact = 1, // shader_artifact
    Schema = 2,   // shader_schema
    Target = 3,   // shader_target
    Stage = 4,    // shader_stage
    Program = 5,  // shader_program
    Pipeline = 6, // shader_pipeline
    Coverage = 7, // shader_coverage
    Device = 8,   // shader_device
};

[[nodiscard]] inline const char* ShaderPackageErrorCodeName(ShaderPackageErrorCode code) noexcept {
    switch (code) {
        case ShaderPackageErrorCode::None: return "ok";
        case ShaderPackageErrorCode::Artifact: return "shader_artifact";
        case ShaderPackageErrorCode::Schema: return "shader_schema";
        case ShaderPackageErrorCode::Target: return "shader_target";
        case ShaderPackageErrorCode::Stage: return "shader_stage";
        case ShaderPackageErrorCode::Program: return "shader_program";
        case ShaderPackageErrorCode::Pipeline: return "shader_pipeline";
        case ShaderPackageErrorCode::Coverage: return "shader_coverage";
        case ShaderPackageErrorCode::Device: return "shader_device";
    }
    return "shader_schema";
}

struct ShaderPackageDiagnostic {
    ShaderPackageErrorCode code = ShaderPackageErrorCode::None;
    ErrorCode errorCode = ErrorCode::Ok;
    uint32_t tableIndex = 0;
    String target;
    String backendType;
    String buildId;
    String relativePath;
    String fieldPath;
    String key;
    String expected;
    String actual;
    String message;

    void Reset() noexcept {
        code = ShaderPackageErrorCode::None;
        errorCode = ErrorCode::Ok;
        tableIndex = 0;
        target.Release();
        backendType.Release();
        buildId.Release();
        relativePath.Release();
        fieldPath.Release();
        key.Release();
        expected.Release();
        actual.Release();
        message.Release();
    }
};

struct TargetBackendProfile {
    StringView target{};
    StringView backendName{};
    uint32_t nvshVersion = 0;
    rhi::BackendType nvshBackend = rhi::BackendType::Null;
    ShaderPayloadFormat payloadFormat = ShaderPayloadFormat::Unknown;
    bool isEssl = false;
    bool isMetal = false;
    rhi::GraphicsProfile graphicsProfile = rhi::GraphicsProfile::Invalid;
};

// Resolve exact (target, backendType) tuple per SHADER_PACKAGE.md §1.
[[nodiscard]] bool ResolveTargetBackendProfile(StringView target,
                                               StringView backendName,
                                               TargetBackendProfile& outProfile) noexcept;

// Validate a package-root-relative path per SHADER_PACKAGE.md §1.
[[nodiscard]] bool IsValidPackageRelativePath(StringView path) noexcept;

// Validate a C23-01 buildId (1..63 UTF-8 bytes, no control chars or NUL).
[[nodiscard]] bool IsValidBuildId(StringView buildId) noexcept;

// Validate a 64-char lowercase hex SHA-256 string representing non-zero 32 bytes.
[[nodiscard]] bool ParseStrictLowerHexDigest(StringView hex, Digest32& outDigest) noexcept;

enum class ReflectionScalar : uint8_t {
    F32 = 0,
    I32 = 1,
    U32 = 2,
};

enum class ReflectionResourceKind : uint8_t {
    Buffer = 0,
    Texture = 1,
    Sampler = 2,
    StorageBufferRead = 3,
    StorageBufferReadWrite = 4,
    StorageTextureRead = 5,
    StorageTextureReadWrite = 6,
};

enum class ResourceAccess : uint8_t {
    ReadOnly = 0,
    ReadWrite = 1,
};

[[nodiscard]] constexpr bool IsStorageResourceKind(ReflectionResourceKind kind) noexcept {
    return kind == ReflectionResourceKind::StorageBufferRead ||
           kind == ReflectionResourceKind::StorageBufferReadWrite ||
           kind == ReflectionResourceKind::StorageTextureRead ||
           kind == ReflectionResourceKind::StorageTextureReadWrite;
}

[[nodiscard]] constexpr bool IsBufferResourceKind(ReflectionResourceKind kind) noexcept {
    return kind == ReflectionResourceKind::Buffer ||
           kind == ReflectionResourceKind::StorageBufferRead ||
           kind == ReflectionResourceKind::StorageBufferReadWrite;
}

[[nodiscard]] constexpr bool IsTextureResourceKind(ReflectionResourceKind kind) noexcept {
    return kind == ReflectionResourceKind::Texture ||
           kind == ReflectionResourceKind::StorageTextureRead ||
           kind == ReflectionResourceKind::StorageTextureReadWrite;
}

[[nodiscard]] constexpr bool IsWritableResourceKind(ReflectionResourceKind kind) noexcept {
    return kind == ReflectionResourceKind::StorageBufferReadWrite ||
           kind == ReflectionResourceKind::StorageTextureReadWrite;
}

[[nodiscard]] constexpr ResourceAccess ResourceAccessForKind(ReflectionResourceKind kind) noexcept {
    return IsWritableResourceKind(kind) ? ResourceAccess::ReadWrite : ResourceAccess::ReadOnly;
}

[[nodiscard]] constexpr uint32_t MetalWireKindForResource(ReflectionResourceKind kind) noexcept {
    if (IsBufferResourceKind(kind)) return 1u;
    if (IsTextureResourceKind(kind)) return 2u;
    return 3u;
}

enum class ComputeDrawMode : uint8_t {
    DirectInstanced = 0,
    IndirectIndexed = 1,
};

[[nodiscard]] inline const char* ComputeDrawModeName(ComputeDrawMode mode) noexcept {
    return mode == ComputeDrawMode::IndirectIndexed ? "IndirectIndexed" : "DirectInstanced";
}

enum class ComputeCapabilityBits : uint32_t {
    None = 0u,
    Compute = 1u << 0,
    StorageBuffer = 1u << 1,
    StorageTexture = 1u << 2,
    IndirectIndexed = 1u << 3,
    Subgroup = 1u << 4,
};

[[nodiscard]] constexpr ComputeCapabilityBits operator|(ComputeCapabilityBits a, ComputeCapabilityBits b) noexcept {
    return static_cast<ComputeCapabilityBits>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

[[nodiscard]] constexpr bool HasComputeCapability(ComputeCapabilityBits set, ComputeCapabilityBits bit) noexcept {
    return (static_cast<uint32_t>(set) & static_cast<uint32_t>(bit)) != 0u;
}

enum class PackageVertexFormat : uint8_t {
    Float32 = 0,
    Float32x2 = 1,
    Float32x3 = 2,
    Float32x4 = 3,
    Uint8x4 = 4,
    Uint16x2 = 5,
    Uint16x4 = 6,
    Uint32 = 7,
    Unorm8x4 = 8,
};

[[nodiscard]] uint32_t PackageVertexFormatByteSize(PackageVertexFormat fmt) noexcept;
[[nodiscard]] uint32_t PackageVertexFormatComponents(PackageVertexFormat fmt) noexcept;
[[nodiscard]] ReflectionScalar PackageVertexFormatScalar(PackageVertexFormat fmt) noexcept;
[[nodiscard]] bool PackageVertexFormatIsNormalized(PackageVertexFormat fmt) noexcept;
[[nodiscard]] bool ParsePackageVertexFormat(StringView text, PackageVertexFormat& outFmt) noexcept;
[[nodiscard]] const char* PackageVertexFormatName(PackageVertexFormat fmt) noexcept;
[[nodiscard]] rhi::VertexFormat ToRhiVertexFormat(PackageVertexFormat fmt) noexcept;

// Owning storage for an RHI neutral PipelineProgramDesc (RHI §5.5) + RHI vertex attributes
// materialized from a validated ShaderPackageManifest pipeline entry.
// Non-copyable so programDesc Spans can never dangle; move rebinds all internal Spans.
// Note: alias StringViews inside uniformBlocks/combinedSamplers borrow the source ShaderPackageManifest.
struct PreparedPipelineProgramDesc {
    Array<rhi::PipelineShaderInputDesc> inputs;
    Array<rhi::PipelineUniformRangeDesc> uniformRanges;
    Array<rhi::PipelineUniformBlockMapping> uniformBlocks;
    Array<rhi::PipelineCombinedSamplerMapping> combinedSamplers;
    Array<rhi::PipelineMetalBinding> metalBindings;
    Array<rhi::VertexAttribute> vertexAttributes;
    rhi::PipelineProgramDesc programDesc{};

    PreparedPipelineProgramDesc() = default;
    PreparedPipelineProgramDesc(const PreparedPipelineProgramDesc&) = delete;
    PreparedPipelineProgramDesc& operator=(const PreparedPipelineProgramDesc&) = delete;

    PreparedPipelineProgramDesc(PreparedPipelineProgramDesc&& other) noexcept
        : inputs(std::move(other.inputs)),
          uniformRanges(std::move(other.uniformRanges)),
          uniformBlocks(std::move(other.uniformBlocks)),
          combinedSamplers(std::move(other.combinedSamplers)),
          metalBindings(std::move(other.metalBindings)),
          vertexAttributes(std::move(other.vertexAttributes)),
          programDesc(other.programDesc) {
        RebindSpans();
        other.ClearSpans();
    }

    PreparedPipelineProgramDesc& operator=(PreparedPipelineProgramDesc&& other) noexcept {
        if (this != &other) {
            inputs = std::move(other.inputs);
            uniformRanges = std::move(other.uniformRanges);
            uniformBlocks = std::move(other.uniformBlocks);
            combinedSamplers = std::move(other.combinedSamplers);
            metalBindings = std::move(other.metalBindings);
            vertexAttributes = std::move(other.vertexAttributes);
            programDesc = other.programDesc;
            RebindSpans();
            other.ClearSpans();
        }
        return *this;
    }

    void RebindSpans() noexcept {
        programDesc.inputs = Span<const rhi::PipelineShaderInputDesc>(inputs.Data(), inputs.Size());
        programDesc.uniformRanges = Span<const rhi::PipelineUniformRangeDesc>(uniformRanges.Data(), uniformRanges.Size());
        programDesc.uniformBlocks = Span<const rhi::PipelineUniformBlockMapping>(uniformBlocks.Data(), uniformBlocks.Size());
        programDesc.combinedSamplers =
                Span<const rhi::PipelineCombinedSamplerMapping>(combinedSamplers.Data(), combinedSamplers.Size());
        programDesc.metalBindings = Span<const rhi::PipelineMetalBinding>(metalBindings.Data(), metalBindings.Size());
    }

    void ClearSpans() noexcept {
        programDesc.inputs = {};
        programDesc.uniformRanges = {};
        programDesc.uniformBlocks = {};
        programDesc.combinedSamplers = {};
        programDesc.metalBindings = {};
    }
};

struct AttachmentSelectionFilter {
    Span<const rhi::Format> colorFormats{};
    rhi::Format depthFormat = rhi::Format::Undefined;
    uint32_t sampleCount = 1u;
};

enum class PipelineUseSource : uint8_t {
    Builtin = 0,
    Project = 1,
};

struct DiskCacheHeaderV2 {
    String backendType;
    String buildId;
    uint32_t engineCacheVersion = 0;
    bool hasGpuVendorId = false;
    uint32_t gpuVendorId = 0;
    bool hasDeviceId = false;
    uint32_t deviceId = 0;
    bool hasDriverVersion = false;
    String driverVersion;

    // Cross-session reuse is only allowed when runtime GPU/driver identity is non-null and exact-matches.
    [[nodiscard]] bool MatchesRuntime(const DiskCacheIdentity& runtime,
                                      StringView expectedBackendName) const noexcept;
};

struct StageReflectionInput {
    uint32_t location = 0;
    ReflectionScalar scalar = ReflectionScalar::F32;
    uint32_t components = 0;
};

struct UboMemberReflection {
    String name;
    ReflectionScalar scalar = ReflectionScalar::F32;
    uint32_t rows = 0;
    uint32_t columns = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    uint32_t count = 1;
    uint32_t arrayStride = 0;
    uint32_t matrixStride = 0;
    bool rowMajor = false;
};

struct StageReflectionResource {
    uint32_t group = 0;
    uint32_t binding = 0;
    ReflectionResourceKind kind = ReflectionResourceKind::Buffer;
    uint32_t byteSize = 0;
    Array<UboMemberReflection> members;
};

struct StageReflectionBlock {
    uint32_t group = 0;
    uint32_t binding = 0;
    String name;
    bool mayOptimize = false;
};

struct StageReflectionPair {
    uint32_t imageGroup = 0;
    uint32_t imageBinding = 0;
    uint32_t samplerGroup = 0;
    uint32_t samplerBinding = 0;
    String name;
    bool mayOptimize = false;
};

struct StageMetalBinding {
    uint32_t group = 0;
    uint32_t binding = 0;
    uint32_t element = 0;
    ReflectionResourceKind kind = ReflectionResourceKind::Buffer;
    uint32_t index = 0;
};

struct StageReflection {
    Array<StageReflectionInput> inputs;
    Array<StageReflectionResource> resources;
    Array<StageReflectionBlock> blocks;
    Array<StageReflectionPair> pairs;
    Array<StageMetalBinding> metalBindings;
};

struct PathDigestPair {
    String path;
    Digest32 sha256{};
};

struct DefinePair {
    String name;
    String value;
};

struct ToolRecord {
    String name;
    String version;
    Digest32 sha256{};
};

struct ToolOptionRecord {
    String toolName;
    Array<String> args;
};

struct StageRequestV2 {
    String shaderId;
    PathDigestPair source;
    String sourceEntry;
    Array<PathDigestPair> dependencies;
    Array<DefinePair> defines;
    Array<ToolRecord> tools;
    Array<ToolOptionRecord> options;
};

struct StageRecordV2 {
    String variantKey;
    rhi::ShaderStage stage = rhi::ShaderStage::None;
    String entryPoint;
    ShaderSurfaceKind outputOrientation = ShaderSurfaceKind::Direct;
    String bundlePath;
    uint32_t nvshVersion = 0;
    Digest32 payloadSha256{};
    Digest32 layoutSha256{};
    Digest32 reflectionSha256{};
    StageRequestV2 request;
    StageReflection reflection;
};

struct ProgramResourceEntry {
    uint32_t group = 0;
    uint32_t binding = 0;
    ReflectionResourceKind kind = ReflectionResourceKind::Buffer;
    uint32_t byteSize = 0;
    Array<UboMemberReflection> members;
    uint32_t stageVisibility = 0; // bit 1 = vertex, bit 2 = fragment
};

struct ProgramBindingAlias {
    uint32_t stageBit = 0; // 1 = VS, 2 = FS
    String name;
    bool mayOptimize = false;
};

struct ProgramBlockMapping {
    uint32_t group = 0;
    uint32_t binding = 0;
    uint32_t point = 0;
    Array<ProgramBindingAlias> aliases;
};

struct ProgramPairMapping {
    uint32_t imageGroup = 0;
    uint32_t imageBinding = 0;
    uint32_t samplerGroup = 0;
    uint32_t samplerBinding = 0;
    uint32_t unit = 0;
    Array<ProgramBindingAlias> aliases;
};

struct ProgramMetalBinding {
    uint32_t stageBit = 0;
    uint32_t group = 0;
    uint32_t binding = 0;
    uint32_t element = 0;
    ReflectionResourceKind kind = ReflectionResourceKind::Buffer;
    uint32_t index = 0;
};

struct ProgramMapping {
    Array<ProgramBlockMapping> blocks;
    Array<ProgramPairMapping> pairs;
    Array<ProgramMetalBinding> metalBindings;
};

struct ProgramRecordV2 {
    String programKey;
    String vsKey;
    String fsKey;
    uint32_t vsIndex = 0;
    uint32_t fsIndex = 0;
    Array<StageReflectionInput> inputs;
    Array<ProgramResourceEntry> materialLayout;
    ProgramMapping mapping;
    Digest32 mappingSha256{};
    Array<String> linkOptions;
};

struct PackageVertexAttribute {
    uint32_t location = 0;
    uint32_t bufferSlot = 0;
    PackageVertexFormat format = PackageVertexFormat::Float32;
    uint32_t offset = 0;
};

struct PipelineRecordV2 {
    String pipelineKey;
    String programKey;
    uint32_t programIndex = 0;
    Array<rhi::VertexBufferLayout> vertexBuffers;
    Array<PackageVertexAttribute> vertexAttributes;
    rhi::PrimitiveState primitive{};
    rhi::DepthStencilState depthStencil{};
    Array<rhi::ColorTargetState> colorTargets;
    uint32_t sampleCount = 1;
};

struct PipelineUseV2 {
    PipelineUseSource source = PipelineUseSource::Builtin;
    String materialId;
    String passId;
    String sceneId;
    WarmupTier tier = WarmupTier::Bootstrap;
    uint32_t slotCountK = 0;
    String pipelineKey;
    uint32_t pipelineIndex = 0;
};

struct ComputePipelineRecord {
    String computePipelineKey;
    String csKey;
    uint32_t csIndex = 0;
    uint32_t workgroupSize[3] = {0u, 0u, 0u};
    uint32_t sharedMemoryBytes = 0;
    ComputeCapabilityBits requiredCapabilities = ComputeCapabilityBits::None;
    Array<String> requiredCapabilityNames;
    Array<ProgramResourceEntry> layout;
    ProgramMapping mapping;
    Digest32 mappingSha256{};
    Digest32 outputLayoutSha256{};
};

struct ComputeUseRecord {
    PipelineUseSource source = PipelineUseSource::Builtin;
    String materialId;
    String passId;
    String sceneId;
    WarmupTier tier = WarmupTier::Bootstrap;
    ComputeDrawMode drawMode = ComputeDrawMode::DirectInstanced;
    String pairedGraphicsPipelineKey;
    uint32_t pairedGraphicsPipelineIndex = UINT32_MAX;
    String computePipelineKey;
    uint32_t computePipelineIndex = 0;
};

// Pure canonical JSON serialization & SHA-256 helper matching SHADER_PACKAGE.md §1/§3/§6.
[[nodiscard]] Result<void> SerializeProgramMappingCanonical(AllocatorContext allocator,
                                                            const ProgramMapping& mapping,
                                                            String& outCanonicalJson,
                                                            Digest32& outSha256) noexcept;

// Independently merge VS (stageBit=1) and FS (stageBit=2) reflections into program-level
// materialLayout and mapping + SHA-256 per SHADER_PACKAGE.md §3 & §6.
[[nodiscard]] Result<void> MergeStageReflections(AllocatorContext allocator,
                                                 const StageReflection& vs,
                                                 const StageReflection& fs,
                                                 bool isEssl,
                                                 bool isMetal,
                                                 Array<ProgramResourceEntry>& outMaterialLayout,
                                                 ProgramMapping& outMapping,
                                                 Digest32& outMappingSha256,
                                                 ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

// Strict zero-STL parser, independent hash verifier, and reachability closure checker for
// pso_prewarm.json v2 (docs/architecture/SHADER_PACKAGE.md).
class ShaderPackageManifest {
public:
    ShaderPackageManifest() noexcept = default;
    ~ShaderPackageManifest() noexcept { Reset(); }

    ShaderPackageManifest(const ShaderPackageManifest&) = delete;
    ShaderPackageManifest& operator=(const ShaderPackageManifest&) = delete;
    ShaderPackageManifest(ShaderPackageManifest&& other) noexcept = default;
    ShaderPackageManifest& operator=(ShaderPackageManifest&& other) noexcept = default;

    // Atomically parse and verify canonical C(root) pso_prewarm.json v2.
    // On any error, *this remains completely untouched.
    [[nodiscard]] Result<void> LoadFromCanonicalJson(AllocatorContext allocator,
                                                     StringView jsonBytes,
                                                     ShaderPackageDiagnostic* outDiag = nullptr) noexcept;

    // Cross-verify one NVSH v1 or Metal v2 bundle against exactly the stages at bundlePath.
    // Rejects BackendType::Auto, mismatched backend/stage/entry/orientation/flags/digests/remaps.
    [[nodiscard]] Result<size_t> ValidateBundleForPath(const ShaderArtifactBundle& bundle,
                                                       StringView bundlePath,
                                                       ShaderPackageDiagnostic* outDiag = nullptr) const noexcept;

    // Select candidate use indices matching (source, materialId, passId, orientation, attachments)
    // sorted by descending k, checking device per-stage and combined sampler/UBO limits.
    // Populates outCandidateUseIndices with legal candidates in descending k order.
    [[nodiscard]] Result<size_t> SelectLegalCandidatesForUse(
            AllocatorContext allocator,
            PipelineUseSource source,
            StringView materialId,
            StringView passId,
            StringView sceneId,
            ShaderSurfaceKind orientation,
            const rhi::Limits& deviceLimits,
            Array<uint32_t>& outCandidateUseIndices,
            ShaderPackageDiagnostic* outDiag = nullptr,
            const AttachmentSelectionFilter* attachmentFilter = nullptr) const noexcept;

    // Select candidate compute use indices matching (source, materialId, passId, sceneId, drawMode)
    // while checking device features, workgroup limits, storage binding sizes, and indirect capability.
    [[nodiscard]] Result<size_t> SelectLegalComputeCandidatesForUse(
            AllocatorContext allocator,
            PipelineUseSource source,
            StringView materialId,
            StringView passId,
            StringView sceneId,
            ComputeDrawMode drawMode,
            const rhi::Limits& deviceLimits,
            rhi::Feature deviceFeatures,
            bool supportsDrawIndexedIndirect,
            Array<uint32_t>& outCandidateComputeUseIndices,
            ShaderPackageDiagnostic* outDiag = nullptr) const noexcept;

    // Collect all declared project shaderPasses uses (optional sceneId filter when non-empty) for TD-019.
    [[nodiscard]] Result<size_t> CollectProjectUses(
            AllocatorContext allocator,
            StringView sceneId,
            Array<uint32_t>& outUseIndices) const noexcept;

    // Exact lookup of a graphics use matching (source, materialId, passId, orientation, slotCountK[, sceneId]).
    [[nodiscard]] const PipelineUseV2* FindUse(
            PipelineUseSource source,
            StringView materialId,
            StringView passId,
            ShaderSurfaceKind orientation,
            uint32_t slotCountK,
            StringView sceneId = {}) const noexcept;

    // Convert a validated pipeline entry into G02's versioned neutral rhi::PipelineProgramDesc
    // and rhi::VertexAttribute array ready for RenderPipelineDesc.
    [[nodiscard]] Result<void> BuildRhiPipelineProgramDesc(
            AllocatorContext allocator,
            size_t pipelineIndex,
            PreparedPipelineProgramDesc& outPrepared,
            ShaderPackageDiagnostic* outDiag = nullptr) const noexcept;

    void Reset() noexcept;

    [[nodiscard]] bool IsLoaded() const noexcept { return m_loaded; }
    [[nodiscard]] uint32_t SchemaVersion() const noexcept { return m_schemaVersion; }
    [[nodiscard]] StringView Target() const noexcept { return m_target.View(); }
    [[nodiscard]] StringView BackendName() const noexcept { return m_backendName.View(); }
    [[nodiscard]] const TargetBackendProfile& Profile() const noexcept { return m_profile; }
    [[nodiscard]] StringView BuildId() const noexcept { return m_buildId.View(); }
    [[nodiscard]] const DiskCacheHeaderV2& Header() const noexcept { return m_header; }
    [[nodiscard]] const Digest32& ManifestSha256() const noexcept { return m_manifestSha256; }

    [[nodiscard]] size_t StageCount() const noexcept { return m_stages.Size(); }
    [[nodiscard]] const StageRecordV2* Stage(size_t index) const noexcept { return m_stages.TryGet(index); }
    [[nodiscard]] const StageRecordV2* FindStage(StringView variantKey) const noexcept;

    [[nodiscard]] size_t ProgramCount() const noexcept { return m_programs.Size(); }
    [[nodiscard]] const ProgramRecordV2* Program(size_t index) const noexcept { return m_programs.TryGet(index); }
    [[nodiscard]] const ProgramRecordV2* FindProgram(StringView programKey) const noexcept;

    [[nodiscard]] size_t PipelineCount() const noexcept { return m_pipelines.Size(); }
    [[nodiscard]] const PipelineRecordV2* Pipeline(size_t index) const noexcept { return m_pipelines.TryGet(index); }
    [[nodiscard]] const PipelineRecordV2* FindPipeline(StringView pipelineKey) const noexcept;

    [[nodiscard]] size_t UseCount() const noexcept { return m_uses.Size(); }
    [[nodiscard]] const PipelineUseV2* Use(size_t index) const noexcept { return m_uses.TryGet(index); }

    [[nodiscard]] size_t ComputePipelineCount() const noexcept { return m_computePipelines.Size(); }
    [[nodiscard]] const ComputePipelineRecord* ComputePipeline(size_t index) const noexcept {
        return m_computePipelines.TryGet(index);
    }
    [[nodiscard]] const ComputePipelineRecord* FindComputePipeline(StringView computePipelineKey) const noexcept;

    [[nodiscard]] size_t ComputeUseCount() const noexcept { return m_computeUses.Size(); }
    [[nodiscard]] const ComputeUseRecord* ComputeUse(size_t index) const noexcept {
        return m_computeUses.TryGet(index);
    }
    [[nodiscard]] bool HasComputeUses() const noexcept { return !m_computeUses.IsEmpty(); }

    [[nodiscard]] Span<const String> BootstrapPipelines() const noexcept {
        return Span<const String>(m_tierBootstrap.Data(), m_tierBootstrap.Size());
    }
    [[nodiscard]] Span<const String> ScenePipelines() const noexcept {
        return Span<const String>(m_tierScene.Data(), m_tierScene.Size());
    }
    [[nodiscard]] Span<const String> OptionalPipelines() const noexcept {
        return Span<const String>(m_tierOptional.Data(), m_tierOptional.Size());
    }
    [[nodiscard]] Span<const String> BuiltinPipelines() const noexcept {
        return Span<const String>(m_builtinPipelines.Data(), m_builtinPipelines.Size());
    }
    [[nodiscard]] Span<const String> RequiredVariants() const noexcept {
        return Span<const String>(m_requiredVariants.Data(), m_requiredVariants.Size());
    }

private:
    uint32_t m_schemaVersion = 0;
    String m_target;
    String m_backendName;
    TargetBackendProfile m_profile{};
    String m_buildId;
    DiskCacheHeaderV2 m_header{};
    Digest32 m_manifestSha256{};
    Array<StageRecordV2> m_stages;
    Array<ProgramRecordV2> m_programs;
    Array<PipelineRecordV2> m_pipelines;
    Array<PipelineUseV2> m_uses;
    Array<ComputePipelineRecord> m_computePipelines;
    Array<ComputeUseRecord> m_computeUses;
    Array<String> m_tierBootstrap;
    Array<String> m_tierScene;
    Array<String> m_tierOptional;
    Array<String> m_builtinPipelines;
    Array<String> m_requiredVariants;
    bool m_loaded = false;
};

} // namespace nova::shader
