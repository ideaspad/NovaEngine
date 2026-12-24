// Private offline serializer bridge for tests/c41_swap.
// Compiles an arbitrary daScript gameplay script and writes a wasm32 NVPROG01
// envelope matching the sealed C41 restore reader ABI.
// ADR-0012: vendor daScript headers are confined to this private bridge .cpp;
// own code uses zero STL containers, strings, views, smart pointers, or aliases.

#include "../../probes/restore/restore_host_module.hpp"

#include "daScript/ast/ast_serializer.h"
#include "nova_embedded_builtin_das.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_C41_WRITER_EXPORT extern "C" __attribute__((used, visibility("default")))
#else
#error "nvprog_writer.cpp is an offline Emscripten wasm32 serializer tool"
#endif

namespace {

using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;

constexpr uint32_t kMaxScriptSourceBytes = 1024u * 1024u;
constexpr uint32_t kMaxScriptNameBytes = 256u;
constexpr size_t kErrorBufferBytes = 4096u;

static_assert(kEnvelopeHeaderSize == 64u, "NVPROG01 envelope header must stay 64 bytes");
static_assert(kEnvelopeVersion == 1u, "NVPROG01 envelope version must remain 1");
static_assert(sizeof(EnvelopeHeader) == kEnvelopeHeaderSize, "EnvelopeHeader ABI drift");
static_assert(kMaxScriptSourceBytes <= kMaxEnvelopePayloadBytes, "script source cap exceeds envelope payload cap");
static_assert(kMaxEnvelopePayloadBytes <= UINT32_MAX - kEnvelopeHeaderSize, "envelope total length may overflow u32");
static_assert(sizeof(void*) == 4u, "nvprog_writer must target wasm32 (4-byte pointers)");

struct SerializedBlob {
    uint8_t* bytes = nullptr;
    uint32_t totalLength = 0u;
    uint32_t payloadSize = 0u;
    uint64_t bindingDigest = 0u;
    uint64_t layoutDigest = 0u;
    uint64_t payloadFnv64 = 0u;
    uint64_t moduleSemanticHash = 0u;
};

SerializedBlob g_lastBlob{};
char g_lastError[kErrorBufferBytes]{};

void ClearLastBlob() noexcept {
    if (g_lastBlob.bytes) {
        free(g_lastBlob.bytes);
        g_lastBlob = SerializedBlob{};
    }
}

void RecordError(const char* message) noexcept {
    if (!message) {
        g_lastError[0] = '\0';
        return;
    }
    const size_t len = strlen(message);
    const size_t copyLen = (len < kErrorBufferBytes - 1u) ? len : (kErrorBufferBytes - 1u);
    memcpy(g_lastError, message, copyLen);
    g_lastError[copyLen] = '\0';
}

bool ValidateScriptInputs(const char* scriptName,
                          const char* scriptSource,
                          uint32_t sourceLen) noexcept {
    if (!scriptName || scriptName[0] == '\0') {
        RecordError("invalid scriptName: null or empty");
        return false;
    }
    size_t nameLen = 0u;
    while (nameLen <= kMaxScriptNameBytes && scriptName[nameLen] != '\0') {
        const uint8_t ch = static_cast<uint8_t>(scriptName[nameLen]);
        if (ch < 0x20u || ch == 0x7Fu || ch == ':' || ch == '\\') {
            RecordError("invalid scriptName: forbidden control, drive, or backslash character");
            return false;
        }
        ++nameLen;
    }
    if (nameLen == 0u || nameLen > kMaxScriptNameBytes) {
        RecordError("invalid scriptName: exceeds kMaxScriptNameBytes");
        return false;
    }
    if (scriptName[0] == '/' || strstr(scriptName, "..") != nullptr) {
        RecordError("invalid scriptName: absolute path or parent traversal forbidden");
        return false;
    }
    if (strcmp(scriptName, "builtin.das") == 0 || strstr(scriptName, "daslib/builtin.das") != nullptr) {
        RecordError("invalid scriptName: collides with embedded builtin.das");
        return false;
    }
    if (!scriptSource || sourceLen == 0u || sourceLen > kMaxScriptSourceBytes) {
        RecordError("invalid scriptSource bounds");
        return false;
    }
    if (memchr(scriptSource, '\0', sourceLen) != nullptr) {
        RecordError("invalid scriptSource: embedded NUL byte forbidden");
        return false;
    }
    return true;
}

bool VerifySerializedEnvelopeAndBounds(uint8_t* raw,
                                       uint32_t totalLength,
                                       uint32_t payloadSize,
                                       uint32_t expectedDasVer,
                                       uint64_t layoutDigest,
                                       uint64_t bindingDigest,
                                       uint64_t payloadFnv64,
                                       uint64_t modSemanticHash) noexcept {
    if (!raw || payloadSize == 0u || payloadSize > kMaxEnvelopePayloadBytes ||
        totalLength != kEnvelopeHeaderSize + payloadSize || expectedDasVer == 0u) {
        RecordError("envelope self-check: invalid buffer bounds");
        return false;
    }

    constexpr uint32_t kPtrSize = static_cast<uint32_t>(sizeof(void*));
    EnvelopeHeader decoded{};
    if (DecodeAndValidateEnvelope(raw, totalLength, expectedDasVer, kPtrSize,
                                  layoutDigest, bindingDigest, false, decoded) != kOk) {
        RecordError("envelope self-check: valid blob failed DecodeAndValidateEnvelope");
        return false;
    }
    if (memcmp(decoded.magic, kEnvelopeMagic, 8u) != 0 ||
        decoded.envelopeVersion != kEnvelopeVersion ||
        decoded.dasSerializerVersion != expectedDasVer ||
        decoded.targetPointerSize != kPtrSize ||
        (decoded.flags & ~kEnvelopeFlagFusionMask) != 0u ||
        decoded.layoutDigest != layoutDigest ||
        decoded.bindingDigest != bindingDigest ||
        decoded.payloadFnv64 != payloadFnv64 ||
        decoded.payloadSize != payloadSize ||
        decoded.headerReserved0 != 0u ||
        decoded.headerReserved1 != modSemanticHash) {
        RecordError("envelope self-check: decoded header field mismatch");
        return false;
    }

    // Truncation & null-input rejection checks.
    EnvelopeHeader probe{};
    if (DecodeAndValidateEnvelope(nullptr, 0u, expectedDasVer, kPtrSize,
                                  layoutDigest, bindingDigest, false, probe) != kCorruptPayload) {
        RecordError("envelope self-check: nullptr input not rejected");
        return false;
    }
    const size_t truncatedLens[6] = {
        0u, 1u, 7u, 8u, kEnvelopeHeaderSize - 1u, kEnvelopeHeaderSize
    };
    for (size_t i = 0u; i < 6u; ++i) {
        if (DecodeAndValidateEnvelope(raw, truncatedLens[i], expectedDasVer, kPtrSize,
                                      layoutDigest, bindingDigest, false, probe) != kCorruptPayload) {
            RecordError("envelope self-check: truncated header/empty payload not rejected");
            return false;
        }
    }
    if (DecodeAndValidateEnvelope(raw, static_cast<size_t>(totalLength - 1u), expectedDasVer, kPtrSize,
                                  layoutDigest, bindingDigest, false, probe) != kCorruptPayload) {
        RecordError("envelope self-check: 1-byte truncated payload not rejected");
        return false;
    }
    if (payloadSize > 1u &&
        DecodeAndValidateEnvelope(raw, static_cast<size_t>(kEnvelopeHeaderSize + 1u), expectedDasVer, kPtrSize,
                                  layoutDigest, bindingDigest, false, probe) != kCorruptPayload) {
        RecordError("envelope self-check: severely truncated payload not rejected");
        return false;
    }

    // Header-only mutation checks for magic, version, target pointer size, digests, and size bounds.
    uint8_t mutBuf[kEnvelopeHeaderSize + 2u]{};
    memcpy(mutBuf, raw, kEnvelopeHeaderSize);
    mutBuf[kEnvelopeHeaderSize] = raw[kEnvelopeHeaderSize];
    mutBuf[kEnvelopeHeaderSize + 1u] = 0xAAu;

    auto checkMutHeader = [&](uint32_t offset, uint32_t val32, bool is64, uint64_t val64,
                              size_t len, bool allowCross, int32_t expectedRc, const char* label) -> bool {
        uint8_t buf[kEnvelopeHeaderSize + 2u]{};
        memcpy(buf, mutBuf, sizeof(buf));
        if (is64) {
            WriteLe64(buf + offset, val64);
        } else {
            WriteLe32(buf + offset, val32);
        }
        EnvelopeHeader h{};
        if (DecodeAndValidateEnvelope(buf, len, expectedDasVer, kPtrSize,
                                      layoutDigest, bindingDigest, allowCross, h) != expectedRc) {
            RecordError(label);
            return false;
        }
        return true;
    };

    // Bad magic (first and last magic byte).
    {
        uint8_t badMagic[kEnvelopeHeaderSize + 1u]{};
        memcpy(badMagic, mutBuf, sizeof(badMagic));
        badMagic[0] ^= 0x01u;
        if (DecodeAndValidateEnvelope(badMagic, sizeof(badMagic), expectedDasVer, kPtrSize,
                                      layoutDigest, bindingDigest, false, probe) != kBadEnvelopeMagic) {
            RecordError("envelope self-check: bad magic[0] not rejected");
            return false;
        }
        badMagic[0] ^= 0x01u;
        badMagic[7] ^= 0x01u;
        if (DecodeAndValidateEnvelope(badMagic, sizeof(badMagic), expectedDasVer, kPtrSize,
                                      layoutDigest, bindingDigest, false, probe) != kBadEnvelopeMagic) {
            RecordError("envelope self-check: bad magic[7] not rejected");
            return false;
        }
    }

    // Envelope version mismatches (0, v+1, UINT32_MAX).
    if (!checkMutHeader(8u, 0u, false, 0u, sizeof(mutBuf), false, kBadEnvelopeVersion,
                        "envelope self-check: envelopeVersion=0 not rejected") ||
        !checkMutHeader(8u, kEnvelopeVersion + 1u, false, 0u, sizeof(mutBuf), false, kBadEnvelopeVersion,
                        "envelope self-check: envelopeVersion=v+1 not rejected") ||
        !checkMutHeader(8u, UINT32_MAX, false, 0u, sizeof(mutBuf), false, kBadEnvelopeVersion,
                        "envelope self-check: envelopeVersion=UINT32_MAX not rejected")) {
        return false;
    }

    // daScript serializer version mismatches (0, v-1, v+1).
    if (!checkMutHeader(12u, 0u, false, 0u, sizeof(mutBuf), false, kBadSerializerVersion,
                        "envelope self-check: dasSerializerVersion=0 not rejected") ||
        !checkMutHeader(12u, expectedDasVer - 1u, false, 0u, sizeof(mutBuf), false, kBadSerializerVersion,
                        "envelope self-check: dasSerializerVersion=v-1 not rejected") ||
        !checkMutHeader(12u, expectedDasVer + 1u, false, 0u, sizeof(mutBuf), false, kBadSerializerVersion,
                        "envelope self-check: dasSerializerVersion=v+1 not rejected")) {
        return false;
    }

    // Target pointer size mismatches (8 vs 4 when cross-target forbidden; invalid 0/2/16 even when allowed).
    if (!checkMutHeader(16u, 8u, false, 0u, sizeof(mutBuf), false, kTargetMismatch,
                        "envelope self-check: targetPointerSize=8 not rejected") ||
        !checkMutHeader(16u, 0u, false, 0u, sizeof(mutBuf), true, kTargetMismatch,
                        "envelope self-check: targetPointerSize=0 not rejected") ||
        !checkMutHeader(16u, 2u, false, 0u, sizeof(mutBuf), true, kTargetMismatch,
                        "envelope self-check: targetPointerSize=2 not rejected") ||
        !checkMutHeader(16u, 16u, false, 0u, sizeof(mutBuf), true, kTargetMismatch,
                        "envelope self-check: targetPointerSize=16 not rejected")) {
        return false;
    }

    // Layout and binding digest mismatches.
    if (!checkMutHeader(24u, 0u, true, layoutDigest ^ 1ULL, sizeof(mutBuf), false, kLayoutDigestMismatch,
                        "envelope self-check: layoutDigest mismatch not rejected") ||
        !checkMutHeader(32u, 0u, true, bindingDigest ^ 1ULL, sizeof(mutBuf), false, kBindingDigestMismatch,
                        "envelope self-check: bindingDigest mismatch not rejected")) {
        return false;
    }

    // Payload size bounds (0, max+1, UINT32_MAX, trailing extra byte).
    if (!checkMutHeader(48u, 0u, false, 0u, kEnvelopeHeaderSize, false, kCorruptPayload,
                        "envelope self-check: payloadSize=0 not rejected") ||
        !checkMutHeader(48u, kMaxEnvelopePayloadBytes + 1u, false, 0u, sizeof(mutBuf), false, kCorruptPayload,
                        "envelope self-check: payloadSize>max not rejected") ||
        !checkMutHeader(48u, UINT32_MAX, false, 0u, sizeof(mutBuf), false, kCorruptPayload,
                        "envelope self-check: payloadSize=UINT32_MAX not rejected") ||
        !checkMutHeader(48u, 1u, false, 0u, kEnvelopeHeaderSize + 2u, false, kCorruptPayload,
                        "envelope self-check: trailing extra byte not rejected")) {
        return false;
    }

    // Payload FNV-1a checksum tampering on first and last payload bytes (restored immediately).
    raw[kEnvelopeHeaderSize] ^= 0x01u;
    const int32_t rcFirst = DecodeAndValidateEnvelope(raw, totalLength, expectedDasVer, kPtrSize,
                                                      layoutDigest, bindingDigest, false, probe);
    raw[kEnvelopeHeaderSize] ^= 0x01u;
    if (rcFirst != kCorruptPayload) {
        RecordError("envelope self-check: first payload byte flip not rejected");
        return false;
    }

    raw[totalLength - 1u] ^= 0x80u;
    const int32_t rcLast = DecodeAndValidateEnvelope(raw, totalLength, expectedDasVer, kPtrSize,
                                                     layoutDigest, bindingDigest, false, probe);
    raw[totalLength - 1u] ^= 0x80u;
    if (rcLast != kCorruptPayload) {
        RecordError("envelope self-check: last payload byte flip not rejected");
        return false;
    }

    return true;
}

das::CodeOfPolicies MakeNovaPolicies() {
    das::CodeOfPolicies policies;
    policies.no_unsafe = true;
    policies.no_global_variables = true;
    policies.no_init = true;
    policies.no_init_check = false;
    policies.stack = 64u * 1024u;
    policies.max_heap_allocated = 4u * 1024u * 1024u;
    policies.max_string_heap_allocated = 512u * 1024u;
    policies.fail_on_no_aot = false;
    policies.version_2_syntax = true;
    return policies;
}

das::FileAccessPtr MakeInMemoryFileAccess(const char* scriptName,
                                          const char* scriptSource,
                                          uint32_t sourceLen,
                                          bool& outPathOk) {
    outPathOk = false;
    auto fAccess = das::make_smart<das::FsFileAccess>();
    char builtinPath[512];
    const int written = snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    if (written <= 0 || static_cast<size_t>(written) >= sizeof(builtinPath)) {
        RecordError("builtin.das path buffer truncated");
        return fAccess;
    }
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, sourceLen, false)));
    outPathOk = true;
    return fAccess;
}

int32_t CompileAndSerializeScript(const char* scriptName,
                                  const char* scriptSource,
                                  uint32_t sourceLen,
                                  bool alterModuleHash,
                                  SerializedBlob& outBlob) noexcept {
    outBlob = SerializedBlob{};
    g_lastError[0] = '\0';

    if (!ValidateScriptInputs(scriptName, scriptSource, sourceLen)) {
        return kSerializeFailed;
    }

    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
        RecordError("HostState layout validation failed");
        return kBadLayout;
    }

    g_alterModuleSemanticHash = alterModuleHash;
    g_bindings.onScoreEvent = &DefaultScoreEventSink;
    g_bindings.userData = &g_events;

    bool modulesInit = false;
    try {
        das::setDasRoot(".");
        NEED_MODULE(Module_BuiltIn);
        NEED_FUSION;
        NEED_MODULE(Module_NovaHost);
        das::Module::Initialize();
        modulesInit = true;

        das::Module* novaHostMod = das::Module::require("nova_host");
        if (!novaHostMod) {
            RecordError("nova_host module missing");
            das::Module::Shutdown();
            return kMissingBinding;
        }
        const uint64_t modSemanticHash = novaHostMod->getOwnSemanticHash();

        int32_t innerRc = kOk;
        uint8_t* raw = nullptr;
        uint32_t totalLength = 0u;
        uint32_t payloadSize = 0u;
        const uint64_t layoutDigest = ComputeHostStateLayoutDigest(layout);
        const uint64_t bindingDigest = ComputeCanonicalBindingDigest();
        const uint32_t serializerVersion = das::AstSerializer::getVersion();
        uint64_t payloadFnv64 = 0u;

        // Scope all daScript objects strictly before das::Module::Shutdown().
        {
            das::ModuleGroup libGroup;
            bool pathOk = false;
            auto fAccess = MakeInMemoryFileAccess(scriptName, scriptSource, sourceLen, pathOk);
            das::TextWriter errLog;
            if (!pathOk || serializerVersion == 0u) {
                if (g_lastError[0] == '\0') {
                    RecordError("invalid serializer version or builtin path");
                }
                innerRc = kSerializeFailed;
            } else {
                const das::CodeOfPolicies policies = MakeNovaPolicies();
                das::ProgramPtr program = das::compileDaScript(scriptName, fAccess, errLog, libGroup, policies);
                if (!program || program->failed()) {
                    RecordError(errLog.str().c_str());
                    innerRc = kSerializeFailed;
                } else {
                    {
                        das::Context ctx(program->getContextStackSize());
                        if (!das::simulateProgram(program, ctx, errLog)) {
                            RecordError(errLog.str().c_str());
                            innerRc = kSimulateFailed;
                        } else if (!ctx.findFunction("step_host_a") || !ctx.findFunction("trigger_panic")) {
                            RecordError("missing required step_host_a or trigger_panic export");
                            innerRc = kMissingFunction;
                        }
                    }
                    if (innerRc == kOk) {
                        das::SerializationStorageVector storage;
                        bool serOk = false;
                        {
                            das::AstSerializer ser(&storage, true);
                            serOk = ser.serializeScript(program);
                            ser.moduleLibrary = nullptr;
                            if (ser.failed) {
                                serOk = false;
                            }
                        }
                        storage.flush();
                        program.reset();

                        if (!serOk || storage.buffer.empty() ||
                            storage.buffer.size() > kMaxEnvelopePayloadBytes ||
                            storage.buffer.size() > static_cast<size_t>(UINT32_MAX - kEnvelopeHeaderSize)) {
                            RecordError("AstSerializer::serializeScript failed or exceeded payload limit");
                            innerRc = kSerializeFailed;
                        } else {
                            payloadSize = static_cast<uint32_t>(storage.buffer.size());
                            totalLength = kEnvelopeHeaderSize + payloadSize;
                            raw = static_cast<uint8_t*>(malloc(totalLength));
                            if (!raw) {
                                RecordError("malloc failed for serialized envelope");
                                innerRc = kSerializeFailed;
                            } else {
                                payloadFnv64 = Fnv1a64Bytes(storage.buffer.data(), payloadSize);
                                EnvelopeHeader header{};
                                memcpy(header.magic, kEnvelopeMagic, 8u);
                                header.envelopeVersion = kEnvelopeVersion;
                                header.dasSerializerVersion = serializerVersion;
                                header.targetPointerSize = static_cast<uint32_t>(sizeof(void*));
                                header.flags = static_cast<uint32_t>(DAS_FUSION) & kEnvelopeFlagFusionMask;
                                header.layoutDigest = layoutDigest;
                                header.bindingDigest = bindingDigest;
                                header.payloadFnv64 = payloadFnv64;
                                header.payloadSize = payloadSize;
                                header.headerReserved0 = 0u;
                                header.headerReserved1 = modSemanticHash;
                                EncodeEnvelopeHeader(header, raw);
                                memcpy(raw + kEnvelopeHeaderSize, storage.buffer.data(), payloadSize);

                                if (!VerifySerializedEnvelopeAndBounds(raw, totalLength, payloadSize,
                                                                       serializerVersion, layoutDigest,
                                                                       bindingDigest, payloadFnv64,
                                                                       modSemanticHash)) {
                                    innerRc = kSerializeFailed;
                                }
                            }
                        }
                    }
                }
            }
        }

        das::Module::Shutdown();
        modulesInit = false;

        if (innerRc != kOk || !raw) {
            free(raw);
            return innerRc != kOk ? innerRc : kSerializeFailed;
        }

        outBlob.bytes = raw;
        outBlob.totalLength = totalLength;
        outBlob.payloadSize = payloadSize;
        outBlob.bindingDigest = bindingDigest;
        outBlob.layoutDigest = layoutDigest;
        outBlob.payloadFnv64 = payloadFnv64;
        outBlob.moduleSemanticHash = modSemanticHash;
        return kOk;
    } catch (const das::exception& ex) {
        RecordError(ex.what());
        if (modulesInit) {
            das::Module::Shutdown();
        }
        return kSerializeFailed;
    } catch (...) {
        RecordError("unknown exception during script serialization");
        if (modulesInit) {
            das::Module::Shutdown();
        }
        return kSerializeFailed;
    }
}

} // namespace

NOVA_C41_WRITER_EXPORT void* nova_writer_alloc(uint32_t sizeBytes) noexcept {
    if (sizeBytes == 0u || sizeBytes > kMaxScriptSourceBytes + 1u) {
        return nullptr;
    }
    return malloc(sizeBytes);
}

NOVA_C41_WRITER_EXPORT void nova_writer_free(void* ptr) noexcept {
    free(ptr);
}

NOVA_C41_WRITER_EXPORT int32_t nova_writer_serialize_script(const char* scriptName,
                                                            const char* scriptSource,
                                                            uint32_t sourceLen,
                                                            int32_t alterModuleHash) noexcept {
    ClearLastBlob();
    return CompileAndSerializeScript(scriptName, scriptSource, sourceLen, alterModuleHash != 0, g_lastBlob);
}

NOVA_C41_WRITER_EXPORT const uint8_t* nova_writer_get_ptr() noexcept {
    return g_lastBlob.bytes;
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_len() noexcept {
    return g_lastBlob.totalLength;
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_payload_len() noexcept {
    return g_lastBlob.payloadSize;
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_serializer_version() noexcept {
    return das::AstSerializer::getVersion();
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_binding_digest_lo() noexcept {
    return static_cast<uint32_t>(g_lastBlob.bindingDigest & 0xFFFFFFFFULL);
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_binding_digest_hi() noexcept {
    return static_cast<uint32_t>((g_lastBlob.bindingDigest >> 32u) & 0xFFFFFFFFULL);
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_layout_digest_lo() noexcept {
    return static_cast<uint32_t>(g_lastBlob.layoutDigest & 0xFFFFFFFFULL);
}

NOVA_C41_WRITER_EXPORT uint32_t nova_writer_get_layout_digest_hi() noexcept {
    return static_cast<uint32_t>((g_lastBlob.layoutDigest >> 32u) & 0xFFFFFFFFULL);
}

NOVA_C41_WRITER_EXPORT const char* nova_writer_get_error() noexcept {
    return g_lastError;
}

NOVA_C41_WRITER_EXPORT int32_t nova_writer_validate_envelope(const uint8_t* bytes,
                                                             uint32_t totalLength,
                                                             int32_t allowCrossTarget) noexcept {
    g_lastError[0] = '\0';
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
        RecordError("HostState layout validation failed");
        return kBadLayout;
    }
    EnvelopeHeader decoded{};
    const int32_t rc = DecodeAndValidateEnvelope(
        bytes,
        static_cast<size_t>(totalLength),
        das::AstSerializer::getVersion(),
        static_cast<uint32_t>(sizeof(void*)),
        ComputeHostStateLayoutDigest(layout),
        ComputeCanonicalBindingDigest(),
        allowCrossTarget != 0,
        decoded);
    if (rc != kOk) {
        RecordError("envelope validation failed");
    }
    return rc;
}

NOVA_C41_WRITER_EXPORT void nova_writer_release() noexcept {
    ClearLastBlob();
}
