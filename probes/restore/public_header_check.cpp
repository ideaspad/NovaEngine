#include "restore_bridge.hpp"
#include "restore_envelope.hpp"

#include <stddef.h>
#include <stdint.h>
#include <type_traits>

// Standalone public header verification TU:
// Must compile cleanly with -fno-exceptions -fno-rtti (or MSVC /EHs-c- /GR-)
// and ZERO daScript or forbidden STL container/string/stream includes (ADR-0012).
#if defined(_VECTOR_) || defined(_GLIBCXX_VECTOR) || defined(_LIBCPP_VECTOR) || \
    defined(_STRING_) || defined(_GLIBCXX_STRING) || defined(_LIBCPP_STRING) || \
    defined(_STRING_VIEW_) || defined(_GLIBCXX_STRING_VIEW) || defined(_LIBCPP_STRING_VIEW) || \
    defined(_IOSTREAM_) || defined(_GLIBCXX_IOSTREAM) || defined(_LIBCPP_IOSTREAM) || \
    defined(_SSTREAM_) || defined(_GLIBCXX_SSTREAM) || defined(_LIBCPP_SSTREAM) || \
    defined(_FSTREAM_) || defined(_GLIBCXX_FSTREAM) || defined(_LIBCPP_FSTREAM) || \
    defined(_MAP_) || defined(_GLIBCXX_MAP) || defined(_LIBCPP_MAP) || \
    defined(_UNORDERED_MAP_) || defined(_GLIBCXX_UNORDERED_MAP) || defined(_LIBCPP_UNORDERED_MAP) || \
    defined(_SET_) || defined(_GLIBCXX_SET) || defined(_LIBCPP_SET) || \
    defined(_MEMORY_) || defined(_GLIBCXX_MEMORY) || defined(_LIBCPP_MEMORY) || \
    defined(_FUNCTIONAL_) || defined(_GLIBCXX_FUNCTIONAL) || defined(_LIBCPP_FUNCTIONAL) || \
    defined(_ALGORITHM_) || defined(_GLIBCXX_ALGORITHM) || defined(_LIBCPP_ALGORITHM)
#error "Public restore headers must not transitively include forbidden STL headers (ADR-0012)."
#endif

#if defined(MAKE_TYPE_FACTORY) || defined(DAS_VERSION) || defined(NEED_MODULE)
#error "Public restore headers must not transitively include daScript headers."
#endif

namespace {

using namespace nova::restore_probe;

// HostState and EnvelopeHeader ABI layout invariants.
static_assert(sizeof(HostState) == 48u);
static_assert(alignof(HostState) == 8u);
static_assert(std::is_standard_layout_v<HostState>);
static_assert(std::is_trivially_copyable_v<HostState>);

static_assert(sizeof(EnvelopeHeader) == 64u);
static_assert(alignof(EnvelopeHeader) == 8u);
static_assert(std::is_standard_layout_v<EnvelopeHeader>);
static_assert(std::is_trivially_copyable_v<EnvelopeHeader>);

// Error code ABI stability checks.
static_assert(kOk == 0);
static_assert(kNotReady == -1);
static_assert(kBadTick == -2);
static_assert(kLimit == -3);
static_assert(kUnknownField == -4);
static_assert(kBadLayout == -10);
static_assert(kScriptPanic == -20);
static_assert(kMissingBinding == -40);
static_assert(kBadEnvelopeMagic == -60);
static_assert(kBadEnvelopeVersion == -61);
static_assert(kBadSerializerVersion == -62);
static_assert(kTargetMismatch == -63);
static_assert(kLayoutDigestMismatch == -64);
static_assert(kBindingDigestMismatch == -65);
static_assert(kCorruptPayload == -66);
static_assert(kDeserializeFailed == -67);
static_assert(kSimulateFailed == -68);
static_assert(kMissingFunction == -69);
static_assert(kSerializeFailed == -70);

// Envelope bounds, allocation, pointer-size, and flag guards.
static_assert(kEnvelopeVersion == 1u);
static_assert(kRestoreBridgeAbiVersion == 1u);
static_assert(kEnvelopeHeaderSize == 64u);
static_assert(kMaxEnvelopePayloadBytes == 64u * 1024u * 1024u);
static_assert(kMaxEnvelopeTotalBytes == kEnvelopeHeaderSize + kMaxEnvelopePayloadBytes);

static_assert(!IsValidAllocSize(0u));
static_assert(IsValidAllocSize(1u));
static_assert(IsValidAllocSize(kEnvelopeHeaderSize));
static_assert(IsValidAllocSize(kMaxEnvelopeTotalBytes));
static_assert(!IsValidAllocSize(kMaxEnvelopeTotalBytes + 1u));
static_assert(!IsValidAllocSize(UINT32_MAX));

static_assert(!IsValidTargetPointerSize(0u));
static_assert(!IsValidTargetPointerSize(2u));
static_assert(IsValidTargetPointerSize(4u));
static_assert(IsValidTargetPointerSize(8u));
static_assert(!IsValidTargetPointerSize(16u));

static_assert(IsValidEnvelopeFlags(0u));
static_assert(IsValidEnvelopeFlags(1u));
static_assert(IsValidEnvelopeFlags(2u));
static_assert(IsValidEnvelopeFlags(2u | kEnvelopeFlagAllowCrossTargetTest));
static_assert(!IsValidEnvelopeFlags(3u));
static_assert(!IsValidEnvelopeFlags(1u << 2));
static_assert(!IsValidEnvelopeFlags(0xFFFFFFFFu));

// Overflow-safe range checks.
static_assert(CheckEnvelopeRange(64u, 0u, 64u));
static_assert(CheckEnvelopeRange(64u, 64u, 0u));
static_assert(!CheckEnvelopeRange(64u, 65u, 0u));
static_assert(!CheckEnvelopeRange(64u, 60u, 5u));
static_assert(!CheckEnvelopeRange(64u, 1u, SIZE_MAX));
static_assert(!CheckEnvelopeRange(0u, 0u, 1u));

// HostState layout validation: positive + misaligned/overflow negative cases.
static_assert(ValidateHostStateLayout(ExpectedHostStateLayout()) == kOk);

constexpr bool VerifyLayoutNegativeGuards() noexcept {
    HostStateLayout badAlign = ExpectedHostStateLayout();
    badAlign.structAlign = 4u;
    if (ValidateHostStateLayout(badAlign) != kBadLayout) {
        return false;
    }

    HostStateLayout nonPow2Align = ExpectedHostStateLayout();
    nonPow2Align.structAlign = 3u;
    if (ValidateHostStateLayout(nonPow2Align) != kBadLayout) {
        return false;
    }

    HostStateLayout badSize = ExpectedHostStateLayout();
    badSize.structSize = 40u;
    if (ValidateHostStateLayout(badSize) != kBadLayout) {
        return false;
    }

    HostStateLayout badFieldCount = ExpectedHostStateLayout();
    badFieldCount.fieldCount = 9u;
    if (ValidateHostStateLayout(badFieldCount) != kBadLayout) {
        return false;
    }

    HostStateLayout misalignedField = ExpectedHostStateLayout();
    misalignedField.fields[6].offset = 26u;
    if (ValidateHostStateLayout(misalignedField) != kBadLayout) {
        return false;
    }

    HostStateLayout overlappingField = ExpectedHostStateLayout();
    overlappingField.fields[1].offset = 0u;
    if (ValidateHostStateLayout(overlappingField) != kBadLayout) {
        return false;
    }

    HostStateLayout overflowField = ExpectedHostStateLayout();
    overflowField.fields[9].offset = UINT32_MAX;
    if (ValidateHostStateLayout(overflowField) != kBadLayout) {
        return false;
    }

    return ComputeHostStateLayoutDigest(ExpectedHostStateLayout()) != ComputeHostStateLayoutDigest(badSize);
}
static_assert(VerifyLayoutNegativeGuards());

// Compile-time CRC-32 ("123456789" -> 0xCBF43926) and FNV-1a 64-bit checks.
constexpr bool VerifyChecksumPrimitives() noexcept {
    constexpr uint8_t kCrcTestVec[9] = {'1', '2', '3', '4', '5', '6', '7', '8', '9'};
    if (Crc32Bytes(kCrcTestVec, 9u) != 0xCBF43926u) {
        return false;
    }
    if (Crc32Bytes(nullptr, 0u) != 0u || Crc32Bytes(nullptr, 4u) != 0u) {
        return false;
    }
    if (Fnv1a64Bytes(nullptr, 0u) != kFnv1a64OffsetBasis) {
        return false;
    }
    constexpr uint8_t kLeBytes[8] = {0x78u, 0x56u, 0x34u, 0x12u, 0xF0u, 0xDEu, 0xBCu, 0x9Au};
    uint32_t v32 = 0u;
    uint64_t v64 = 0u;
    if (!ReadLe32Checked(kLeBytes, 8u, 0u, v32) || v32 != 0x12345678u) {
        return false;
    }
    if (!ReadLe64Checked(kLeBytes, 8u, 0u, v64) || v64 != 0x9ABCDEF012345678ULL) {
        return false;
    }
    if (ReadLe32Checked(kLeBytes, 8u, 5u, v32) || v32 != 0u) {
        return false;
    }
    if (ReadLe64Checked(kLeBytes, 8u, 1u, v64) || v64 != 0u) {
        return false;
    }
    if (ReadLe32Checked(nullptr, 8u, 0u, v32) || ReadLe64Checked(kLeBytes, 8u, SIZE_MAX, v64)) {
        return false;
    }
    return true;
}
static_assert(VerifyChecksumPrimitives());

// Verify C ABI function pointer signatures declared by restore_bridge.hpp.
static_assert(std::is_same_v<decltype(&nova_alloc), void* (*)(uint32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_free), void (*)(void*) noexcept>);
static_assert(std::is_same_v<decltype(&nova_restore_load), int32_t (*)(const uint8_t*, uint32_t, int32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_reset), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_step), int32_t (*)(int32_t, int32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_read), int32_t (*)(int32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_layout_info), int32_t (*)(int32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_serializer_version), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_binding_digest_lo), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_binding_digest_hi), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_compiler_entry_count), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_source_read_count), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_restore_timing_us), int32_t (*)(int32_t) noexcept>);
static_assert(std::is_same_v<decltype(&nova_event_count), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_tick), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_score), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_x), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_world_lo), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_world_hi), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_entity_lo), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_last_event_entity_hi), uint32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_inject_panic), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_test_missing_binding), int32_t (*)() noexcept>);
static_assert(std::is_same_v<decltype(&nova_shutdown), int32_t (*)() noexcept>);

} // namespace

int nova_restore_public_header_check_anchor() noexcept {
    return static_cast<int>(nova::restore_probe::kEnvelopeVersion);
}
