#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sequence/error.hpp"
#include "sequence/span.hpp"
#include "spn1_format.hpp"

// Pure Nova (zero vendor headers, zero STL) canonical Spine 4.2.43 hero fixture for
// P03 & P16 official spine-cpp 4.2 verification:
//   - 2-page Atlas (page0.png -> 0x21 with body_seq0 u=[0..0.5], page1.png -> 0x22 with body_seq1 u=[0.5..1.0])
//   - Skeleton 4.2.43 with root + hand(20,10,rot+90deg), slots clip->body(2-frame Sequence)->hand->end->wing,
//     clipping attachment, two-color dark tint (0x331a00), skins default/base/armor.red/weapon.iron,
//     event "footstep", and animations attack(0.80s), idle(1.00s), run(0.50s), sequence_cycle(0.40s).

namespace nova::spine {

inline constexpr char kCanonicalSpine42AtlasText[] =
    "\npage0.png\n"
    "size: 256, 256\n"
    "format: RGBA8888\n"
    "filter: Linear, Linear\n"
    "repeat: none\n"
    "pma: true\n"
    "body_seq0\n"
    "  bounds: 0, 0, 128, 256\n"
    "hand_att\n"
    "  bounds: 128, 0, 64, 64\n"
    "wing_att\n"
    "  bounds: 192, 0, 64, 64\n"
    "blade_gold\n"
    "  bounds: 128, 64, 64, 64\n"
    "\npage1.png\n"
    "size: 256, 256\n"
    "format: RGBA8888\n"
    "filter: Linear, Linear\n"
    "repeat: none\n"
    "pma: true\n"
    "body_seq1\n"
    "  bounds: 128, 0, 128, 256\n";

inline constexpr char kCanonicalSpine42HeroJson[] =
    "{"
    "\"skeleton\":{\"hash\":\"nova_p03_hero42\",\"spine\":\"4.2.43\",\"x\":-10,\"y\":-10,\"width\":20,\"height\":20},"
    "\"bones\":["
      "{\"name\":\"root\"},"
      "{\"name\":\"hand\",\"parent\":\"root\",\"x\":20,\"y\":10,\"rotation\":90}"
    "],"
    "\"slots\":["
      "{\"name\":\"clip\",\"bone\":\"root\",\"attachment\":\"clip_poly\"},"
      "{\"name\":\"body\",\"bone\":\"root\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"body_seq\"},"
      "{\"name\":\"hand\",\"bone\":\"hand\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"hand_att\"},"
      "{\"name\":\"end\",\"bone\":\"root\"},"
      "{\"name\":\"wing\",\"bone\":\"root\",\"color\":\"ffcc99ff\",\"dark\":\"331a00\",\"attachment\":\"wing_att\"}"
    "],"
    "\"skins\":["
      "{\"name\":\"default\",\"attachments\":{"
        "\"clip\":{\"clip_poly\":{\"type\":\"clipping\",\"end\":\"end\",\"vertexCount\":4,\"vertices\":[-100,-100,100,-100,100,100,-100,100]}},"
        "\"body\":{\"body_seq\":{\"type\":\"region\",\"path\":\"body_seq\",\"width\":20,\"height\":20,\"sequence\":{\"count\":2,\"start\":0,\"digits\":1}}},"
        "\"hand\":{\"hand_att\":{\"type\":\"region\",\"path\":\"hand_att\",\"width\":20,\"height\":20},\"blade_gold\":{\"type\":\"region\",\"path\":\"blade_gold\",\"width\":20,\"height\":20}},"
        "\"wing\":{\"wing_att\":{\"type\":\"region\",\"path\":\"wing_att\",\"width\":20,\"height\":20}}"
      "}},"
      "{\"name\":\"base\",\"attachments\":{}},"
      "{\"name\":\"armor.red\",\"attachments\":{}},"
      "{\"name\":\"weapon.iron\",\"attachments\":{}}"
    "],"
    "\"events\":{\"footstep\":{\"int\":1,\"float\":0.4,\"string\":\"footstep\"}},"
    "\"animations\":{"
      "\"attack\":{\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":0.8}]}}},"
      "\"idle\":{\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":1.0}]}}},"
      "\"run\":{\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":0.5}]}},\"events\":[{\"time\":0.25,\"name\":\"footstep\"}]},"
      "\"sequence_cycle\":{"
        "\"bones\":{\"root\":{\"translate\":[{\"time\":0},{\"time\":0.4}]}},"
        "\"attachments\":{\"default\":{\"body\":{\"body_seq\":{\"sequence\":[{\"time\":0,\"mode\":\"loop\",\"index\":0,\"delay\":0.2}]}}}},"
        "\"events\":[{\"time\":0.2,\"name\":\"footstep\"}]"
      "}"
    "}"
    "}";

// Deterministic byte size of BuildCanonicalSpine42Spn1() for exact buffer sizing.
[[nodiscard]] constexpr size_t ComputeCanonicalSpine42Spn1Size(bool prependNbl1Envelope = false,
                                                               bool includeSecondPage = true) noexcept {
    const size_t skelSize = sizeof(kCanonicalSpine42HeroJson) - 1u;
    const size_t atlasSize = sizeof(kCanonicalSpine42AtlasText) - 1u;
    const size_t pageBytes = (includeSecondPage ? 2u : 1u) * static_cast<size_t>(kSpn1PageEntryBytes);
    const size_t bodySize = static_cast<size_t>(kSpn1HeaderBytes) + skelSize + atlasSize + pageBytes +
                            static_cast<size_t>(kSpn1CapacityTableBytes);
    return prependNbl1Envelope ? (bodySize + static_cast<size_t>(kNbl1EnvelopeBytes)) : bodySize;
}

static_assert(sizeof(kCanonicalSpine42HeroJson) > 1u && sizeof(kCanonicalSpine42AtlasText) > 1u,
              "Canonical Spine 4.2 fixture JSON and Atlas must be non-empty");
static_assert(ComputeCanonicalSpine42Spn1Size(false, true) >= kSpn1MinPayloadBytes,
              "Canonical Spine 4.2 SPN1 payload must meet minimum valid SPN1 size");

// Builds a real SPN1 v1 payload carrying the canonical Spine 4.2.43 JSON + 2-page Atlas.
[[nodiscard]] inline Result<size_t> BuildCanonicalSpine42Spn1(
    Span<uint8_t> outBuffer,
    uint32_t requiredCapabilities = kSpn1CapTwoColorTint | kSpn1CapSequence | kSpn1CapClipping,
    bool prependNbl1Envelope = false,
    bool includeSecondPage = true) noexcept {
    Spn1PageEntry pages[2]{};
    pages[0].textureGuid = UINT64_C(0x0000000000000021);
    pages[0].width = 256u;
    pages[0].height = 256u;
    pages[0].srcEncoding = Spn1ColorEncoding::Straight;
    pages[0].uploadEncoding = Spn1ColorEncoding::Premultiplied;
    pages[0].filter = Spn1FilterMode::Linear;
    pages[0].wrapU = Spn1WrapMode::Clamp;
    pages[0].wrapV = Spn1WrapMode::Clamp;

    pages[1] = pages[0];
    pages[1].textureGuid = UINT64_C(0x0000000000000022);

    Spn1CapacityTable cap{};
    cap.boneCount = 2u;
    cap.slotCount = 5u;
    cap.maxAttachmentVertices = 64u;
    cap.maxAttachmentIndices = 192u;
    cap.maxClipContourVertices = 8u;
    cap.maxPoseVertices = 512u;
    cap.maxPoseIndices = 1024u;
    cap.maxEventsPerLoop = 16u;

    Spn1BuildSpec spec{};
    spec.format = Spn1Format::Json;
    spec.scale = 1.0f;
    spec.exportMajor = kSpineLockedExportMajor;
    spec.exportMinor = kSpineLockedExportMinor;
    spec.exportPatch = kSpineReferenceExportPatch;
    spec.requiredCapabilities = requiredCapabilities;
    spec.skeletonBytes = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kCanonicalSpine42HeroJson),
                                             sizeof(kCanonicalSpine42HeroJson) - 1u);
    spec.atlasBytes = Span<const uint8_t>(reinterpret_cast<const uint8_t*>(kCanonicalSpine42AtlasText),
                                          sizeof(kCanonicalSpine42AtlasText) - 1u);
    spec.pages = Span<const Spn1PageEntry>(pages, includeSecondPage ? 2u : 1u);
    spec.capacity = cap;
    spec.prependNbl1Envelope = prependNbl1Envelope;
    return EncodeSpn1Payload(spec, outBuffer);
}

} // namespace nova::spine
