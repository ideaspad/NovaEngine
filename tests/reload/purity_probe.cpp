#include "reload.hpp"
#include "reflection.hpp"

#include <stdio.h>

using namespace nova;
using namespace nova::reload;

namespace {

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
