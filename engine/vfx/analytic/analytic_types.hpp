#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "binding/pipeline.hpp"
#include "device/device.hpp"
#include "device/handles.hpp"
#include "device/rhi_types.hpp"
#include "emitter.hpp"
#include "math/transform2d.hpp"
#include "math/vec2.hpp"
#include "sequence/error.hpp"
#include "sequence/fixed_array.hpp"
#include "sequence/span.hpp"
#include "text/string_view.hpp"

namespace nova::vfx::analytic {

inline constexpr uint32_t kAnalyticBirthRecordBytes = 64u;
inline constexpr uint32_t kAnalyticFrameUniformBytes = 128u;
inline constexpr uint32_t kAnalyticViewportUniformBytes = 32u;
inline constexpr uint32_t kAnalyticGeometryVertexBytes = 20u;
inline constexpr uint32_t kAnalyticMaxLiveAgeSteps = 1u << 24u;
inline constexpr uint32_t kAnalyticCurveTableWidth = 256u;
inline constexpr uint32_t kAnalyticCurveDefaultHeight = 8u;
inline constexpr uint32_t kAnalyticMaxCurveRecordsPerRow = 64u;
inline constexpr uint32_t kAnalyticCurveRowBytes = kAnalyticCurveTableWidth * sizeof(float);

// Canonical curve row assignments in the R32Float analytic curve page (particle-analytic.md §3.1).
inline constexpr uint32_t kCurveRowVelX = 0u;
inline constexpr uint32_t kCurveRowVelY = 1u;
inline constexpr uint32_t kCurveRowAlpha = 2u;
inline constexpr uint32_t kCurveRowSizeMin = 3u;
inline constexpr uint32_t kCurveRowSizeMax = 4u;

// Deterministic RNG channel indices (docs/architecture/presentation/vfx.md §4.2).
inline constexpr uint32_t kRngChannelLifetime = 1u;
inline constexpr uint32_t kRngChannelShapeX = 2u;
inline constexpr uint32_t kRngChannelShapeY = 3u;
inline constexpr uint32_t kRngChannelShapeZ = 4u;
inline constexpr uint32_t kRngChannelVelX = 5u;
inline constexpr uint32_t kRngChannelVelY = 6u;
inline constexpr uint32_t kRngChannelRadialSpeed = 7u;
inline constexpr uint32_t kRngChannelSizeX = 8u;
inline constexpr uint32_t kRngChannelSizeY = 9u;
inline constexpr uint32_t kRngChannelInitAngle = 10u;
inline constexpr uint32_t kRngChannelCenterRadialDir = 11u;
inline constexpr uint32_t kRngChannelInitAngularVel = 12u;
inline constexpr uint32_t kRngChannelInitColorR = 13u;
inline constexpr uint32_t kRngChannelInitColorG = 14u;
inline constexpr uint32_t kRngChannelInitColorB = 15u;
inline constexpr uint32_t kRngChannelInitColorA = 16u;
inline constexpr uint32_t kRngChannelVelCurveWeightX = 32u;
inline constexpr uint32_t kRngChannelVelCurveWeightY = 33u;
inline constexpr uint32_t kRngChannelSizeCurveWeightX = 34u;
inline constexpr uint32_t kRngChannelSizeCurveWeightY = 35u;
inline constexpr uint32_t kRngChannelAngularVelCurveWeight = 36u;

// 64-byte analytic birth record bound at vertex slot 1 with per-instance step rate 1.
// Locations 3..9 map directly to the Slang / GLSL ES 3.00 analytic vertex shader
// (docs/architecture/presentation/particle-analytic.md §2.1 & vfx.md §5.1).
struct alignas(16) AnalyticBirthRecord {
    float posX = 0.0f;             // loc 3.x @ 0
    float posY = 0.0f;             // loc 3.y @ 4
    float velX = 0.0f;             // loc 3.z @ 8
    float velY = 0.0f;             // loc 3.w @ 12
    float sizeX = 1.0f;            // loc 4.x @ 16
    float sizeY = 1.0f;            // loc 4.y @ 20
    float initAngle = 0.0f;        // loc 4.z @ 24
    float baseAngularVel = 0.0f;   // loc 4.w @ 28
    float lifetimeSec = 1.0f;      // loc 5.x @ 32
    float depth = 0.0f;            // loc 5.y @ 36
    float orbitRadius = 0.0f;      // loc 5.z @ 40
    float orbitPhase = 0.0f;       // loc 5.w @ 44
    uint32_t birthStepLo = 0u;     // loc 6   @ 48 (Uint32)
    uint32_t birthSeqLo = 0u;      // loc 7   @ 52 (Uint32)
    uint32_t birthSeqHi = 0u;      // loc 8   @ 56 (Uint32)
    uint32_t initialColorRGBA = 0xFFFFFFFFu; // loc 9 @ 60 (Uint32 linear RGBA8, R in LSB)
};
static_assert(sizeof(AnalyticBirthRecord) == kAnalyticBirthRecordBytes);
static_assert(alignof(AnalyticBirthRecord) == 16u);
static_assert(offsetof(AnalyticBirthRecord, posX) == 0u);
static_assert(offsetof(AnalyticBirthRecord, posY) == 4u);
static_assert(offsetof(AnalyticBirthRecord, velX) == 8u);
static_assert(offsetof(AnalyticBirthRecord, velY) == 12u);
static_assert(offsetof(AnalyticBirthRecord, sizeX) == 16u);
static_assert(offsetof(AnalyticBirthRecord, sizeY) == 20u);
static_assert(offsetof(AnalyticBirthRecord, initAngle) == 24u);
static_assert(offsetof(AnalyticBirthRecord, baseAngularVel) == 28u);
static_assert(offsetof(AnalyticBirthRecord, lifetimeSec) == 32u);
static_assert(offsetof(AnalyticBirthRecord, depth) == 36u);
static_assert(offsetof(AnalyticBirthRecord, orbitRadius) == 40u);
static_assert(offsetof(AnalyticBirthRecord, orbitPhase) == 44u);
static_assert(offsetof(AnalyticBirthRecord, birthStepLo) == 48u);
static_assert(offsetof(AnalyticBirthRecord, birthSeqLo) == 52u);
static_assert(offsetof(AnalyticBirthRecord, birthSeqHi) == 56u);
static_assert(offsetof(AnalyticBirthRecord, initialColorRGBA) == 60u);

// 128-byte VS constant block bound at group 1 binding 1 (particle-analytic.md §2.2).
// Every row is 16 bytes for std140 parity across SPIR-V, GLSL ES 3.00, DXIL, and MSL.
struct alignas(16) AnalyticFrameUniforms {
    uint32_t completedStepLo = 0u;
    uint32_t instanceSeedLo = 0u;
    uint32_t instanceSeedHi = 0u;
    uint32_t emitterIdLo = 0u;

    uint32_t emitterIdHi = 0u;
    uint32_t velXCurveRow = kCurveRowVelX;
    uint32_t velYCurveRow = kCurveRowVelY;
    uint32_t alphaCurveRow = kCurveRowAlpha;

    float stepSec = 1.0f / 60.0f;
    float accelX = 0.0f;
    float accelY = 0.0f;
    float orbitAngularVel = 0.0f;

    // Simulation-plane to viewport-pixel 2D affine rows: dot(row.xyz, float3(x, y, 1)), w = 0.
    float affineRow0[4] = {1.0f, 0.0f, 0.0f, 0.0f};
    float affineRow1[4] = {0.0f, 1.0f, 0.0f, 0.0f};

    uint32_t velXRecordCount = 2u;
    uint32_t velYRecordCount = 2u;
    uint32_t alphaRecordCount = 2u;
    uint32_t curveTableHeight = kAnalyticCurveDefaultHeight;

    uint32_t sizeMinCurveRow = kCurveRowSizeMin;
    uint32_t sizeMaxCurveRow = kCurveRowSizeMax;
    uint32_t sizeMinRecordCount = 2u;
    uint32_t sizeMaxRecordCount = 2u;

    float tintRGBA[4] = {1.0f, 1.0f, 1.0f, 1.0f};
};
static_assert(sizeof(AnalyticFrameUniforms) == kAnalyticFrameUniformBytes);
static_assert(alignof(AnalyticFrameUniforms) == 16u);
static_assert(offsetof(AnalyticFrameUniforms, completedStepLo) == 0u);
static_assert(offsetof(AnalyticFrameUniforms, emitterIdHi) == 16u);
static_assert(offsetof(AnalyticFrameUniforms, stepSec) == 32u);
static_assert(offsetof(AnalyticFrameUniforms, affineRow0) == 48u);
static_assert(offsetof(AnalyticFrameUniforms, affineRow1) == 64u);
static_assert(offsetof(AnalyticFrameUniforms, velXRecordCount) == 80u);
static_assert(offsetof(AnalyticFrameUniforms, sizeMinCurveRow) == 96u);
static_assert(offsetof(AnalyticFrameUniforms, tintRGBA) == 112u);

// Local-space 20-byte geometry vertex matching Renderer2D Vertex2D layout (slot 0, per-vertex).
struct AnalyticGeomVertex {
    float x = 0.0f;
    float y = 0.0f;
    uint32_t colorRGBA = 0xFFFFFFFFu;
    float u = 0.0f;
    float v = 0.0f;
};
static_assert(sizeof(AnalyticGeomVertex) == kAnalyticGeometryVertexBytes);
static_assert(offsetof(AnalyticGeomVertex, x) == 0u);
static_assert(offsetof(AnalyticGeomVertex, y) == 4u);
static_assert(offsetof(AnalyticGeomVertex, colorRGBA) == 8u);
static_assert(offsetof(AnalyticGeomVertex, u) == 12u);
static_assert(offsetof(AnalyticGeomVertex, v) == 16u);

enum class AnalyticGeometryKind : uint8_t {
    Quad = 0u,
    SharedMesh = 1u,
};

struct AnalyticGeometrySlice {
    AnalyticGeometryKind kind = AnalyticGeometryKind::Quad;
    rhi::BufferHandle vertexBuffer{};
    rhi::BufferHandle indexBuffer{};
    uint64_t vertexByteOffset = 0u;
    uint64_t indexByteOffset = 0u;
    uint32_t vertexCount = 0u;
    uint32_t indexCount = 0u;
    rhi::IndexFormat indexFormat = rhi::IndexFormat::Uint16;
    uint32_t maxIndexValue = 0u;
};

// Unit quad with corners at +/-0.5, white vertex color, and caller-provided UV rectangle.
struct AnalyticUnitQuadData {
    FixedArray<AnalyticGeomVertex, 4> vertices{};
    FixedArray<uint16_t, 6> indices{};
};

[[nodiscard]] inline AnalyticUnitQuadData MakeAnalyticUnitQuad(float u0 = 0.0f, float v0 = 0.0f,
                                                               float u1 = 1.0f, float v1 = 1.0f) noexcept {
    AnalyticUnitQuadData q{};
    q.vertices[0] = AnalyticGeomVertex{-0.5f, -0.5f, 0xFFFFFFFFu, u0, v0};
    q.vertices[1] = AnalyticGeomVertex{0.5f, -0.5f, 0xFFFFFFFFu, u1, v0};
    q.vertices[2] = AnalyticGeomVertex{0.5f, 0.5f, 0xFFFFFFFFu, u1, v1};
    q.vertices[3] = AnalyticGeomVertex{-0.5f, 0.5f, 0xFFFFFFFFu, u0, v1};
    q.indices[0] = 0u;
    q.indices[1] = 1u;
    q.indices[2] = 2u;
    q.indices[3] = 0u;
    q.indices[4] = 2u;
    q.indices[5] = 3u;
    return q;
}

inline void SetAffineFromMat3(AnalyticFrameUniforms& uniforms, const Mat3& m) noexcept {
    uniforms.affineRow0[0] = m.m[0][0];
    uniforms.affineRow0[1] = m.m[0][1];
    uniforms.affineRow0[2] = m.m[0][2];
    uniforms.affineRow0[3] = 0.0f;
    uniforms.affineRow1[0] = m.m[1][0];
    uniforms.affineRow1[1] = m.m[1][1];
    uniforms.affineRow1[2] = m.m[1][2];
    uniforms.affineRow1[3] = 0.0f;
}

// Dual-stream vertex layout spec: slot 0 = 20 B Vertex2D, slot 1 = 64 B AnalyticBirthRecord.
struct AnalyticDualStreamLayoutSpec {
    FixedArray<rhi::VertexBufferLayout, 2> buffers{};
    FixedArray<rhi::VertexAttribute, 10> attributes{};
    uint32_t attributeCount = 10u;

    [[nodiscard]] rhi::VertexLayoutDesc Desc() const noexcept {
        return rhi::VertexLayoutDesc{
            buffers.AsSpan(),
            Span<const rhi::VertexAttribute>(attributes.Data(), attributeCount),
        };
    }
};

// Full shader variant includes locations 0..9 (with birthSeqLo/Hi at 7, 8).
// No-RNG variant may omit locations 7 & 8 while keeping location 9 at offset 60 and stride 64.
[[nodiscard]] inline AnalyticDualStreamLayoutSpec MakeAnalyticDualStreamLayout(bool includeRngSeq = true) noexcept {
    AnalyticDualStreamLayoutSpec spec{};
    spec.buffers[0] = rhi::VertexBufferLayout{0u, kAnalyticGeometryVertexBytes, false};
    spec.buffers[1] = rhi::VertexBufferLayout{1u, kAnalyticBirthRecordBytes, true};

    uint32_t idx = 0u;
    spec.attributes[idx++] = rhi::VertexAttribute{0u, 0u, rhi::VertexFormat::Float32x2, 0u};
    spec.attributes[idx++] = rhi::VertexAttribute{1u, 0u, rhi::VertexFormat::Unorm8x4, 8u};
    spec.attributes[idx++] = rhi::VertexAttribute{2u, 0u, rhi::VertexFormat::Float32x2, 12u};
    spec.attributes[idx++] = rhi::VertexAttribute{3u, 1u, rhi::VertexFormat::Float32x4, 0u};
    spec.attributes[idx++] = rhi::VertexAttribute{4u, 1u, rhi::VertexFormat::Float32x4, 16u};
    spec.attributes[idx++] = rhi::VertexAttribute{5u, 1u, rhi::VertexFormat::Float32x4, 32u};
    spec.attributes[idx++] = rhi::VertexAttribute{6u, 1u, rhi::VertexFormat::Uint32, 48u};
    if (includeRngSeq) {
        spec.attributes[idx++] = rhi::VertexAttribute{7u, 1u, rhi::VertexFormat::Uint32, 52u};
        spec.attributes[idx++] = rhi::VertexAttribute{8u, 1u, rhi::VertexFormat::Uint32, 56u};
    }
    spec.attributes[idx++] = rhi::VertexAttribute{9u, 1u, rhi::VertexFormat::Uint32, 60u};
    spec.attributeCount = idx;
    return spec;
}

enum class AnalyticRejectReason : uint8_t {
    None = 0u,
    InvalidLayoutStride = 1u,
    InvalidLayoutStepRate = 2u,
    WrongIntegerInterpretation = 3u,
    MissingRequiredAttribute = 4u,
    DuplicateAttributeLocation = 5u,
    AttributeOutOfStride = 6u,
    MissingCurveSlot = 7u,
    MissingVertexTextureUnits = 8u,
    MissingFragmentTextureUnits = 9u,
    MissingCombinedTextureUnits = 10u,
    R32FloatNotSampleable = 11u,
    CurveTextureDimensionExceeded = 12u,
    UniformBlockBudgetExceeded = 13u,
    VertexBufferOrAttrLimitExceeded = 14u,
    IntegerVertexInputUnsupported = 15u,
    RequiresHistoryOrFeedback = 16u,
    LiveAgeExceeds24BitBound = 17u,
    BufferRangeOutOfBounds = 18u,
    PagePoolExhausted = 19u,
    DeviceLost = 20u,
    InvalidGeometrySlice = 21u,
    NoEquivalentCpuFallback = 22u,
};

[[nodiscard]] inline const char* AnalyticRejectReasonName(AnalyticRejectReason reason) noexcept {
    switch (reason) {
        case AnalyticRejectReason::None: return "None";
        case AnalyticRejectReason::InvalidLayoutStride: return "InvalidLayoutStride";
        case AnalyticRejectReason::InvalidLayoutStepRate: return "InvalidLayoutStepRate";
        case AnalyticRejectReason::WrongIntegerInterpretation: return "WrongIntegerInterpretation";
        case AnalyticRejectReason::MissingRequiredAttribute: return "MissingRequiredAttribute";
        case AnalyticRejectReason::DuplicateAttributeLocation: return "DuplicateAttributeLocation";
        case AnalyticRejectReason::AttributeOutOfStride: return "AttributeOutOfStride";
        case AnalyticRejectReason::MissingCurveSlot: return "MissingCurveSlot";
        case AnalyticRejectReason::MissingVertexTextureUnits: return "MissingVertexTextureUnits";
        case AnalyticRejectReason::MissingFragmentTextureUnits: return "MissingFragmentTextureUnits";
        case AnalyticRejectReason::MissingCombinedTextureUnits: return "MissingCombinedTextureUnits";
        case AnalyticRejectReason::R32FloatNotSampleable: return "R32FloatNotSampleable";
        case AnalyticRejectReason::CurveTextureDimensionExceeded: return "CurveTextureDimensionExceeded";
        case AnalyticRejectReason::UniformBlockBudgetExceeded: return "UniformBlockBudgetExceeded";
        case AnalyticRejectReason::VertexBufferOrAttrLimitExceeded: return "VertexBufferOrAttrLimitExceeded";
        case AnalyticRejectReason::IntegerVertexInputUnsupported: return "IntegerVertexInputUnsupported";
        case AnalyticRejectReason::RequiresHistoryOrFeedback: return "RequiresHistoryOrFeedback";
        case AnalyticRejectReason::LiveAgeExceeds24BitBound: return "LiveAgeExceeds24BitBound";
        case AnalyticRejectReason::BufferRangeOutOfBounds: return "BufferRangeOutOfBounds";
        case AnalyticRejectReason::PagePoolExhausted: return "PagePoolExhausted";
        case AnalyticRejectReason::DeviceLost: return "DeviceLost";
        case AnalyticRejectReason::InvalidGeometrySlice: return "InvalidGeometrySlice";
        case AnalyticRejectReason::NoEquivalentCpuFallback: return "NoEquivalentCpuFallback";
    }
    return "Unknown";
}

struct AnalyticLayoutDiagnostic {
    bool valid = false;
    AnalyticRejectReason reason = AnalyticRejectReason::None;
    uint32_t location = 0u;
    uint32_t bufferSlot = 0u;
    uint64_t expectedOffset = 0u;
    uint64_t actualOffset = 0u;
    rhi::VertexFormat expectedFormat = rhi::VertexFormat::Float32;
    rhi::VertexFormat actualFormat = rhi::VertexFormat::Float32;
    StringView detail{};
};

// Validates dual-stream layout strictly before pipeline/draw use:
// rejects 1-byte short stride, Float32 on integer locations 6..9, missing high word (loc 8),
// wrong buffer slot/step rate, duplicate locations, or attribute overflow past stride.
[[nodiscard]] inline AnalyticLayoutDiagnostic ValidateAnalyticDualStreamLayout(
    const rhi::VertexLayoutDesc& desc, bool requireRngSeq = true) noexcept {
    AnalyticLayoutDiagnostic diag{};

    const rhi::VertexBufferLayout* slot0 = nullptr;
    const rhi::VertexBufferLayout* slot1 = nullptr;
    for (size_t i = 0u; i < desc.buffers.Size(); ++i) {
        if (desc.buffers[i].slot == 0u) {
            slot0 = &desc.buffers[i];
        } else if (desc.buffers[i].slot == 1u) {
            slot1 = &desc.buffers[i];
        }
    }
    if (slot0 == nullptr || slot1 == nullptr) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = slot0 == nullptr ? 0u : 1u;
        diag.detail = StringView("analytic dual-stream requires vertex buffer slots 0 and 1");
        return diag;
    }
    if (slot0->stride != kAnalyticGeometryVertexBytes) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = 0u;
        diag.expectedOffset = kAnalyticGeometryVertexBytes;
        diag.actualOffset = slot0->stride;
        diag.detail = StringView("slot 0 geometry stride must be 20 bytes");
        return diag;
    }
    if (slot0->perInstance) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
        diag.bufferSlot = 0u;
        diag.detail = StringView("slot 0 geometry must be per-vertex");
        return diag;
    }
    if (slot1->stride != kAnalyticBirthRecordBytes) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStride;
        diag.bufferSlot = 1u;
        diag.expectedOffset = kAnalyticBirthRecordBytes;
        diag.actualOffset = slot1->stride;
        diag.detail = StringView("slot 1 birth stream stride must be 64 bytes");
        return diag;
    }
    if (!slot1->perInstance) {
        diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
        diag.bufferSlot = 1u;
        diag.detail = StringView("slot 1 birth stream must be per-instance");
        return diag;
    }

    // Check duplicates and bounds first.
    uint32_t seenMask = 0u;
    for (size_t i = 0u; i < desc.attributes.Size(); ++i) {
        const rhi::VertexAttribute& a = desc.attributes[i];
        if (a.location < 32u) {
            const uint32_t bit = 1u << a.location;
            if ((seenMask & bit) != 0u) {
                diag.reason = AnalyticRejectReason::DuplicateAttributeLocation;
                diag.location = a.location;
                diag.bufferSlot = a.bufferSlot;
                diag.detail = StringView("duplicate vertex attribute location");
                return diag;
            }
            seenMask |= bit;
        }
        const uint64_t stride = (a.bufferSlot == 0u) ? slot0->stride : (a.bufferSlot == 1u ? slot1->stride : 0u);
        const uint32_t elemBytes = rhi::VertexFormatByteSize(a.format);
        if (elemBytes == 0u || a.offset > stride || static_cast<uint64_t>(elemBytes) > stride - a.offset) {
            diag.reason = AnalyticRejectReason::AttributeOutOfStride;
            diag.location = a.location;
            diag.bufferSlot = a.bufferSlot;
            diag.actualOffset = a.offset;
            diag.actualFormat = a.format;
            diag.detail = StringView("vertex attribute exceeds buffer stride");
            return diag;
        }
    }

    const AnalyticDualStreamLayoutSpec expected = MakeAnalyticDualStreamLayout(requireRngSeq);
    for (uint32_t i = 0u; i < expected.attributeCount; ++i) {
        const rhi::VertexAttribute& want = expected.attributes[i];
        const rhi::VertexAttribute* found = nullptr;
        for (size_t j = 0u; j < desc.attributes.Size(); ++j) {
            if (desc.attributes[j].location == want.location) {
                found = &desc.attributes[j];
                break;
            }
        }
        if (found == nullptr) {
            diag.reason = AnalyticRejectReason::MissingRequiredAttribute;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedOffset = want.offset;
            diag.expectedFormat = want.format;
            diag.detail = StringView("missing required analytic vertex attribute");
            return diag;
        }
        if (found->bufferSlot != want.bufferSlot) {
            diag.reason = AnalyticRejectReason::InvalidLayoutStepRate;
            diag.location = want.location;
            diag.bufferSlot = found->bufferSlot;
            diag.detail = StringView("analytic attribute bound to wrong vertex buffer slot");
            return diag;
        }
        if (found->format != want.format) {
            const bool wantInt = (want.location >= 6u && want.location <= 9u);
            diag.reason = wantInt ? AnalyticRejectReason::WrongIntegerInterpretation
                                  : AnalyticRejectReason::InvalidLayoutStride;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedFormat = want.format;
            diag.actualFormat = found->format;
            diag.expectedOffset = want.offset;
            diag.actualOffset = found->offset;
            diag.detail = wantInt ? StringView("analytic integer channel must use unnormalized Uint32")
                                  : StringView("analytic vertex attribute format mismatch");
            return diag;
        }
        if (found->offset != want.offset) {
            diag.reason = AnalyticRejectReason::InvalidLayoutStride;
            diag.location = want.location;
            diag.bufferSlot = want.bufferSlot;
            diag.expectedOffset = want.offset;
            diag.actualOffset = found->offset;
            diag.detail = StringView("analytic attribute byte offset mismatch");
            return diag;
        }
    }

    diag.valid = true;
    diag.reason = AnalyticRejectReason::None;
    return diag;
}

// Explicit device capability report for Analytic GPU particle routing (particle-analytic.md §5).
struct AnalyticDeviceCapabilities {
    rhi::BackendType backend = rhi::BackendType::WebGL2;
    rhi::DeviceTier tier = rhi::DeviceTier::Tier0;
    uint32_t maxVertexTextureUnits = 1u;
    uint32_t maxFragmentTextureUnits = 8u;
    uint32_t maxCombinedTextureUnits = 16u;
    uint32_t maxVertexBuffers = 8u;
    uint32_t maxVertexAttributes = 16u;
    uint32_t maxTextureDimension2D = 4096u;
    uint64_t maxUniformBufferBindingSize = 16384u;
    bool supportsIntegerVertexAttributes = true;
    bool r32FloatSampleable = true;
    bool r32FloatCopyDst = true;
    bool deviceLost = false;
};

struct AnalyticRouteRequest {
    SimMode requestedMode = SimMode::Auto;
    bool hasEquivalentCpuPath = true;
    bool requiresHistoryOrFeedback = false;
    bool requiresCurveTexture = true;
    bool hasValidCurveSlotBinding = true;
    bool requireRngSeqAttributes = true;
    uint32_t curveTableWidth = kAnalyticCurveTableWidth;
    uint32_t curveTableHeight = kAnalyticCurveDefaultHeight;
    uint32_t requiredVsTextureUnits = 1u;
    uint32_t requiredFsTextureUnits = 1u;
    uint32_t maxLiveAgeSteps = 1024u;
    const rhi::VertexLayoutDesc* vertexLayout = nullptr;
};

enum class AnalyticResolvedPath : uint8_t {
    Rejected = 0u,
    Cpu = 1u,
    AnalyticGpu = 2u,
};

struct AnalyticRoutingResult {
    bool ok = false;
    AnalyticResolvedPath resolvedPath = AnalyticResolvedPath::Rejected;
    ErrorCode errorCode = ErrorCode::Ok;
    CapabilityDiagnosticCode diagnostic = CapabilityDiagnosticCode::Ok;
    AnalyticRejectReason firstRejectReason = AnalyticRejectReason::None;
    uint32_t detailLocation = 0u;
    StringView reasonText{};
};

[[nodiscard]] inline AnalyticRoutingResult EvaluateAnalyticRouting(
    const AnalyticDeviceCapabilities& caps, const AnalyticRouteRequest& req) noexcept {
    AnalyticRoutingResult res{};
    if (caps.deviceLost) {
        res.errorCode = ErrorCode::DeviceLost;
        res.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
        res.firstRejectReason = AnalyticRejectReason::DeviceLost;
        res.reasonText = StringView("device is lost");
        return res;
    }

    if (req.requestedMode == SimMode::CpuOnly) {
        if (!req.hasEquivalentCpuPath) {
            res.errorCode = ErrorCode::UnsupportedPlatform;
            res.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
            res.firstRejectReason = AnalyticRejectReason::NoEquivalentCpuFallback;
            res.reasonText = StringView("CpuOnly requested without equivalent CPU path");
            return res;
        }
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::Cpu;
        res.diagnostic = CapabilityDiagnosticCode::Ok;
        res.reasonText = StringView("CpuOnly requested");
        return res;
    }

    // Evaluate Analytic GPU preconditions in strict priority order, keeping the first failure reason.
    AnalyticRejectReason reject = AnalyticRejectReason::None;
    uint32_t rejectLoc = 0u;
    StringView rejectMsg{};
    bool isContentOrLayoutError = false;

    if (req.requiresHistoryOrFeedback) {
        reject = AnalyticRejectReason::RequiresHistoryOrFeedback;
        rejectMsg = StringView("dependency group requires history, feedback, or per-particle events");
    } else if (req.maxLiveAgeSteps > kAnalyticMaxLiveAgeSteps) {
        reject = AnalyticRejectReason::LiveAgeExceeds24BitBound;
        rejectMsg = StringView("particle live age exceeds 2^24 step precision bound");
    } else if (!caps.supportsIntegerVertexAttributes) {
        reject = AnalyticRejectReason::IntegerVertexInputUnsupported;
        rejectMsg = StringView("device lacks integer vertex attribute support");
    } else if (caps.maxVertexBuffers < 2u || caps.maxVertexAttributes < (req.requireRngSeqAttributes ? 10u : 8u)) {
        reject = AnalyticRejectReason::VertexBufferOrAttrLimitExceeded;
        rejectMsg = StringView("device lacks dual-stream vertex slots or 10 vertex attributes");
    } else if (caps.maxUniformBufferBindingSize < kAnalyticFrameUniformBytes) {
        reject = AnalyticRejectReason::UniformBlockBudgetExceeded;
        rejectMsg = StringView("device uniform buffer binding size below 128 B analytic block");
    } else if (req.vertexLayout != nullptr) {
        const AnalyticLayoutDiagnostic layoutDiag =
            ValidateAnalyticDualStreamLayout(*req.vertexLayout, req.requireRngSeqAttributes);
        if (!layoutDiag.valid) {
            reject = layoutDiag.reason;
            rejectLoc = layoutDiag.location;
            rejectMsg = layoutDiag.detail;
            isContentOrLayoutError = true;
        }
    }

    if (reject == AnalyticRejectReason::None) {
        const uint32_t needVsTex = req.requiresCurveTexture ? req.requiredVsTextureUnits : 0u;
        const uint32_t needFsTex = req.requiredFsTextureUnits;
        const uint32_t needCombined = needVsTex + needFsTex;
        if (req.requiresCurveTexture && !req.hasValidCurveSlotBinding) {
            reject = AnalyticRejectReason::MissingCurveSlot;
            rejectMsg = StringView("missing analytic curve texture or sampler binding at group 1 binding 2/3");
            isContentOrLayoutError = true;
        } else if (needVsTex > caps.maxVertexTextureUnits) {
            reject = AnalyticRejectReason::MissingVertexTextureUnits;
            rejectMsg = StringView("insufficient vertex shader texture units for analytic curve page");
        } else if (needFsTex > caps.maxFragmentTextureUnits) {
            reject = AnalyticRejectReason::MissingFragmentTextureUnits;
            rejectMsg = StringView("insufficient fragment shader texture units");
        } else if (needCombined > caps.maxCombinedTextureUnits) {
            reject = AnalyticRejectReason::MissingCombinedTextureUnits;
            rejectMsg = StringView("insufficient combined texture units across VS and FS");
        } else if (req.requiresCurveTexture && (!caps.r32FloatSampleable || !caps.r32FloatCopyDst)) {
            reject = AnalyticRejectReason::R32FloatNotSampleable;
            rejectMsg = StringView("R32Float curve texture not uploadable and sampleable");
        } else if (req.requiresCurveTexture &&
                   (req.curveTableWidth > caps.maxTextureDimension2D ||
                    req.curveTableHeight > caps.maxTextureDimension2D || req.curveTableWidth == 0u ||
                    req.curveTableHeight == 0u)) {
            reject = AnalyticRejectReason::CurveTextureDimensionExceeded;
            rejectMsg = StringView("curve texture dimensions exceed device 2D texture limit");
        }
    }

    if (reject == AnalyticRejectReason::None) {
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::AnalyticGpu;
        res.errorCode = ErrorCode::Ok;
        res.diagnostic = CapabilityDiagnosticCode::Ok;
        res.reasonText = StringView("Analytic GPU vertex evaluation selected");
        return res;
    }

    res.firstRejectReason = reject;
    res.detailLocation = rejectLoc;
    res.reasonText = rejectMsg;

    if (req.requestedMode == SimMode::ForceGpu) {
        res.ok = false;
        res.resolvedPath = AnalyticResolvedPath::Rejected;
        res.errorCode = isContentOrLayoutError ? ErrorCode::InvalidArgument : ErrorCode::UnsupportedPlatform;
        res.diagnostic = isContentOrLayoutError ? CapabilityDiagnosticCode::InvalidConfig
                                                : CapabilityDiagnosticCode::UnsupportedCapability;
        return res;
    }

    // Auto mode: fall back to CPU only when an equivalent CPU path exists.
    // Note: explicit bad layout / missing curve slot in ForceGpu fails above; in Auto,
    // missing analytic capability or curve binding allows equivalent CPU fallback if available.
    if (req.hasEquivalentCpuPath) {
        res.ok = true;
        res.resolvedPath = AnalyticResolvedPath::Cpu;
        res.errorCode = ErrorCode::Ok;
        res.diagnostic = CapabilityDiagnosticCode::FallbackToCpu;
        return res;
    }

    res.ok = false;
    res.resolvedPath = AnalyticResolvedPath::Rejected;
    res.errorCode = isContentOrLayoutError ? ErrorCode::InvalidArgument : ErrorCode::UnsupportedPlatform;
    res.diagnostic = CapabilityDiagnosticCode::UnsupportedCapability;
    return res;
}

} // namespace nova::vfx::analytic
