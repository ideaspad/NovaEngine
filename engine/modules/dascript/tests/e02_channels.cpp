#include <reflection.hpp>
#include <stdio.h>
#include <string.h>

bool MeasureE02(int32_t, const char*, int32_t (*)(int32_t, int32_t, bool) noexcept, bool (*)(int32_t) noexcept) noexcept;

namespace {
using namespace nova;
struct Row {
    ReflectionEntityRef owner;
    int64_t angle;
    int32_t dirty;
};
Span<Row> g_pool;
const ClassDB* g_db = nullptr;
const MethodInfo* g_method = nullptr;
enum class Channel { Direct, Ptr, Variant };
Channel g_channel{};

int64_t Rotate(void* instance, int64_t delta) {
    auto& row = *static_cast<Row*>(instance);
    ++row.dirty;
    row.angle += delta;
    return row.angle;
}
void PtrThunk(void* instance, const void* const* args, void* out) {
    *static_cast<int64_t*>(out) = Rotate(instance, *static_cast<const int64_t*>(args[0]));
}
Result<Variant> VariantThunk(void* instance, Span<const Variant> args) {
    int64_t delta = 0;
    if (args.Size() != 1 || !args[0].TryGetInt64(delta)) {
        return Error{ErrorCode::InvalidArgument, "E02", "delta"};
    }
    return Variant::FromInt64(Rotate(instance, delta));
}
ReflectionEntityRef Owner(int32_t index) {
    return {0x10001, {static_cast<uint32_t>(index + 1), 1}};
}
int32_t Update(int32_t index, int32_t delta, bool) noexcept {
    Row* row = g_pool.TryAccess(static_cast<size_t>(index));
    if (!row) {
        return -1;
    }
    const CallTarget target{row, row->owner};
    const int64_t input = delta;
    if (g_channel == Channel::Direct) {
        auto result = CallDirect(target, Owner(index), Rotate, input);
        return result ? static_cast<int32_t>(result.Value()) : -1;
    }
    if (!ValidateCallTarget(target, Owner(index))) {
        return -1;
    }
    int64_t output = 0;
    if (g_channel == Channel::Ptr) {
        const PtrArgSlot slot{&input, sizeof(input), alignof(int64_t), VariantType::Int64};
        const PtrReturnSlot out{&output, sizeof(output), alignof(int64_t)};
        if (!InvokePtrCall(*g_method, row, {&slot, 1}, out)) {
            return -1;
        }
    } else {
        const Variant boxed = Variant::FromInt64(input);
        Variant out;
        if (!InvokeVariantCall(*g_db, *g_method, row, {&boxed, 1}, out) || !out.TryGetInt64(output)) {
            return -1;
        }
    }
    return static_cast<int32_t>(output);
}
bool Verify(int32_t count) noexcept {
    for (size_t i = 0; i < g_pool.Size(); ++i) {
        if (g_pool[i].dirty != count || g_pool[i].angle != static_cast<int64_t>(i) + 3 * count) {
            return false;
        }
    }
    return true;
}
} // namespace

int main(int argc, char** argv) {
    if (argc != 3) {
        return 1;
    }
    const int32_t n = !strcmp(argv[1], "1000") ? 1000 : 10000;
    g_channel = !strcmp(argv[2], "direct") ? Channel::Direct :
                !strcmp(argv[2], "ptr") ? Channel::Ptr : Channel::Variant;
    HeapAllocator heap;
    ClassDB db(heap.Context());
    MethodInfo method;
    method.id = 1;
    method.returnType = VariantType::Int64;
    method.ptrCall = PtrThunk;
    method.variantCall = VariantThunk;
    method.parameters = Array<ParameterInfo>(heap.Context());
    ParameterInfo parameter;
    parameter.variantType = VariantType::Int64;
    Array<Row> pool(heap.Context());
    if (!method.parameters.Reserve(1) || !method.parameters.TryPushBack(parameter) || !pool.Reserve(n)) {
        return 1;
    }
    for (int32_t i = 0; i < n; ++i) {
        if (!pool.TryPushBack({Owner(i), i, 0})) {
            return 1;
        }
    }
    g_db = &db;
    g_method = &method;
    g_pool = pool.AsSpan();
    const bool ok = MeasureE02(n, argv[2], Update, Verify);
    g_pool = {};
    g_method = nullptr;
    g_db = nullptr;
    return ok ? 0 : 1;
}
