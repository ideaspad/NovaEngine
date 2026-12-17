#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "data03_schema_def.hpp"

namespace {

using namespace nova;
using namespace nova::data03;

int EmitSchema() noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    {
        ClassDB db(alloc);
        const Result<TypeID> reg = RegisterData03Schema(db, alloc);
        if (reg.IsErr()) {
            fprintf(stderr, "schema register failed: %.*s\n",
                    static_cast<int>(reg.GetError().message.Size()),
                    reg.GetError().message.Data() ? reg.GetError().message.Data() : "");
            return 1;
        }
        const Result<String> json = db.ExportApiSchemaJson();
        if (json.IsErr()) {
            fprintf(stderr, "schema export failed: %.*s\n",
                    static_cast<int>(json.GetError().message.Size()),
                    json.GetError().message.Data() ? json.GetError().message.Data() : "");
            return 1;
        }
        const StringView sv = json.Value().View();
        fwrite(sv.Data(), 1u, sv.Size(), stdout);
        if (sv.Size() == 0u || sv.Data()[sv.Size() - 1u] != '\n') {
            fputc('\n', stdout);
        }
    }
    if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
        fprintf(stderr, "schema tool leak: active=%llu bytes=%llu\n",
                static_cast<unsigned long long>(heap.ActiveCount()),
                static_cast<unsigned long long>(heap.ActiveBytes()));
        return 3;
    }
    return 0;
}

int RunSelfTest() noexcept {
    HeapAllocator heap{};
    const AllocatorContext alloc = MakeAllocatorContext(heap);
    uint32_t checks = 0u;
    uint32_t failures = 0u;
    auto check = [&](bool cond, const char* label) noexcept {
        ++checks;
        if (!cond) {
            ++failures;
            fprintf(stderr, "FAIL data03 schema_tool self-test: %s\n", label);
        }
    };

    {
        ClassDB db1(alloc);
        ClassDB db2(alloc);
        check(RegisterData03Schema(db1, alloc).IsOk(), "register db1");
        check(RegisterData03Schema(db2, alloc).IsOk(), "register db2");
        check(db2.CheckCompatibilityWith(db1).IsOk(), "identical compatibility");

        const Result<uint64_t> h1 = db1.ComputeSchemaHash();
        const Result<uint64_t> h2 = db2.ComputeSchemaHash();
        check(h1.IsOk() && h2.IsOk() && h1.Value() == h2.Value() && h1.Value() != 0u, "schema hash deterministic");

        const Result<String> j1 = db1.ExportApiSchemaJson();
        const Result<String> j2 = db2.ExportApiSchemaJson();
        check(j1.IsOk() && j2.IsOk() && j1.Value().View() == j2.Value().View(), "schema json deterministic");
    }

    check(heap.ActiveCount() == 0u && heap.ActiveBytes() == 0u, "zero leaks");
    printf("DATA03_SCHEMA_TOOL_SELFTEST checks=%u failures=%u leaks=%llu\n", checks, failures,
           static_cast<unsigned long long>(heap.ActiveCount()));
    return failures == 0u ? 0 : 1;
}

} // namespace

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--emit-schema") == 0) {
        return EmitSchema();
    }
    if (argc >= 2 && strcmp(argv[1], "--self-test") == 0) {
        return RunSelfTest();
    }
    fprintf(stderr, "Usage: nova_data03_schema_tool [--emit-schema | --self-test]\n");
    return 1;
}
