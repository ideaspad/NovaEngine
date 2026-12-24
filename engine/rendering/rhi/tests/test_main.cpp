#include <stdio.h>

#include "test_harness.hpp"

namespace nova::rhi::test {

void RunDeviceTests(TestContext& context);
void RunResourceTests(TestContext& context);
void RunBindingTests(TestContext& context);
void RunCommandTests(TestContext& context);
void RunSyncTests(TestContext& context);
void RunNullTests(TestContext& context);

} // namespace nova::rhi::test

int main() {
    using namespace nova::rhi;
    using namespace nova::rhi::test;
    TestContext context;
    printf("NOVA_RHI_TESTS start\n");
    printf("RHI_ABI handle_bytes=%llu variant_reference_size=%llu\n",
           static_cast<unsigned long long>(sizeof(BufferHandle)),
           static_cast<unsigned long long>(sizeof(SubmissionToken)));
    RunDeviceTests(context);
    RunResourceTests(context);
    RunBindingTests(context);
    RunCommandTests(context);
    RunSyncTests(context);
    RunNullTests(context);
    const bool passed = context.Finalize();
    printf("NOVA_RHI_TESTS summary cases=%llu checks=%llu failures=%llu failed_cases=%llu\n",
           static_cast<unsigned long long>(context.cases),
           static_cast<unsigned long long>(context.checks),
           static_cast<unsigned long long>(context.failures),
           static_cast<unsigned long long>(context.failedCases));
    if (passed) {
        printf("NOVA_RHI_TESTS PASS\n");
        fflush(stdout);
        fflush(stderr);
        return 0;
    }
    printf("NOVA_RHI_TESTS FAIL\n");
    fflush(stdout);
    fflush(stderr);
    return 1;
}
