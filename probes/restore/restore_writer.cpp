#include "restore_host_module.hpp"

#include "daScript/ast/ast_serializer.h"
#include "nova_embedded_builtin_das.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_WRITER_EXPORT extern "C" __attribute__((used, visibility("default")))
#endif

namespace {

using namespace nova::restore_probe;
using namespace nova::restore_probe::detail;

// Host A gameplay script (mirrors probes/script/host_a.das byte-for-byte).
const char* const kHostAScript =
    "options gen2\n"
    "require nova_host\n"
    "\n"
    "[export]\n"
    "def step_host_a(var state : HostState; tick : int; clicks : int) : int {\n"
    "    if (!nova_host_validate_entity(state.worldKey, state.entityHandle)) {\n"
    "        state.lastError = -40\n"
    "        return -40\n"
    "    }\n"
    "    state.tick = tick\n"
    "    state.events = 0\n"
    "    for (i in range(clicks)) {\n"
    "        state.actionSeq += 1\n"
    "        state.score += 10\n"
    "        state.x += 16\n"
    "        state.events += 1\n"
    "        nova_host_emit_score_event(state.worldKey, state.entityHandle, state.tick, state.score, state.x)\n"
    "    }\n"
    "    state.lastError = 0\n"
    "    return 0\n"
    "}\n"
    "\n"
    "[export]\n"
    "def trigger_panic(var state : HostState) : int {\n"
    "    panic(\"nova_injected_script_panic\")\n"
    "    return state.score\n"
    "}\n";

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

das::FileAccessPtr MakeInMemoryFileAccess(const char* scriptName, const char* scriptSource) {
    auto fAccess = das::make_smart<das::FsFileAccess>();
    char builtinPath[512];
    snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, static_cast<uint32_t>(strlen(scriptSource)), false)));
    return fAccess;
}

struct SerializedBlob {
    uint8_t* bytes = nullptr;
    uint32_t totalLength = 0u;
    uint32_t payloadSize = 0u;
    uint64_t bindingDigest = 0u;
    uint64_t layoutDigest = 0u;
    uint64_t payloadFnv64 = 0u;
    uint64_t moduleSemanticHash = 0u;
};

int32_t CompileAndSerializeHostA(bool alterModuleHash, SerializedBlob& outBlob) noexcept {
    outBlob = SerializedBlob{};
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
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
            das::Module::Shutdown();
            return kMissingBinding;
        }
        const uint64_t modSemanticHash = novaHostMod->getOwnSemanticHash();

        int32_t innerRc = kOk;
        uint8_t* raw = nullptr;
        uint32_t totalLength = 0u;
        uint32_t payloadSize = 0u;
        uint64_t layoutDigest = ComputeHostStateLayoutDigest(layout);
        uint64_t bindingDigest = ComputeCanonicalBindingDigest();
        uint64_t payloadFnv64 = 0u;

        // Keep all daScript objects (ModuleGroup, FileAccess, ProgramPtr, AstSerializer, Storage)
        // strictly scoped BEFORE das::Module::Shutdown() tears down global daScript state.
        {
            das::ModuleGroup libGroup;
            auto fAccess = MakeInMemoryFileAccess("host_a.das", kHostAScript);
            das::TextWriter errLog;
            const das::CodeOfPolicies policies = MakeNovaPolicies();
            das::ProgramPtr program = das::compileDaScript("host_a.das", fAccess, errLog, libGroup, policies);
            if (!program || program->failed()) {
                fprintf(stderr, "[writer compile failed]\n%s\n", errLog.str().c_str());
                innerRc = kSerializeFailed;
            } else {
                {
                    das::Context ctx(program->getContextStackSize());
                    if (!das::simulateProgram(program, ctx, errLog)) {
                        fprintf(stderr, "[writer simulate failed]\n%s\n", errLog.str().c_str());
                        innerRc = kSimulateFailed;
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
                        fprintf(stderr, "[writer serializeScript failed] ok=%d size=%zu\n",
                                serOk ? 1 : 0, storage.buffer.size());
                        innerRc = kSerializeFailed;
                    } else {
                        payloadSize = static_cast<uint32_t>(storage.buffer.size());
                        totalLength = kEnvelopeHeaderSize + payloadSize;
                        raw = static_cast<uint8_t*>(malloc(totalLength));
                        if (!raw) {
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
        fprintf(stderr, "[writer das::exception] %s\n", ex.what());
        if (modulesInit) {
            das::Module::Shutdown();
        }
        return kSerializeFailed;
    } catch (...) {
        fprintf(stderr, "[writer unknown exception]\n");
        if (modulesInit) {
            das::Module::Shutdown();
        }
        return kSerializeFailed;
    }
}

#if defined(__EMSCRIPTEN__)
SerializedBlob g_lastWasmBlob{};
#endif

} // namespace

#if defined(__EMSCRIPTEN__)

NOVA_WRITER_EXPORT int32_t nova_writer_serialize_host_a(int32_t alterModuleHash) noexcept {
    if (g_lastWasmBlob.bytes) {
        free(g_lastWasmBlob.bytes);
        g_lastWasmBlob = SerializedBlob{};
    }
    return CompileAndSerializeHostA(alterModuleHash != 0, g_lastWasmBlob);
}

NOVA_WRITER_EXPORT const uint8_t* nova_writer_get_ptr() noexcept {
    return g_lastWasmBlob.bytes;
}

NOVA_WRITER_EXPORT uint32_t nova_writer_get_len() noexcept {
    return g_lastWasmBlob.totalLength;
}

NOVA_WRITER_EXPORT uint32_t nova_writer_get_payload_len() noexcept {
    return g_lastWasmBlob.payloadSize;
}

NOVA_WRITER_EXPORT uint32_t nova_writer_get_serializer_version() noexcept {
    return das::AstSerializer::getVersion();
}

NOVA_WRITER_EXPORT void nova_writer_release() noexcept {
    if (g_lastWasmBlob.bytes) {
        free(g_lastWasmBlob.bytes);
        g_lastWasmBlob = SerializedBlob{};
    }
}

#else

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    bool alterModuleHash = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--alter-module-hash") == 0) {
            alterModuleHash = true;
        } else if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
            outPath = argv[++i];
        } else if (!outPath) {
            outPath = argv[i];
        }
    }
    if (!outPath) {
        fprintf(stderr, "Usage: nova_restore_writer <output.nvprog> [--alter-module-hash]\n");
        return 2;
    }

    SerializedBlob blob{};
    const int32_t rc = CompileAndSerializeHostA(alterModuleHash, blob);
    if (rc != kOk || !blob.bytes) {
        fprintf(stderr, "Serialize failed with code %d\n", static_cast<int>(rc));
        return 1;
    }

    FILE* fp = fopen(outPath, "wb");
    if (!fp) {
        fprintf(stderr, "Failed to open output file: %s\n", outPath);
        free(blob.bytes);
        return 1;
    }
    const size_t written = fwrite(blob.bytes, 1u, blob.totalLength, fp);
    fclose(fp);
    if (written != blob.totalLength) {
        fprintf(stderr, "Short write: %zu / %u\n", written, blob.totalLength);
        free(blob.bytes);
        return 1;
    }

    printf(
        "{\"status\":\"ok\",\"targetPointerSize\":%u,\"dasSerializerVersion\":%u,"
        "\"envelopeBytes\":%u,\"payloadBytes\":%u,\"alterModuleHash\":%s,"
        "\"layoutDigest\":\"0x%016llx\",\"bindingDigest\":\"0x%016llx\","
        "\"payloadFnv64\":\"0x%016llx\",\"moduleSemanticHash\":\"0x%016llx\"}\n",
        static_cast<unsigned>(sizeof(void*)),
        static_cast<unsigned>(das::AstSerializer::getVersion()),
        static_cast<unsigned>(blob.totalLength),
        static_cast<unsigned>(blob.payloadSize),
        alterModuleHash ? "true" : "false",
        static_cast<unsigned long long>(blob.layoutDigest),
        static_cast<unsigned long long>(blob.bindingDigest),
        static_cast<unsigned long long>(blob.payloadFnv64),
        static_cast<unsigned long long>(blob.moduleSemanticHash));
    free(blob.bytes);
    return 0;
}

#endif
