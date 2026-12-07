#pragma once
// Shell-free child process execution with timeout (audit MED-06 / CRIT-07).
#include <string>
#include <vector>

namespace atlas::core {

struct ProcessResult {
    bool started{false};
    bool timedOut{false};
    int exitCode{-1};
    std::string output; // merged stdout+stderr
};

/// Runs `exe` with `args` directly (no shell, no quoting issues). Kills the child after `timeoutMs`.
ProcessResult runProcess(const std::string& exe, const std::vector<std::string>& args, unsigned timeoutMs);

} // namespace atlas::core
