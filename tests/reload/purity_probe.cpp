#include "reload.hpp"
#include "reflection.hpp"

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

using namespace nova;
using namespace nova::reload;

namespace {

// ---- Round 7 ReloadDiagnostic layout & noexcept copy/move zero-STL checks ----
static_assert(sizeof(ReloadDiagnostic::file) == 128u);
static_assert(sizeof(ReloadDiagnostic::detail) == 320u);
static_assert(sizeof(ReloadDiagnostic) >=
              sizeof(Error) + sizeof(ReloadDiagnostic::file) + sizeof(ReloadDiagnostic::detail));
static_assert(alignof(ReloadDiagnostic) >= alignof(uint64_t));
static_assert(alignof(ReloadDiagnostic) >= alignof(Error));
static_assert(offsetof(ReloadDiagnostic, error) == 0u);
static_assert(offsetof(ReloadDiagnostic, detail) > offsetof(ReloadDiagnostic, file));
static_assert(offsetof(ReloadDiagnostic, detail) + sizeof(ReloadDiagnostic::detail) <= sizeof(ReloadDiagnostic));

static_assert(requires { { ReloadDiagnostic{} } noexcept; });
static_assert(requires(const ReloadDiagnostic& src) { { ReloadDiagnostic(src) } noexcept; });
static_assert(requires(ReloadDiagnostic& dst, const ReloadDiagnostic& src) { { dst = src } noexcept; });
static_assert(requires(ReloadDiagnostic&& src) { { ReloadDiagnostic(std::move(src)) } noexcept; });
static_assert(requires(ReloadDiagnostic& dst, ReloadDiagnostic&& src) { { dst = std::move(src) } noexcept; });
static_assert(requires(const ReloadDiagnostic& diag) { { diag.IsOk() } noexcept; });
static_assert(requires(const MethodSignature& a, const MethodSignature& b) { { a == b } noexcept; });

bool ViewEquals(StringView view, const char* expected) noexcept {
    const size_t expectedLen = strlen(expected);
    return view.Size() == expectedLen && (expectedLen == 0u || memcmp(view.Data(), expected, expectedLen) == 0);
}

bool VerifyReloadDiagnosticCopyMoveZeroStl() noexcept {
    // 1. Default state
    ReloadDiagnostic src{};
    if (!src.IsOk() || src.phase != ReloadPhase::None || src.file[0] != '\0' || src.detail[0] != '\0') {
        return false;
    }

    // 2. SetDiagnostic owns buffers and binds error.message into own detail[]
    SetDiagnostic(src, ErrorCode::VersionMismatch, ReloadPhase::Migration, StringView("field type changed"), 100u, 12u,
                  7u, StringView("scripts/player.das"), 42u);
    if (src.IsOk() || src.error.code != ErrorCode::VersionMismatch || src.phase != ReloadPhase::Migration ||
        src.program != 100u || src.module != 12u || src.fieldId != 7u || src.line != 42u ||
        src.error.message.Data() != src.detail || !ViewEquals(src.error.message, "field type changed") ||
        strcmp(src.file, "scripts/player.das") != 0) {
        return false;
    }

    // 3. Copy constructor rebases error.message into destination's detail[]
    ReloadDiagnostic copied(src);
    ClearDiagnostic(src);
    if (copied.error.message.Data() != copied.detail || !ViewEquals(copied.error.message, "field type changed") ||
        strcmp(copied.file, "scripts/player.das") != 0 || copied.program != 100u || copied.module != 12u ||
        copied.fieldId != 7u || copied.line != 42u || copied.phase != ReloadPhase::Migration) {
        return false;
    }

    // 4. Copy assignment rebases error.message and self-copy preserves state
    ReloadDiagnostic assigned{};
    assigned = copied;
    ClearDiagnostic(copied);
    if (assigned.error.message.Data() != assigned.detail || !ViewEquals(assigned.error.message, "field type changed") ||
        strcmp(assigned.file, "scripts/player.das") != 0) {
        return false;
    }
    ReloadDiagnostic& copySelfRef = assigned;
    assigned = copySelfRef;
    if (assigned.error.message.Data() != assigned.detail || !ViewEquals(assigned.error.message, "field type changed")) {
        return false;
    }

    // 5. Move constructor rebases error.message into moved destination
    ReloadDiagnostic moved(std::move(assigned));
    ClearDiagnostic(assigned);
    if (moved.error.message.Data() != moved.detail || !ViewEquals(moved.error.message, "field type changed") ||
        strcmp(moved.file, "scripts/player.das") != 0 || moved.error.code != ErrorCode::VersionMismatch) {
        return false;
    }

    // 6. Move assignment rebases error.message and self-move preserves state
    ReloadDiagnostic moveAssigned{};
    moveAssigned = std::move(moved);
    ClearDiagnostic(moved);
    if (moveAssigned.error.message.Data() != moveAssigned.detail ||
        !ViewEquals(moveAssigned.error.message, "field type changed") ||
        strcmp(moveAssigned.file, "scripts/player.das") != 0) {
        return false;
    }
    ReloadDiagnostic& moveSelfRef = moveAssigned;
    moveAssigned = std::move(moveSelfRef);
    if (moveAssigned.error.message.Data() != moveAssigned.detail ||
        !ViewEquals(moveAssigned.error.message, "field type changed")) {
        return false;
    }

    // 7. Interior detail slice rebasing and external literal preservation
    moveAssigned.error.message = StringView(moveAssigned.detail + 6u, 4u); // "type"
    ReloadDiagnostic sliceCopy(moveAssigned);
    if (sliceCopy.error.message.Data() != sliceCopy.detail + 6u || !ViewEquals(sliceCopy.error.message, "type")) {
        return false;
    }
    static constexpr char kExternalMsg[] = "external-static-literal";
    sliceCopy.error.message = StringView(kExternalMsg);
    ReloadDiagnostic extCopy(sliceCopy);
    if (extCopy.error.message.Data() != kExternalMsg || !ViewEquals(extCopy.error.message, kExternalMsg)) {
        return false;
    }

    // 8. Embedded NUL and oversized truncation safety (always NUL-terminated)
    const char withNul[5] = {'a', 'b', '\0', 'c', 'd'};
    ReloadDiagnostic nulDiag{};
    SetDiagnostic(nulDiag, ErrorCode::InvalidArgument, ReloadPhase::Prepare, StringView(withNul, 5u), 1u, 2u, 3u,
                  StringView(withNul, 5u), 9u);
    if (!ViewEquals(nulDiag.error.message, "ab") || strcmp(nulDiag.file, "ab") != 0 ||
        nulDiag.error.message.Data() != nulDiag.detail) {
        return false;
    }

    char longBuf[400];
    memset(longBuf, 'z', sizeof(longBuf));
    ReloadDiagnostic truncDiag{};
    SetDiagnostic(truncDiag, ErrorCode::CompileFailed, ReloadPhase::Binding, StringView(longBuf, sizeof(longBuf)), 2u,
                  3u, 4u, StringView(longBuf, sizeof(longBuf)), 77u);
    if (truncDiag.detail[sizeof(truncDiag.detail) - 1u] != '\0' ||
        truncDiag.file[sizeof(truncDiag.file) - 1u] != '\0' ||
        truncDiag.error.message.Size() != sizeof(truncDiag.detail) - 1u ||
        strlen(truncDiag.file) != sizeof(truncDiag.file) - 1u ||
        truncDiag.error.message.Data() != truncDiag.detail) {
        return false;
    }

    ClearDiagnostic(truncDiag);
    return truncDiag.IsOk() && truncDiag.phase == ReloadPhase::None && truncDiag.file[0] == '\0' &&
           truncDiag.detail[0] == '\0';
}

class ProbeProgram final : public IReloadProgram {
public:
    explicit ProbeProgram(const StateSchema& schema) noexcept : m_schema(&schema) {}
    ProgramId Id() const noexcept override { return 100; }
    const StateSchema& Schema() const noexcept override { return *m_schema; }
    bool SupportsMethod(const MethodSignature& signature) const noexcept override {
        return signature.method == 1 && signature.argument == VariantType::Int64 &&
               signature.result == VariantType::Int64;
    }
    Result<void> Bind(ReloadDiagnostic& diagnostic) noexcept override {
        (void)diagnostic;
        return Result<void>::Success();
    }
    Result<int32_t> Invoke(StateInstance& state, const MethodSignature& signature, int32_t argument,
                           ReloadDiagnostic& diagnostic) noexcept override {
        if (!SupportsMethod(signature)) {
            return Result<int32_t>::Failure(
                Error{ErrorCode::IncompatibleContent, StringView("Probe"), StringView("method"), 0});
        }
        const Variant* current = state.Find(7);
        int64_t value = 0;
        if (current == nullptr || !current->TryGetInt64(value)) {
            return Result<int32_t>::Failure(
                Error{ErrorCode::InvalidState, StringView("Probe"), StringView("field"), 0});
        }
        value += static_cast<int64_t>(argument);
        auto set = state.Set(7, Variant::FromInt64(value), &diagnostic);
        if (!set) {
            return set.GetError();
        }
        return Result<int32_t>::Success(static_cast<int32_t>(value));
    }

private:
    const StateSchema* m_schema = nullptr;
};

} // namespace

int main() {
    HeapAllocator heap;
    if (!VerifyReloadDiagnosticCopyMoveZeroStl() || heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 10;
    }
    {
        const AllocatorContext allocator = heap.Context();
        ClassDB db(allocator);
        auto typeName = db.InternName(StringView("ProbeState"));
        auto fieldName = db.InternName(StringView("score"));
        if (!typeName || !fieldName) {
            return 1;
        }
        TypeInfo info;
        info.typeGuid = 501;
        info.name = typeName.Value();
        info.schemaVersion = 1;
        info.size = 16;
        info.alignment = 8;
        info.properties = Array<PropertyInfo>(db.Allocator());
        if (!info.properties.Reserve(1)) {
            return 2;
        }
        PropertyInfo property;
        property.stableFieldId = 7;
        property.name = fieldName.Value();
        property.variantType = VariantType::Int64;
        property.flags = PropertyFlags::Readable | PropertyFlags::Writable | PropertyFlags::Save |
                        PropertyFlags::Observe;
        property.defaultValue = Variant::FromInt64(0);
        if (!info.properties.TryPushBack(property) || !db.RegisterType(info).IsOk()) {
            return 3;
        }
        ReloadDiagnostic diagnostic{};
        auto schemaResult = BuildStateSchemaFromType(allocator, db, 501, &diagnostic);
        if (!schemaResult) {
            return 4;
        }
        StateSchema schema = std::move(schemaResult.Value());
        ReloadSession session(allocator);
        auto* rawProgram = new ProbeProgram(schema);
        Unique<IReloadProgram> program(rawProgram, [](IReloadProgram* pointer, void*) noexcept { delete pointer; },
                                       nullptr);
        if (!program || !session.RegisterProgram(std::move(program), &diagnostic).IsOk()) {
            return 5;
        }
        auto instanceResult = session.CreateInstance(100, &diagnostic);
        if (!instanceResult) {
            return 6;
        }
        auto called = session.Call(instanceResult.Value(), MethodSignature{1, VariantType::Int64, VariantType::Int64},
                                   2, &diagnostic);
        if (!called || called.Value() != 2) {
            return 7;
        }
        if (session.ActiveProgramCount() != 1 || session.ActiveCallbackCount() != 0) {
            return 8;
        }
    }
    if (heap.ActiveCount() != 0 || heap.ActiveBytes() != 0) {
        return 9;
    }
    puts("NOVA_RELOAD_PURITY ok");
    return 0;
}
