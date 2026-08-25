#pragma once

#include "adapters.h"

#include <chrono>
#include <string>

namespace vt {

struct ProcessResult {
    int exit_code = -1;
    std::string stdout_text;
    std::string stderr_text;
};

void set_process_cancellation_grace(std::chrono::milliseconds grace);

ProcessResult run_process(const CommandSpec& command,
                          const CancellationCheck& cancellation_requested = {});

}  // namespace vt
