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

struct ScopedMallocBuffer final {
    uint8_t* ptr = nullptr;

    ScopedMallocBuffer() noexcept = default;
    explicit ScopedMallocBuffer(uint8_t* p) noexcept : ptr(p) {}
    ScopedMallocBuffer(const ScopedMallocBuffer&) = delete;
    ScopedMallocBuffer& operator=(const ScopedMallocBuffer&) = delete;

    ~ScopedMallocBuffer() noexcept {
        reset();
    }

    void reset(uint8_t* p = nullptr) noexcept {
        if (ptr) {
            free(ptr);
        }
        ptr = p;
    }

    uint8_t* release() noexcept {
        uint8_t* out = ptr;
        ptr = nullptr;
        return out;
    }
};

struct ScopedDasModules final {
    bool initialized = false;

    ScopedDasModules() noexcept = default;
    ScopedDasModules(const ScopedDasModules&) = delete;
    ScopedDasModules& operator=(const ScopedDasModules&) = delete;

    ~ScopedDasModules() noexcept {
        shutdown();
    }

    void shutdown() noexcept {
        if (initialized) {
            try {
                das::Module::Shutdown();
            } catch (...) {
            }
            initialized = false;
        }
    }
};

#if !defined(__EMSCRIPTEN__)
struct ScopedFile final {
    FILE* fp = nullptr;

    ScopedFile() noexcept = default;
    explicit ScopedFile(FILE* f) noexcept : fp(f) {}
    ScopedFile(const ScopedFile&) = delete;
    ScopedFile& operator=(const ScopedFile&) = delete;

    ~ScopedFile() noexcept {
        if (fp) {
            (void)fclose(fp);
            fp = nullptr;
        }
    }

    [[nodiscard]] bool closeAndCheck() noexcept {
        if (!fp) {
            return true;
        }
        const bool flushOk = (fflush(fp) == 0);
        const bool closeOk = (fclose(fp) == 0);
        fp = nullptr;
        return flushOk && closeOk;
    }
};
#endif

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
    if (!scriptName || !scriptSource || kNovaBuiltinDasLen == 0u) {
        return nullptr;
    }
    const size_t scriptLen = strlen(scriptSource);
    if (scriptLen == 0u || scriptLen > static_cast<size_t>(UINT32_MAX)) {
        return nullptr;
    }
    char builtinPath[512];
    const int pathLen = snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    if (pathLen <= 0 || static_cast<size_t>(pathLen) >= sizeof(builtinPath)) {
        return nullptr;
    }

    auto fAccess = das::make_smart<das::FsFileAccess>();
    fAccess->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fAccess->setFileInfo(
        scriptName,
        das::FileInfoPtr(new das::TextFileInfo(scriptSource, static_cast<uint32_t>(scriptLen), false)));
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

    void release() noexcept {
        if (bytes) {
            free(bytes);
            bytes = nullptr;
        }
        totalLength = 0u;
        payloadSize = 0u;
        bindingDigest = 0u;
        layoutDigest = 0u;
        payloadFnv64 = 0u;
        moduleSemanticHash = 0u;
    }
};

int32_t CompileAndSerializeHostA(bool alterModuleHash, SerializedBlob& outBlob) noexcept {
    outBlob.release();
    const HostStateLayout layout = ExpectedHostStateLayout();
    if (ValidateHostStateLayout(layout) != kOk) {
        return kBadLayout;
    }

    ScopedAlterModuleHash alterGuard(alterModuleHash);
    g_bindings.onScoreEvent = &DefaultScoreEventSink;
    g_bindings.userData = &g_events;
    if (ValidateBindings(g_bindings) != kOk) {
        return kMissingBinding;
    }

    ScopedDasModules dasModules;
    ScopedMallocBuffer raw;
    try {
        das::setDasRoot(".");
        NEED_MODULE(Module_BuiltIn);
        NEED_FUSION;
        NEED_MODULE(Module_NovaHost);
        das::Module::Initialize();
        dasModules.initialized = true;

        das::Module* novaHostMod = das::Module::require("nova_host");
        if (!novaHostMod) {
            return kMissingBinding;
        }
        const uint64_t modSemanticHash = novaHostMod->getOwnSemanticHash();

        int32_t innerRc = kOk;
        uint32_t totalLength = 0u;
        uint32_t payloadSize = 0u;
        const uint64_t layoutDigest = ComputeHostStateLayoutDigest(layout);
        const uint64_t bindingDigest = ComputeCanonicalBindingDigest();
        uint64_t payloadFnv64 = 0u;

        // Keep all daScript objects (ModuleGroup, FileAccess, ProgramPtr, AstSerializer, Storage)
        // strictly scoped BEFORE das::Module::Shutdown() tears down global daScript state.
        {
            das::ModuleGroup libGroup;
            auto fAccess = MakeInMemoryFileAccess("host_a.das", kHostAScript);
            if (!fAccess) {
                fprintf(stderr, "[writer in-memory file access setup failed]\n");
                innerRc = kSerializeFailed;
            } else {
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

                        const size_t rawPayloadLen = storage.buffer.size();
                        if (!serOk || rawPayloadLen == 0u || rawPayloadLen > kMaxEnvelopePayloadBytes) {
                            fprintf(stderr, "[writer serializeScript failed] ok=%d size=%zu\n",
                                    serOk ? 1 : 0, rawPayloadLen);
                            innerRc = kSerializeFailed;
                        } else {
                            payloadSize = static_cast<uint32_t>(rawPayloadLen);
                            totalLength = kEnvelopeHeaderSize + payloadSize;
                            raw.reset(static_cast<uint8_t*>(malloc(static_cast<size_t>(totalLength))));
                            if (!raw.ptr) {
                                innerRc = kSerializeFailed;
                            } else {
                                payloadFnv64 = Fnv1a64Bytes(storage.buffer.data(), static_cast<size_t>(payloadSize));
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
                                if (!EncodeEnvelopeHeaderChecked(header, raw.ptr, static_cast<size_t>(totalLength))) {
                                    innerRc = kSerializeFailed;
                                } else {
                                    memcpy(raw.ptr + kEnvelopeHeaderSize,
                                           storage.buffer.data(),
                                           static_cast<size_t>(payloadSize));
                                    EnvelopeHeader verified{};
                                    const int32_t verifyRc = DecodeAndValidateEnvelope(
                                        raw.ptr,
                                        static_cast<size_t>(totalLength),
                                        das::AstSerializer::getVersion(),
                                        static_cast<uint32_t>(sizeof(void*)),
                                        layoutDigest,
                                        bindingDigest,
                                        false,
                                        verified);
                                    if (verifyRc != kOk) {
                                        fprintf(stderr, "[writer self-verify failed] rc=%d\n", static_cast<int>(verifyRc));
                                        innerRc = kSerializeFailed;
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }

        dasModules.shutdown();

        if (innerRc != kOk || !raw.ptr) {
            return innerRc != kOk ? innerRc : kSerializeFailed;
        }

        outBlob.bytes = raw.release();
        outBlob.totalLength = totalLength;
        outBlob.payloadSize = payloadSize;
        outBlob.bindingDigest = bindingDigest;
        outBlob.layoutDigest = layoutDigest;
        outBlob.payloadFnv64 = payloadFnv64;
        outBlob.moduleSemanticHash = modSemanticHash;
        return kOk;
    } catch (const das::exception& ex) {
        fprintf(stderr, "[writer das::exception] %s\n", ex.what());
        return kSerializeFailed;
    } catch (...) {
        fprintf(stderr, "[writer unknown exception]\n");
        return kSerializeFailed;
    }
}

#if defined(__EMSCRIPTEN__)
SerializedBlob g_lastWasmBlob{};
#endif

} // namespace

#if defined(__EMSCRIPTEN__)

NOVA_WRITER_EXPORT int32_t nova_writer_serialize_host_a(int32_t alterModuleHash) noexcept {
    g_lastWasmBlob.release();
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
    g_lastWasmBlob.release();
}

#else

int main(int argc, char** argv) {
    const char* outPath = nullptr;
    bool alterModuleHash = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--alter-module-hash") == 0) {
            alterModuleHash = true;
        } else if (strcmp(argv[i], "-o") == 0) {
            if (i + 1 >= argc || outPath != nullptr) {
                fprintf(stderr, "Usage: nova_restore_writer <output.nvprog> [--alter-module-hash]\n");
                return 2;
            }
            outPath = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 2;
        } else if (!outPath) {
            outPath = argv[i];
        } else {
            fprintf(stderr, "Unexpected extra argument: %s\n", argv[i]);
            return 2;
        }
    }
    if (!outPath || outPath[0] == '\0') {
        fprintf(stderr, "Usage: nova_restore_writer <output.nvprog> [--alter-module-hash]\n");
        return 2;
    }

    SerializedBlob blob{};
    const int32_t rc = CompileAndSerializeHostA(alterModuleHash, blob);
    if (rc != kOk || !blob.bytes) {
        blob.release();
        fprintf(stderr, "Serialize failed with code %d\n", static_cast<int>(rc));
        return 1;
    }

    ScopedFile outFile(fopen(outPath, "wb"));
    if (!outFile.fp) {
        fprintf(stderr, "Failed to open output file: %s\n", outPath);
        blob.release();
        return 1;
    }
    const size_t written = fwrite(blob.bytes, 1u, static_cast<size_t>(blob.totalLength), outFile.fp);
    const bool closeOk = outFile.closeAndCheck();
    if (written != static_cast<size_t>(blob.totalLength) || !closeOk) {
        fprintf(stderr, "Write/close failed: %zu / %u (closeOk=%d)\n",
                written, blob.totalLength, closeOk ? 1 : 0);
        (void)remove(outPath);
        blob.release();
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
    blob.release();
    return 0;
}

#endif
