#include "runner.hpp"
#include <stdio.h>

int main() {
    const uint32_t input[] = {0, 1, 0, 25, 10};
    nova::headless::Record logs[5]{};
    for (unsigned round = 0; round < 3; ++round) {
        const nova::Result<void> result = nova::headless::Replay({input, 5}, {logs, 5});
        if (!result) {
            return 1;
        }
        for (const nova::headless::Record& row : logs) {
            printf("round=%u tick=%llu input=%u state=%u\n", round, static_cast<unsigned long long>(row.tick),
                   row.input, row.state);
        }
    }
    return 0;
}
