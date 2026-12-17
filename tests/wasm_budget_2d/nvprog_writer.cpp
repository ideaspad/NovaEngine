// Offline wasm32 .nvprog serializer tool for Tier B (run strictly in Node.js at build time).
// NEVER linked into Tier A or Tier B runtime WASM shells!
// ADR-0012: zero STL containers/strings/aliases in own code.

#include "nvprog_host_module.hpp"

#include "daScript/ast/ast_serializer.h"
#include "nova_embedded_builtin_das.h"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__EMSCRIPTEN__)
#define NOVA_WRITER_EXPORT extern "C" __attribute__((used, visibility("default")))
#else
#error "nvprog_writer.cpp is an offline Emscripten wasm32 serializer tool"
#endif

namespace {

using namespace nova::budget2d;
using namespace nova::budget2d::detail;

constexpr uint32_t kMaxScriptBytes = 1024u * 1024u;
constexpr size_t kErrCap = 4096u;

struct WriterResult {
    uint8_t* bytes = nullptr;
    uint32_t totalLen = 0u;
    uint32_t payloadLen = 0u;
};

WriterResult g_out{};
char g_err[kErrCap]{};

void ClearOut() noexcept {
    if (g_out.bytes != nullptr) {
        free(g_out.bytes);
        g_out = WriterResult{};
    }
}

void SetErr(const char* msg) noexcept {
    if (msg == nullptr) {
        g_err[0] = '\0';
        return;
    }
    const size_t n = strlen(msg);
    const size_t m = n < (kErrCap - 1u) ? n : (kErrCap - 1u);
    memcpy(g_err, msg, m);
    g_err[m] = '\0';
}

das::CodeOfPolicies MakePolicies() {
    das::CodeOfPolicies p;
    p.no_unsafe = true;
    p.no_global_variables = true;
    p.no_init = true;
    p.no_init_check = false;
    p.stack = 64u * 1024u;
    p.max_heap_allocated = 4u * 1024u * 1024u;
    p.max_string_heap_allocated = 512u * 1024u;
    p.fail_on_no_aot = false;
    p.version_2_syntax = true;
    return p;
}

das::FileAccessPtr MakeMemAccess(const char* name, const char* src, uint32_t len) {
    auto fa = das::make_smart<das::FsFileAccess>();
    char builtinPath[512];
    snprintf(builtinPath, sizeof(builtinPath), "%s/daslib/builtin.das", das::getDasRoot().c_str());
    fa->setFileInfo(
        builtinPath,
        das::FileInfoPtr(new das::TextFileInfo(
            reinterpret_cast<const char*>(kNovaBuiltinDasBytes), kNovaBuiltinDasLen, false)));
    fa->setFileInfo(name, das::FileInfoPtr(new das::TextFileInfo(src, len, false)));
    return fa;
}

} // namespace

NOVA_WRITER_EXPORT void* nova_writer_alloc(uint32_t sz) noexcept {
    if (sz == 0u || sz > kMaxScriptBytes + 1u) {
        return nullptr;
    }
    return malloc(sz);
}

NOVA_WRITER_EXPORT void nova_writer_free(void* p) noexcept {
    free(p);
}

NOVA_WRITER_EXPORT int32_t nova_writer_serialize(const char* name,
                                                 const char* src,
                                                 uint32_t srcLen,
                                                 int32_t alterModuleHash) noexcept {
    ClearOut();
    g_err[0] = '\0';
    if (!name || name[0] == '\0' || !src || srcLen == 0u || srcLen > kMaxScriptBytes) {
        SetErr("invalid script arguments");
        return kScriptSerializeFail;
    }

    g_alterModuleSemanticHash = (alterModuleHash != 0);
    bool modInit = false;
    try {
        das::setDasRoot(".");
        NEED_MODULE(Module_BuiltIn);
        NEED_FUSION;
        NEED_MODULE(Module_NovaBudgetHost);
        das::Module::Initialize();
        modInit = true;

        das::Module* mod = das::Module::require("nova_budget_host");
        if (!mod) {
            SetErr("nova_budget_host module missing");
            das::Module::Shutdown();
            return kScriptBindingMismatch;
        }
        const uint64_t semHash = mod->getOwnSemanticHash();

        int32_t rc = kScriptOk;
        uint8_t* raw = nullptr;
        uint32_t totalLen = 0u;
        uint32_t payloadLen = 0u;
        {
            das::ModuleGroup libGroup;
            auto fa = MakeMemAccess(name, src, srcLen);
            das::TextWriter errLog;
            das::ProgramPtr prog = das::compileDaScript(name, fa, errLog, libGroup, MakePolicies());
            if (!prog || prog->failed()) {
                SetErr(errLog.str().c_str());
                rc = kScriptSerializeFail;
            } else {
                {
                    das::Context ctx(prog->getContextStackSize());
                    if (!das::simulateProgram(prog, ctx, errLog)) {
                        SetErr(errLog.str().c_str());
                        rc = kScriptSimulateFail;
                    } else if (!ctx.findFunction("init_world") || !ctx.findFunction("step_world") ||
                               !ctx.findFunction("trigger_panic")) {
                        SetErr("missing init_world / step_world / trigger_panic export");
                        rc = kScriptMissingExport;
                    }
                }
                if (rc == kScriptOk) {
                    das::SerializationStorageVector storage;
                    bool ok = false;
                    {
                        das::AstSerializer ser(&storage, true);
                        ok = ser.serializeScript(prog);
                        ser.moduleLibrary = nullptr;
                        if (ser.failed) {
                            ok = false;
                        }
                    }
                    storage.flush();
                    prog.reset();

                    if (!ok || storage.buffer.empty() || storage.buffer.size() > kNvprogMaxPayloadBytes) {
                        SetErr("AstSerializer::serializeScript failed");
                        rc = kScriptSerializeFail;
                    } else {
                        payloadLen = static_cast<uint32_t>(storage.buffer.size());
                        totalLen = kNvprogHeaderSize + payloadLen;
                        raw = static_cast<uint8_t*>(malloc(totalLen));
                        if (!raw) {
                            SetErr("malloc failed");
                            rc = kScriptSerializeFail;
                        } else {
                            NvprogEnvelopeHeader hdr{};
                            memcpy(hdr.magic, kNvprogMagic, 8u);
                            hdr.envelopeVersion = kNvprogEnvelopeVersion;
                            hdr.dasSerializerVersion = das::AstSerializer::getVersion();
                            hdr.targetPointerSize = static_cast<uint32_t>(sizeof(void*));
                            hdr.flags = 0u;
                            hdr.layoutDigest = ComputeWorldLayoutDigest();
                            hdr.bindingDigest = ComputeBudgetBindingDigest();
                            hdr.payloadFnv64 = Fnv64Bytes(storage.buffer.data(), payloadLen);
                            hdr.payloadSize = payloadLen;
                            hdr.reserved0 = 0u;
                            hdr.moduleSemanticHash = semHash;
                            EncodeNvprogHeader(hdr, raw);
                            memcpy(raw + kNvprogHeaderSize, storage.buffer.data(), payloadLen);
                        }
                    }
                }
            }
        }
        das::Module::Shutdown();
        modInit = false;

        if (rc != kScriptOk || !raw) {
            free(raw);
            return rc != kScriptOk ? rc : kScriptSerializeFail;
        }
        g_out.bytes = raw;
        g_out.totalLen = totalLen;
        g_out.payloadLen = payloadLen;
        return kScriptOk;
    } catch (const das::exception& ex) {
        SetErr(ex.what());
        if (modInit) {
            das::Module::Shutdown();
        }
        return kScriptSerializeFail;
    } catch (...) {
        SetErr("unknown exception in nvprog_writer");
        if (modInit) {
            das::Module::Shutdown();
        }
        return kScriptSerializeFail;
    }
}

NOVA_WRITER_EXPORT const uint8_t* nova_writer_get_ptr() noexcept {
    return g_out.bytes;
}

NOVA_WRITER_EXPORT uint32_t nova_writer_get_len() noexcept {
    return g_out.totalLen;
}

NOVA_WRITER_EXPORT uint32_t nova_writer_get_payload_len() noexcept {
    return g_out.payloadLen;
}

NOVA_WRITER_EXPORT const char* nova_writer_get_error() noexcept {
    return g_err;
}

NOVA_WRITER_EXPORT void nova_writer_release() noexcept {
    ClearOut();
}
