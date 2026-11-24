// Call trace of the runtime handlers and syscall wrappers the game reaches.
// See trace.cpp.

#pragma once

#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <string>
#include <vector>

class PS2Runtime;

namespace cw::host
{
    struct TracePoint
    {
        uint32_t address = 0;
        std::string name;
        std::string kind; // "handler", "cw" (our extern stub) or "syscall"
    };

    // The handler bindings ("stubs" and "extern_stubs" in
    // config/coldwinter.toml) and the libkernl syscall wrappers (source
    // "syscall" in config/coldwinter_functions.csv).
    [[nodiscard]] std::vector<TracePoint> loadTracePoints(const std::filesystem::path &config,
                                                          const std::filesystem::path &functionMap);

    // Wraps each point's function table entry with a logging trampoline.
    // Returns how many points were wrapped.
    size_t installTrace(PS2Runtime &runtime, const std::vector<TracePoint> &points, unsigned logPerPoint);

    // The points hit so far, in order of first hit, with call counts.
    void writeTraceSummary(std::FILE *out);
}
