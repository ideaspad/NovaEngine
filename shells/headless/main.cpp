#include "runner.hpp"
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

namespace {
constexpr int kMaxCliArgs = 64;
constexpr size_t kMaxCliArgBytes = 512u;
constexpr size_t kReportBufferBytes = 512u;

[[nodiscard]] bool BoundedArgLen(const char* arg, size_t maxBytes, size_t& outLen) noexcept {
    outLen = 0u;
    if (arg == nullptr) {
        return false;
    }
    for (size_t i = 0u; i <= maxBytes; ++i) {
        if (arg[i] == '\0') {
            outLen = i;
            return true;
        }
    }
    return false;
}

void CopyDiagBounded(char* dst, size_t cap, nova::StringView src) noexcept {
    if (dst == nullptr || cap == 0u) {
        return;
    }
    if (src.Data() == nullptr || src.Size() == 0u) {
        dst[0] = '\0';
        return;
    }
    const size_t n = src.Size() < (cap - 1u) ? src.Size() : (cap - 1u);
    memcpy(dst, src.Data(), n);
    dst[n] = '\0';
}

void EmitReport(const nova::headless::RunReport& report, FILE* stream) noexcept {
    char line[kReportBufferBytes]{};
    (void)nova::headless::FormatRunReport(report, line, sizeof(line));
    fprintf(stream, "%s\n", line);
}

int FailCli(nova::headless::ExitCode exitCode, nova::ErrorCode errorCode, nova::StringView message) noexcept {
    nova::headless::RunReport report{};
    report.exitCode = exitCode;
    report.errorCode = errorCode;
    CopyDiagBounded(report.diagnostic, sizeof(report.diagnostic), message);
    EmitReport(report, stderr);
    return static_cast<int>(exitCode);
}

int RunDefaultReplay() noexcept {
    const uint32_t input[] = {0u, 1u, 0u, 25u, 10u};
    nova::headless::Record logs[5]{};
    for (unsigned round = 0u; round < 3u; ++round) {
        const nova::Result<void> result = nova::headless::Replay({input, 5u}, {logs, 5u});
        if (!result) {
            return FailCli(nova::headless::MapErrorToExitCode(result.Code()), result.Code(),
                           result.GetError().message);
        }
        for (const nova::headless::Record& row : logs) {
            printf("round=%u tick=%llu input=%u state=%u\n", round, static_cast<unsigned long long>(row.tick),
                   row.input, row.state);
        }
    }
    return static_cast<int>(nova::headless::ExitCode::Ok);
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 0 || (argc > 0 && (argv == nullptr || argv[0] == nullptr))) {
        return FailCli(nova::headless::ExitCode::InvalidArguments, nova::ErrorCode::InvalidArgument, "invalid argv");
    }
    if (argc <= 1) {
        return RunDefaultReplay();
    }
    if (argc > kMaxCliArgs) {
        return FailCli(nova::headless::ExitCode::InvalidArguments, nova::ErrorCode::InvalidArgument,
                       "too many arguments");
    }
    for (int i = 1; i < argc; ++i) {
        size_t argLen = 0u;
        if (!BoundedArgLen(argv[i], kMaxCliArgBytes, argLen)) {
            return FailCli(nova::headless::ExitCode::InvalidArguments, nova::ErrorCode::InvalidArgument,
                           "argument null or exceeds limit");
        }
    }

    nova::headless::RunConfig config{};
    {
        nova::HeapAllocator heap;
        const nova::Result<nova::headless::RunConfig> parsed =
            nova::headless::ParseCliArgs(argc, argv, heap.Context());
        if (heap.ActiveCount() != 0u || heap.ActiveBytes() != 0u) {
            return FailCli(nova::headless::ExitCode::InternalError, nova::ErrorCode::InternalError,
                           "cli allocator leak");
        }
        if (!parsed) {
            return FailCli(nova::headless::ExitCode::InvalidArguments, parsed.Code(), parsed.GetError().message);
        }
        config = parsed.Value();
    }

    const nova::headless::RunReport report = nova::headless::ExecuteConfiguredRun(config);
    EmitReport(report, report.exitCode == nova::headless::ExitCode::Ok ? stdout : stderr);
    return static_cast<int>(report.exitCode);
}
