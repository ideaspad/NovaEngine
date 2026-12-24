#include <stdio.h>
#include <string.h>

#include "test_harness.hpp"

namespace nova::test {

void RunRegistryTests(TestContext& context);
void RunValueTests(TestContext& context);
void RunCallTests(TestContext& context);
void RunSchemaTests(TestContext& context);
void RunSchemaEvolutionTests(TestContext& context);
int EmitSampleSchemaToStdout();

} // namespace nova::test

int main(int argc, char** argv) {
    using namespace nova;
    using namespace nova::test;
    if (argc >= 2 && argv != nullptr && argv[1] != nullptr && strcmp(argv[1], "--emit-schema") == 0) {
        const int emitExit = EmitSampleSchemaToStdout();
        fflush(stdout);
        fflush(stderr);
        return emitExit;
    }
    TestContext context;
    printf("NOVA_REFLECTION_TESTS start\n");
    printf("VARIANT_LAYOUT size=%llu align=%llu\n", static_cast<unsigned long long>(sizeof(Variant)),
           static_cast<unsigned long long>(alignof(Variant)));
    NOVA_CHECK(context, sizeof(Variant) == 32);
    NOVA_CHECK(context, alignof(Variant) == 8);
    NOVA_CHECK(context, sizeof(ReflectionEntityHandle) == 8);
    NOVA_CHECK(context, sizeof(ReflectionEntityRef) == 16);
    NOVA_CHECK(context, sizeof(CallableRef) == 24);
    RunRegistryTests(context);
    RunValueTests(context);
    RunCallTests(context);
    RunSchemaTests(context);
    RunSchemaEvolutionTests(context);
    const bool passed = context.Finalize();
    printf("NOVA_REFLECTION_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (passed) {
        printf("NOVA_REFLECTION_TESTS PASS\n");
        fflush(stdout);
        fflush(stderr);
        return 0;
    }
    printf("NOVA_REFLECTION_TESTS FAIL\n");
    fflush(stdout);
    fflush(stderr);
    return 1;
}
