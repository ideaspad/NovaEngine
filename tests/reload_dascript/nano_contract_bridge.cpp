// Isolated private Nano AOT bridge TU testing the read-only templates/web/runtime2d_nano_aot_module.das
// contract on real daScript 0.6.6 Standalone Nano AOT (zero compiler frontend, zero STL, zero exceptions).

#include "nano_contract_bridge.hpp"

#include "daScript/nano_print.h"
#include "nano_contract.das.h"

#include <new>
#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

static_assert(DAS_ENABLE_EXCEPTIONS == 0, "libDaScriptNano shadow das_config.h must disable exceptions");

namespace nova::c20_nano {
namespace {

using namespace nova;
using namespace nova::runtime2d;
using GenCtx = das::nova_runtime2d::Runtime2DStepCtx;
using GenStandalone = das::ctx_nano_contract::Standalone;
static_assert(kMaxScriptFields == 16u);

void QuietNanoPrint(const char*) {}

void CopyBoundedUtf8(char* dst, size_t cap, const char* src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src == nullptr) {
        dst[0] = '\0';
        return;
    }
    const size_t len = strlen(src);
    size_t n = len < (cap - 1u) ? len : (cap - 1u);
    if (n > 0u) {
        memcpy(dst, src, n);
    }
    dst[n] = '\0';
}

[[nodiscard]] Error MakeNanoError(ErrorCode code, const char* message, uint32_t pos = 0u) noexcept {
    return Error{code, StringView("C20.NanoContract"), StringView(message), pos};
}

} // namespace

struct NanoContractHostImpl {
    GenStandalone* ctx = nullptr;
    uint32_t version = 1u;
    uint32_t bindingFailures = 0u;
    uint32_t fieldCount = 0u;
    ScriptFieldKV fields[kMaxScriptFields]{};
    char lastDiag[256]{};

    NanoContractHostImpl() noexcept {
        das::das_nano_set_print(&QuietNanoPrint);
        ctx = new GenStandalone();
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), "ok");
    }
    ~NanoContractHostImpl() noexcept {
        delete ctx;
        ctx = nullptr;
    }

    Result<void> FieldCapacityFailure() noexcept {
        constexpr const char* msg = "script field capacity exceeded";
        CopyBoundedUtf8(lastDiag, sizeof(lastDiag), msg);
        return Result<void>::Failure(MakeNanoError(ErrorCode::OutOfCapacity, msg, 17u));
    }
};

NanoContractHost2D::~NanoContractHost2D() { Shutdown(); }

Result<void> NanoContractHost2D::Initialize(AllocatorContext allocator) noexcept {
    Shutdown();
    if (!allocator.IsValid()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidArgument, "invalid allocator", 1u));
    }
    void* mem = allocator.allocate(allocator.state, sizeof(NanoContractHostImpl), alignof(NanoContractHostImpl));
    if (mem == nullptr) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::OutOfMemory, "NanoContractHostImpl OOM", 2u));
    }
    m_allocator = allocator;
    m_impl = new (mem) NanoContractHostImpl();
    if (m_impl->ctx == nullptr) {
        Shutdown();
        return Result<void>::Failure(MakeNanoError(ErrorCode::OutOfMemory, "Nano context OOM", 3u));
    }
    return Result<void>::Success();
}

void NanoContractHost2D::Shutdown() noexcept {
    if (m_impl != nullptr) {
        m_impl->~NanoContractHostImpl();
        m_allocator.deallocate(m_allocator.state, m_impl, sizeof(NanoContractHostImpl), alignof(NanoContractHostImpl));
        m_impl = nullptr;
    }
    m_allocator = AllocatorContext{};
}

bool NanoContractHost2D::IsInitialized() const noexcept {
    return m_impl != nullptr && m_impl->ctx != nullptr;
}

Result<void> NanoContractHost2D::LoadSource(StringView, StringView) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "not initialized", 4u));
    }
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> NanoContractHost2D::TryReload(StringView, StringView) noexcept {
    if (m_impl != nullptr) {
        ++m_impl->bindingFailures;
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "dynamic reload unsupported in nano-aot profile");
    }
    return Result<void>::Failure(
        MakeNanoError(ErrorCode::UnsupportedPlatform, "dynamic reload unsupported in nano-aot profile", 5u));
}

Result<void> NanoContractHost2D::Step(const ScriptTickInput& input, ScriptTickOutput& out) noexcept {
    out = ScriptTickOutput{};
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "not initialized", 10u));
    }
    if (m_impl->fieldCount > kMaxScriptFields) {
        return m_impl->FieldCapacityFailure();
    }

    GenCtx dasCtx{};
    memset(&dasCtx, 0, sizeof(dasCtx));
    dasCtx.simTick = input.simTick;
    dasCtx.moveX = input.moveX;
    dasCtx.moveY = input.moveY;
    dasCtx.levelId = input.levelId;
    dasCtx.jumpPressed = input.jumpPressed ? 1 : 0;
    dasCtx.primaryPressed = input.primaryPressed ? 1 : 0;
    dasCtx.secondaryPressed = input.secondaryPressed ? 1 : 0;
    dasCtx.uiActionClicked = input.uiActionClicked ? 1 : 0;
    for (uint32_t i = 0u; i < m_impl->fieldCount; ++i) {
        dasCtx.fieldIds[i] = m_impl->fields[i].fieldId;
        dasCtx.fieldValues[i] = m_impl->fields[i].value;
    }
    dasCtx.fieldCount = m_impl->fieldCount;
    dasCtx.speedMultiplier = 1.0f;

    jmp_buf env;
    jmp_buf* prev = m_impl->ctx->throwBuf;
    m_impl->ctx->throwBuf = &env;
    m_impl->ctx->exception = nullptr;

    bool panicked = false;
    if (setjmp(env) == 0) {
        m_impl->ctx->on_step(dasCtx);
        if (m_impl->ctx->exception != nullptr) {
            panicked = true;
        }
    } else {
        panicked = true;
    }
    m_impl->ctx->throwBuf = prev;

    if (panicked) {
        const char* exc = m_impl->ctx->exception;
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                        (exc != nullptr && exc[0] != '\0') ? exc : "nano-aot runtime exception");
        m_impl->ctx->exception = nullptr;
        out = ScriptTickOutput{};
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "nano-aot runtime exception", 11u));
    }

    // Intercept sentinel fieldCount == 17u BEFORE copying; never index with 17.
    if (dasCtx.fieldCount > kMaxScriptFields) {
        out = ScriptTickOutput{};
        return m_impl->FieldCapacityFailure();
    }
    const uint32_t commitCount = dasCtx.fieldCount;
    for (uint32_t i = 0u; i < commitCount; ++i) {
        m_impl->fields[i] = ScriptFieldKV{dasCtx.fieldIds[i], dasCtx.fieldValues[i]};
    }
    m_impl->fieldCount = commitCount;

    out.scoreDelta = dasCtx.scoreDelta;
    out.progressDelta = dasCtx.progressDelta;
    out.speedMultiplier = (dasCtx.speedMultiplier > 0.0f && dasCtx.speedMultiplier <= 10.0f) ? dasCtx.speedMultiplier : 1.0f;
    out.scriptVersion = m_impl->version;
    out.requestLevelAdvance = (dasCtx.requestLevelAdvance != 0);
    out.statusUpdated = (dasCtx.statusUpdated != 0);
    if (out.statusUpdated) {
        CopyBoundedUtf8(out.statusUtf8, sizeof(out.statusUtf8), dasCtx.statusText);
    }
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

Result<void> NanoContractHost2D::ExportState(Span<ScriptFieldKV> outFields, uint32_t& outCount) const noexcept {
    outCount = 0u;
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "not initialized", 13u));
    }
    if (m_impl->fieldCount > kMaxScriptFields) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::OutOfCapacity, "script state overflow", 17u));
    }
    if (outFields.Size() < m_impl->fieldCount) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::OutOfCapacity, "script state buffer too small", 13u));
    }
    if (m_impl->fieldCount > 0u && outFields.Data() == nullptr) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidArgument, "null export buffer", 13u));
    }
    for (uint32_t i = 0u; i < m_impl->fieldCount; ++i) {
        outFields[i] = m_impl->fields[i];
    }
    outCount = m_impl->fieldCount;
    return Result<void>::Success();
}

Result<void> NanoContractHost2D::ImportState(Span<const ScriptFieldKV> fields) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "not initialized", 14u));
    }
    if (fields.Size() > kMaxScriptFields) {
        return m_impl->FieldCapacityFailure();
    }
    if (fields.Size() > 0u && fields.Data() == nullptr) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidArgument, "null import buffer", 14u));
    }
    const uint32_t n = static_cast<uint32_t>(fields.Size());
    ScriptFieldKV candidate[kMaxScriptFields]{};
    for (uint32_t i = 0u; i < n; ++i) {
        for (uint32_t j = 0u; j < i; ++j) {
            if (candidate[j].fieldId == fields[i].fieldId) {
                CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "duplicate script fieldId in ImportState");
                return Result<void>::Failure(MakeNanoError(ErrorCode::AlreadyExists, "duplicate script fieldId", 14u));
            }
        }
        candidate[i] = fields[i];
    }
    for (uint32_t i = 0u; i < n; ++i) {
        m_impl->fields[i] = candidate[i];
    }
    m_impl->fieldCount = n;
    // Like ExportState, a successful state transfer may be a rollback. Preserve the
    // script diagnostic until the next invocation, reset or reload reports its own result.
    return Result<void>::Success();
}

Result<void> NanoContractHost2D::Reset() noexcept {
    return ResetWithLevel(1u);
}

Result<void> NanoContractHost2D::ResetWithLevel(uint32_t levelId) noexcept {
    if (!IsInitialized()) {
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "not initialized", 15u));
    }
    GenCtx dasCtx{};
    memset(&dasCtx, 0, sizeof(dasCtx));
    dasCtx.levelId = levelId;
    dasCtx.speedMultiplier = 1.0f;

    jmp_buf env;
    jmp_buf* prev = m_impl->ctx->throwBuf;
    m_impl->ctx->throwBuf = &env;
    m_impl->ctx->exception = nullptr;

    bool panicked = false;
    if (setjmp(env) == 0) {
        m_impl->ctx->on_reset(dasCtx);
        if (m_impl->ctx->exception != nullptr) {
            panicked = true;
        }
    } else {
        panicked = true;
    }
    m_impl->ctx->throwBuf = prev;

    if (panicked) {
        const char* exc = m_impl->ctx->exception;
        CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag),
                        (exc != nullptr && exc[0] != '\0') ? exc : "nano-aot reset exception");
        m_impl->ctx->exception = nullptr;
        return Result<void>::Failure(MakeNanoError(ErrorCode::InvalidState, "nano-aot reset exception", 15u));
    }
    if (dasCtx.fieldCount > kMaxScriptFields) {
        return m_impl->FieldCapacityFailure();
    }
    const uint32_t commitCount = dasCtx.fieldCount;
    for (uint32_t i = 0u; i < commitCount; ++i) {
        m_impl->fields[i] = ScriptFieldKV{dasCtx.fieldIds[i], dasCtx.fieldValues[i]};
    }
    m_impl->fieldCount = commitCount;
    CopyBoundedUtf8(m_impl->lastDiag, sizeof(m_impl->lastDiag), "ok");
    return Result<void>::Success();
}

uint32_t NanoContractHost2D::CurrentVersion() const noexcept {
    return IsInitialized() ? m_impl->version : 0u;
}

uint32_t NanoContractHost2D::BindingFailureCount() const noexcept {
    return m_impl != nullptr ? m_impl->bindingFailures : 0u;
}

StringView NanoContractHost2D::LastDiagnostic() const noexcept {
    return m_impl != nullptr ? StringView(m_impl->lastDiag) : StringView();
}

} // namespace nova::c20_nano
