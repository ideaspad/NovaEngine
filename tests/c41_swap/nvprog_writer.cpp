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
constexpr size_t kErrorBufferBytes = 4096u;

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
                                          uint32_t sourceLen) {
    auto fAccess = das::make_smart<das::FsFileAccess>();
    char builtinPath[512];
    snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, sourceLen, false)));
    return fAccess;
}

int32_t CompileAndSerializeScript(const char* scriptName,
                                  const char* scriptSource,
                                  uint32_t sourceLen,
                                  bool alterModuleHash,
                                  SerializedBlob& outBlob) noexcept {
    outBlob = SerializedBlob{};
    g_lastError[0] = '\0';

    if (!scriptName || scriptName[0] == '\0' || !scriptSource || sourceLen == 0u ||
        sourceLen > kMaxScriptSourceBytes) {
        RecordError("invalid scriptName or scriptSource bounds");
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
        uint64_t payloadFnv64 = 0u;

        // Scope all daScript objects strictly before das::Module::Shutdown().
        {
            das::ModuleGroup libGroup;
            auto fAccess = MakeInMemoryFileAccess(scriptName, scriptSource, sourceLen);
            das::TextWriter errLog;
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

                    if (!serOk || storage.buffer.empty() || storage.buffer.size() > kMaxEnvelopePayloadBytes) {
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
                            header.dasSerializerVersion = das::AstSerializer::getVersion();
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

NOVA_C41_WRITER_EXPORT void nova_writer_release() noexcept {
    ClearLastBlob();
}
