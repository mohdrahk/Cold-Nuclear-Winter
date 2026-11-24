// Call trace for the smoke run.
//
// Each traced address gets a trampoline of its own (a template instance per
// slot, since a function table entry is a plain function pointer) that logs
// the call with $ra and the argument registers, calls the original entry
// and logs $v0. The first calls of each point are logged, later ones only
// counted. Syscall wrappers also log their syscall number, read from the
// wrapper's own "li $v1, N; syscall".

#include "trace.h"

#include "ps2_runtime.h"

#include <array>
#include <atomic>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <regex>
#include <sstream>
#include <utility>

namespace cw::host
{
    namespace
    {
        constexpr size_t kSlots = 256;

        struct Slot
        {
            TracePoint point;
            PS2Runtime::RecompiledFunction original = nullptr;
            std::atomic<uint64_t> calls{0};
            uint64_t firstSeq = 0;
            int syscall = -2; // -2 not looked up yet, -1 none
        };

        std::array<Slot, kSlots> g_slots;
        unsigned g_logPerPoint = 8;
        std::atomic<uint64_t> g_seq{0};
        std::mutex g_mutex; // first-hit order and output

        std::vector<size_t> g_order;

        std::string guestString(const uint8_t *rdram, uint32_t address)
        {
            std::string s;
            for (int i = 0; i < 96; ++i)
            {
                const uint8_t *p = getConstMemPtr(rdram, address + static_cast<uint32_t>(i));
                if (!p || *p == 0)
                    break;
                s.push_back(*p >= 0x20 && *p < 0x7f ? static_cast<char>(*p) : '?');
            }
            return s;
        }

        int syscallNumber(const uint8_t *rdram, uint32_t address)
        {
            for (uint32_t i = 0; i < 4; ++i)
            {
                const uint8_t *p = getConstMemPtr(rdram, address + 4 * i);
                if (!p)
                    return -1;
                const uint32_t word = p[0] | (p[1] << 8) | (p[2] << 16) | (uint32_t(p[3]) << 24);
                if (word == 0x0000000cu && i > 0)
                {
                    const uint8_t *q = getConstMemPtr(rdram, address + 4 * (i - 1));
                    const uint32_t li = q[0] | (q[1] << 8) | (q[2] << 16) | (uint32_t(q[3]) << 24);
                    if ((li & 0xffff0000u) == 0x24030000u) // addiu $v1, $zero, imm
                        return static_cast<int16_t>(li & 0xffffu);
                    return -1;
                }
            }
            return -1;
        }

        // Arguments that are strings for the calls worth reading.
        bool hasPathArgument(const std::string &name)
        {
            return name == "sceOpen" || name == "sceSifLoadModule" || name == "sceSifRebootIop";
        }

        template <size_t I>
        void trampoline(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            Slot &slot = g_slots[I];
            const uint64_t n = slot.calls.fetch_add(1, std::memory_order_relaxed);
            const uint64_t seq = g_seq.fetch_add(1, std::memory_order_relaxed);
            const bool log = n < g_logPerPoint;
            const uint32_t ra = getRegU32(ctx, 31);
            if (n == 0 || log)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                if (n == 0)
                {
                    slot.firstSeq = seq;
                    g_order.push_back(I);
                    if (slot.point.kind == "syscall")
                        slot.syscall = syscallNumber(rdram, slot.point.address);
                }
                std::fprintf(stderr, "[trace] #%llu %s %s@0x%08x ra=0x%08x a0=0x%08x a1=0x%08x a2=0x%08x a3=0x%08x",
                             static_cast<unsigned long long>(seq), slot.point.kind.c_str(), slot.point.name.c_str(),
                             slot.point.address, ra, getRegU32(ctx, 4), getRegU32(ctx, 5), getRegU32(ctx, 6),
                             getRegU32(ctx, 7));
                if (slot.syscall >= 0)
                    std::fprintf(stderr, " syscall=0x%x", slot.syscall);
                if (hasPathArgument(slot.point.name))
                    std::fprintf(stderr, " \"%s\"", guestString(rdram, getRegU32(ctx, 4)).c_str());
                std::fprintf(stderr, "\n");
            }
            slot.original(rdram, ctx, runtime);
            if (log)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[trace]   %s -> v0=0x%08x\n", slot.point.name.c_str(), getRegU32(ctx, 2));
            }
        }

        template <size_t... I>
        constexpr std::array<PS2Runtime::RecompiledFunction, sizeof...(I)> makeTrampolines(std::index_sequence<I...>)
        {
            return {&trampoline<I>...};
        }

        constexpr auto kTrampolines = makeTrampolines(std::make_index_sequence<kSlots>{});
    }

    std::vector<TracePoint> loadTracePoints(const std::filesystem::path &config, const std::filesystem::path &functionMap)
    {
        std::vector<TracePoint> points;
        std::ifstream toml(config);
        const std::regex binding("^\\s*\"([A-Za-z_][A-Za-z0-9_]*)@0x([0-9a-fA-F]+)\"");
        std::string line, section;
        while (std::getline(toml, line))
        {
            if (line.rfind("stubs = [", 0) == 0)
                section = "handler";
            else if (line.rfind("extern_stubs = [", 0) == 0)
                section = "cw";
            else if (line.rfind("]", 0) == 0)
                section.clear();
            std::smatch m;
            if (!section.empty() && std::regex_search(line, m, binding))
                points.push_back({static_cast<uint32_t>(std::stoul(m[2], nullptr, 16)), m[1], section});
        }

        // name,start,end,size,component,source,...
        std::ifstream csv(functionMap);
        std::getline(csv, line);
        while (std::getline(csv, line))
        {
            std::stringstream ss(line);
            std::string name, start, end, size, component, source;
            std::getline(ss, name, ',');
            std::getline(ss, start, ',');
            std::getline(ss, end, ',');
            std::getline(ss, size, ',');
            std::getline(ss, component, ',');
            std::getline(ss, source, ',');
            if (source == "syscall")
                points.push_back({static_cast<uint32_t>(std::stoul(start, nullptr, 16)), name, "syscall"});
        }
        return points;
    }

    size_t installTrace(PS2Runtime &runtime, const std::vector<TracePoint> &points, unsigned logPerPoint)
    {
        g_logPerPoint = logPerPoint;
        size_t used = 0;
        for (const TracePoint &p : points)
        {
            if (used == kSlots)
            {
                std::fprintf(stderr, "[trace] more than %zu points; the rest are not traced\n", kSlots);
                break;
            }
            PS2Runtime::RecompiledFunction original = runtime.lookupFunction(p.address);
            if (!original)
            {
                std::fprintf(stderr, "[trace] no function at 0x%08x (%s)\n", p.address, p.name.c_str());
                continue;
            }
            g_slots[used].point = p;
            g_slots[used].original = original;
            runtime.replaceFunction(p.address, kTrampolines[used]);
            ++used;
        }
        return used;
    }

    void writeTraceSummary(std::FILE *out)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fprintf(out, "[trace] summary: %zu points hit, in order of first hit\n", g_order.size());
        std::fprintf(out, "[trace] %6s %-8s %-28s %-10s %8s %s\n", "first", "kind", "name", "address", "calls", "syscall");
        for (size_t i : g_order)
        {
            const Slot &s = g_slots[i];
            char sc[16] = "";
            if (s.syscall >= 0)
                std::snprintf(sc, sizeof sc, "0x%x", s.syscall);
            std::fprintf(out, "[trace] %6llu %-8s %-28s 0x%08x %8llu %s\n", static_cast<unsigned long long>(s.firstSeq),
                         s.point.kind.c_str(), s.point.name.c_str(), s.point.address,
                         static_cast<unsigned long long>(s.calls.load()), sc);
        }
        std::fflush(out);
    }
}
