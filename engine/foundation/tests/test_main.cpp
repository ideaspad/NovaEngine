#include <stdio.h>

#include "test_harness.hpp"
#include "../foundation.hpp"

namespace nova::test {

void RunMemoryTests(TestContext& context);
void RunAccountingTests(TestContext& context);
void RunSequenceTests(TestContext& context);
void RunHashTests(TestContext& context);
void RunTextTests(TestContext& context);
void RunMathTests(TestContext& context);
void RunMigrationTests(TestContext& context);

} // namespace nova::test

int main() {
    using namespace nova;
    using namespace nova::test;
    TestContext context;
    printf("NOVA_FOUNDATION_TESTS start\n");
    const char* versionTag = FoundationVersionTag();
    NOVA_CHECK(context, versionTag != nullptr);
    NOVA_CHECK(context, versionTag != nullptr && strcmp(versionTag, "nova-foundation-0.1") == 0);
    RunMemoryTests(context);
    RunAccountingTests(context);
    RunSequenceTests(context);
    RunHashTests(context);
    RunTextTests(context);
    RunMathTests(context);
    RunMigrationTests(context);
    printf("NOVA_FOUNDATION_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (context.failures == 0) {
        printf("NOVA_FOUNDATION_TESTS PASS\n");
        return 0;
    }
    printf("NOVA_FOUNDATION_TESTS FAIL\n");
    return 1;
}
