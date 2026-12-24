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
    if (Counted::live != 0 || FragileElement::live != 0) {
        printf("FAIL <suite>: live test object leak detected (Counted::live=%d FragileElement::live=%d)\n",
               Counted::live, FragileElement::live);
        context.ReportInvariantFailure("live test object leak detected");
    }
    const bool passed = context.Finalize();
    printf("NOVA_FOUNDATION_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (passed) {
        printf("NOVA_FOUNDATION_TESTS PASS\n");
        fflush(stdout);
        fflush(stderr);
        return 0;
    }
    printf("NOVA_FOUNDATION_TESTS FAIL\n");
    fflush(stdout);
    fflush(stderr);
    return 1;
}
