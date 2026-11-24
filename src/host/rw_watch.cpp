// RenderWare world-plugin atomic-destructor watcher.
//
// Task 008: the game hangs with pc=0x0044fcf0 ra=0x0044fd4c inside
// _rpWorldObjAtomicDestructor (0x0044fcb0), the world plugin's atomic
// destructor. That loop walks atomic->llWorldSectorsInAtomic (the RpTie list,
// head at atomic+0x64) following each tie's lWorldSectorInAtomic.next
// (tie+0x0c), and only ends when the walk comes back to the head. It never
// does, so the next chain must have formed a cycle that does not include the
// head. See docs/rw_atomic_hang.md for the disassembly and the hypotheses.
//
// The diagnostic wraps the destructor and, read-only, walks the same list
// before the original runs: it logs the atomic and the caller ($ra), each
// node's address and every RpTie link field, and the walk's end condition.
// The first calls are logged in full; later calls only when the walk finds a
// cycle or cannot finish, plus a periodic count. Two more read-only hooks,
// RpAtomicDestroy and RpWorldRemoveAtomic, show whether the list was already
// broken before the destructor saw it. Every hook always calls the original.

#include "rw_watch.h"

#include "ps2_runtime.h"

#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>

namespace cw::host
{
    namespace
    {
        // ELF addresses in game/retail/SLUS_208.45 (RW SDK 3.5 byte match).
        constexpr uint32_t kAtomicDestructor = 0x0044fcb0u;   // _rpWorldObjAtomicDestructor
        constexpr uint32_t kRpWorldRemoveAtomic = 0x0044f238u;
        constexpr uint32_t kRpAtomicDestroy = 0x00444dd0u;
        // RpPTankAtomicDestroy: a two-instruction wrapper around
        // RpAtomicDestroy, so RpAtomicDestroy's ra only names the wrapper.
        constexpr uint32_t kPTankDestroy = 0x004596c0u;
        // newlib's allocator workers (malloc and memalign call these with
        // _impure_ptr): a NULL return means the game heap ran out.
        constexpr uint32_t kMallocR = 0x0052d360u;     // _malloc_r(reent, size)
        constexpr uint32_t kMemalignR = 0x0052e538u;   // _memalign_r(reent, align, size)
        // FUN_00103f08(size): the game's allocator front end. It calls the
        // first entry of the function table that the word at 0x007126c0
        // points to (RenderWare's or the game's own memory functions).
        constexpr uint32_t kGameAlloc = 0x00103f08u;
        // RwCameraClear(camera, colour, flags): rwCAMERACLEARIMAGE 1, Z 2,
        // STENCIL 4. Counted to see whether the front end clears its frame.
        constexpr uint32_t kRwCameraClear = 0x004139d0u;
        constexpr uint32_t kGameAllocTable = 0x007126c0u;

        // RpAtomic.llWorldSectorsInAtomic (RwLinkList) offset, RW 3.5/3.6.
        constexpr uint32_t kAtomicList = 0x64u;
        // RpTie offsets relative to the tie (link - 0x0c).
        constexpr uint32_t kTieInSectorNext = 0x00u;   // lAtomicInWorldSector.next
        constexpr uint32_t kTieInSectorPrev = 0x04u;   // lAtomicInWorldSector.prev
        constexpr uint32_t kTieApAtom = 0x08u;         // apAtom
        constexpr uint32_t kTieInAtomicNext = 0x0cu;   // lWorldSectorInAtomic.next
        constexpr uint32_t kTieInAtomicPrev = 0x10u;   // lWorldSectorInAtomic.prev
        constexpr uint32_t kTieWorldSector = 0x14u;    // worldSector

        constexpr unsigned kFullLogs = 20;      // first N calls of each hook logged in full
        constexpr unsigned kCountEvery = 1000;  // periodic count line
        constexpr unsigned kMaxSteps = 1u << 16;    // walk steps before giving up
        constexpr unsigned kMaxLoggedNodes = 256;   // nodes printed per dump

        std::mutex g_mutex;  // serializes stderr output only
        std::atomic<uint64_t> g_destructorCalls{0};
        std::atomic<uint64_t> g_removeCalls{0};
        std::atomic<uint64_t> g_destroyCalls{0};

        PS2Runtime::RecompiledFunction g_originalDestructor = nullptr;
        PS2Runtime::RecompiledFunction g_originalRemove = nullptr;
        PS2Runtime::RecompiledFunction g_originalDestroy = nullptr;
        PS2Runtime::RecompiledFunction g_originalPTankDestroy = nullptr;
        PS2Runtime::RecompiledFunction g_originalMallocR = nullptr;
        PS2Runtime::RecompiledFunction g_originalMemalignR = nullptr;
        std::atomic<uint64_t> g_allocFailures{0};

        bool readU32(const uint8_t *rdram, uint32_t address, uint32_t &out);

        void logAllocFailure(const char *what, uint32_t size, uint32_t ra)
        {
            // FUN_003c66f8 probes the largest free block by asking for 32 MB
            // and less until malloc succeeds; those NULLs are expected.
            // Their first success is what the probe found.
            if (size >= 0x00800000u)
                return;
            const uint64_t n = g_allocFailures.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n > 50)
                return;
            std::lock_guard<std::mutex> lock(g_mutex);
            std::fprintf(stderr, "[rw-watch] %s(0x%x) returned NULL #%llu ra=0x%08x\n",
                         what, size, static_cast<unsigned long long>(n), ra);
        }

        PS2Runtime::RecompiledFunction g_originalGameAlloc = nullptr;
        std::atomic<uint64_t> g_gameAllocCalls{0};

        void gameAllocHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t size = getRegU32(ctx, 4);
            const uint32_t ra = getRegU32(ctx, 31);
            const uint64_t n = g_gameAllocCalls.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n == 1)
            {
                uint32_t table = 0, fn = 0;
                readU32(rdram, kGameAllocTable, table);
                readU32(rdram, table, fn);
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] game allocator table 0x%08x, alloc function 0x%08x\n", table, fn);
            }
            g_originalGameAlloc(rdram, ctx, runtime);
            if (getRegU32(ctx, 2) == 0u)
                logAllocFailure("game alloc FUN_00103f08", size, ra);
        }

        PS2Runtime::RecompiledFunction g_originalCameraClear = nullptr;
        std::atomic<uint64_t> g_cameraClears{0};

        void cameraClearHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint64_t n = g_cameraClears.fetch_add(1, std::memory_order_relaxed) + 1;
            if (n <= 40 || n % 500 == 0)
            {
                const uint32_t camera = getRegU32(ctx, 4);
                const uint32_t colourPtr = getRegU32(ctx, 5);
                uint32_t colour = 0;
                readU32(rdram, colourPtr, colour);
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] RwCameraClear #%llu camera=0x%08x colour=0x%08x flags=%u ra=0x%08x\n",
                             static_cast<unsigned long long>(n), camera, colour, getRegU32(ctx, 6), getRegU32(ctx, 31));
            }
            g_originalCameraClear(rdram, ctx, runtime);
        }

        void mallocHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t size = getRegU32(ctx, 5);
            const uint32_t ra = getRegU32(ctx, 31);
            g_originalMallocR(rdram, ctx, runtime);
            if (getRegU32(ctx, 2) == 0u)
                logAllocFailure("_malloc_r", size, ra);
        }

        void memalignHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t size = getRegU32(ctx, 6);
            const uint32_t ra = getRegU32(ctx, 31);
            g_originalMemalignR(rdram, ctx, runtime);
            if (getRegU32(ctx, 2) == 0u)
                logAllocFailure("_memalign_r", size, ra);
        }
        std::atomic<uint64_t> g_ptankCalls{0};

        bool readU32(const uint8_t *rdram, uint32_t address, uint32_t &out)
        {
            const uint8_t *p = getConstMemPtr(rdram, address);
            if (!p)
                return false;
            std::memcpy(&out, p, sizeof out);
            return true;
        }

        enum class End
        {
            Empty,       // head.next == head, nothing to walk
            ReachedHead, // the chain reached the head without a cycle
            Cycle,       // a cycle that does not include the head
            Limit,       // kMaxSteps without reaching the head or a cycle
            Invalid,     // a link pointed outside guest RAM
        };

        const char *endName(End end)
        {
            switch (end)
            {
            case End::Empty: return "empty";
            case End::ReachedHead: return "reached head";
            case End::Cycle: return "CYCLE";
            case End::Limit: return "step limit";
            case End::Invalid: return "unreadable link";
            }
            return "?";
        }

        bool hop(const uint8_t *rdram, uint32_t node, uint32_t &next)
        {
            return readU32(rdram, node, next);
        }

        struct Detect
        {
            End end = End::Empty;
            uint32_t cycleStart = 0;  // first node of the cycle (End::Cycle)
            unsigned mu = 0;          // nodes before the cycle, from head.next
            unsigned lambda = 0;      // cycle length
        };

        // Floyd cycle detection over the atomic's sector-tie list, with a step
        // limit and a guard against links outside guest RAM.
        Detect detect(const uint8_t *rdram, uint32_t atomic)
        {
            const uint32_t head = atomic + kAtomicList;
            uint32_t headNext = 0;
            if (!readU32(rdram, head, headNext))
                return {End::Invalid, 0, 0, 0};
            if (headNext == head)
                return {End::Empty, 0, 0, 0};
            uint32_t slow = headNext, fast = headNext;
            unsigned steps = 0;
            while (true)
            {
                if (steps >= kMaxSteps)
                    return {End::Limit, 0, 0, 0};
                uint32_t sNext = 0, f1 = 0, f2 = 0;
                if (!hop(rdram, slow, sNext))
                    return {End::Invalid, 0, 0, 0};
                if (sNext == head)
                    return {End::ReachedHead, 0, 0, 0};
                if (!hop(rdram, fast, f1) || !hop(rdram, f1, f2))
                    return {End::Invalid, 0, 0, 0};
                if (f2 == head)
                    return {End::ReachedHead, 0, 0, 0};
                slow = sNext;
                fast = f2;
                ++steps;
                if (slow == fast)
                {
                    // slow == fast inside the cycle; find its start and length.
                    uint32_t x = headNext, y = slow;
                    unsigned mu = 0;
                    while (x != y)
                    {
                        if (!hop(rdram, x, x) || !hop(rdram, y, y))
                            return {End::Invalid, 0, 0, 0};
                        if (++mu >= kMaxSteps)
                            return {End::Limit, 0, 0, 0};
                    }
                    unsigned lambda = 1;
                    uint32_t z = x;
                    if (!hop(rdram, z, z))
                        return {End::Invalid, 0, 0, 0};
                    while (z != x)
                    {
                        if (!hop(rdram, z, z))
                            return {End::Invalid, 0, 0, 0};
                        if (++lambda >= kMaxSteps)
                            return {End::Limit, 0, 0, 0};
                    }
                    return {End::Cycle, x, mu, lambda};
                }
            }
        }

        void logNode(const uint8_t *rdram, uint32_t link, unsigned index, bool cycleStart)
        {
            const uint32_t tie = link - kTieInAtomicNext;
            uint32_t next = 0, prev = 0, apAtom = 0, worldSector = 0, inSectorNext = 0, inSectorPrev = 0;
            readU32(rdram, link, next);
            readU32(rdram, link + 4u, prev);
            readU32(rdram, tie + kTieApAtom, apAtom);
            readU32(rdram, tie + kTieWorldSector, worldSector);
            readU32(rdram, tie + kTieInSectorNext, inSectorNext);
            readU32(rdram, tie + kTieInSectorPrev, inSectorPrev);
            std::fprintf(stderr,
                         "[rw-watch]   #%u%s link=0x%08x tie=0x%08x next=0x%08x prev=0x%08x apAtom=0x%08x worldSector=0x%08x | sectorList next=0x%08x prev=0x%08x\n",
                         index, cycleStart ? " (cycle start)" : "", link, tie, next, prev, apAtom, worldSector,
                         inSectorNext, inSectorPrev);
        }

        // Log the list the destructor would walk, with the walk's end condition.
        void logWalk(const uint8_t *rdram, uint32_t atomic, const Detect &d)
        {
            const uint32_t head = atomic + kAtomicList;
            uint32_t headNext = 0, headPrev = 0;
            readU32(rdram, head, headNext);
            readU32(rdram, head + 4u, headPrev);
            std::fprintf(stderr, "[rw-watch]   list head=0x%08x (atomic+0x64) next=0x%08x prev=0x%08x end=%s\n",
                         head, headNext, headPrev, endName(d.end));

            if (d.end == End::Empty)
                return;

            // Whatever is reachable, up to the cap, for the non-cycle cases.
            if (d.end != End::Cycle)
            {
                uint32_t node = headNext;
                for (unsigned i = 0; i < kMaxLoggedNodes; ++i)
                {
                    logNode(rdram, node, i, false);
                    uint32_t next = 0;
                    if (!readU32(rdram, node, next) || next == head)
                        break;
                    node = next;
                }
                return;
            }

            // A cycle: the nodes before it, then one pass around it, marked.
            uint32_t node = headNext;
            unsigned logged = 0;
            for (unsigned i = 0; i < d.mu && logged < kMaxLoggedNodes; ++i, ++logged)
            {
                logNode(rdram, node, i, false);
                uint32_t next = 0;
                if (!readU32(rdram, node, next))
                    return;
                node = next;
            }
            for (unsigned i = 0; i < d.lambda && logged < kMaxLoggedNodes; ++i, ++logged)
            {
                logNode(rdram, node, d.mu + i, i == 0);
                uint32_t next = 0;
                if (!readU32(rdram, node, next))
                    return;
                node = next;
            }
            std::fprintf(stderr, "[rw-watch]   cycle: %u node(s) before it, length %u; the walk never reaches the head\n",
                         d.mu, d.lambda);
        }

        void destructorHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t atomic = getRegU32(ctx, 4);
            const uint32_t ra = getRegU32(ctx, 31);
            const uint64_t n = g_destructorCalls.fetch_add(1, std::memory_order_relaxed) + 1;
            // Inspect before the original runs: the list is exactly what the
            // game's loop is about to walk.
            const Detect d = detect(rdram, atomic);
            const bool interesting = d.end == End::Cycle || d.end == End::Limit || d.end == End::Invalid;
            if (n <= kFullLogs || interesting)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] _rpWorldObjAtomicDestructor #%llu atomic=0x%08x ra=0x%08x\n",
                             static_cast<unsigned long long>(n), atomic, ra);
                logWalk(rdram, atomic, d);
                std::fflush(stderr);
            }
            else if (n % kCountEvery == 0)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] destructor calls so far: %llu\n",
                             static_cast<unsigned long long>(n));
            }
            g_originalDestructor(rdram, ctx, runtime);
        }

        void removeHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t world = getRegU32(ctx, 4);
            const uint32_t atomic = getRegU32(ctx, 5);
            const uint32_t ra = getRegU32(ctx, 31);
            const uint64_t n = g_removeCalls.fetch_add(1, std::memory_order_relaxed) + 1;
            const Detect d = detect(rdram, atomic);
            const bool interesting = d.end == End::Cycle || d.end == End::Limit || d.end == End::Invalid;
            if (n <= kFullLogs || interesting)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] RpWorldRemoveAtomic #%llu world=0x%08x atomic=0x%08x ra=0x%08x list=%s\n",
                             static_cast<unsigned long long>(n), world, atomic, ra, endName(d.end));
                if (interesting)
                    logWalk(rdram, atomic, d);
                std::fflush(stderr);
            }
            else if (n % kCountEvery == 0)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] remove calls so far: %llu\n",
                             static_cast<unsigned long long>(n));
            }
            g_originalRemove(rdram, ctx, runtime);
        }

        void destroyHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t atomic = getRegU32(ctx, 4);
            const uint32_t ra = getRegU32(ctx, 31);
            const uint64_t n = g_destroyCalls.fetch_add(1, std::memory_order_relaxed) + 1;
            const Detect d = detect(rdram, atomic);
            const bool interesting = d.end == End::Cycle || d.end == End::Limit || d.end == End::Invalid;
            if (n <= kFullLogs || interesting)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] RpAtomicDestroy #%llu atomic=0x%08x ra=0x%08x list=%s\n",
                             static_cast<unsigned long long>(n), atomic, ra, endName(d.end));
                if (interesting)
                    logWalk(rdram, atomic, d);
                std::fflush(stderr);
            }
            else if (n % kCountEvery == 0)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr, "[rw-watch] destroy calls so far: %llu\n",
                             static_cast<unsigned long long>(n));
            }
            g_originalDestroy(rdram, ctx, runtime);
        }
        // Logs who destroys a PTank atomic that is not a pointer into RAM
        // (the 0xa5 heap fill means a field that was never set), with the
        // caller's saved registers and the words at s0 and s1. The owning
        // object is not always in s0: the DecalPTankHandler destroy helper
        // keeps the object in s1 (s0 is the array index in bytes), while the
        // single-atomic RWS effect destructors keep it in s0.
        void ptankDestroyHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t atomic = getRegU32(ctx, 4);
            const uint64_t n = g_ptankCalls.fetch_add(1, std::memory_order_relaxed) + 1;
            const bool bad = atomic < 0x00100000u || atomic >= 0x02000000u;
            if (n <= kFullLogs || bad)
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                std::fprintf(stderr,
                             "[rw-watch] RpPTankAtomicDestroy #%llu atomic=0x%08x%s ra=0x%08x s0=0x%08x s1=0x%08x s2=0x%08x s3=0x%08x\n",
                             static_cast<unsigned long long>(n), atomic, bad ? " (BAD)" : "", getRegU32(ctx, 31),
                             getRegU32(ctx, 16), getRegU32(ctx, 17), getRegU32(ctx, 18), getRegU32(ctx, 19));
                if (bad)
                {
                    const uint32_t regs[2] = {getRegU32(ctx, 16), getRegU32(ctx, 17)};
                    for (unsigned r = 0; r < 2; ++r)
                    {
                        const uint32_t base = regs[r];
                        for (uint32_t off = 0; off < 0x80u; off += 0x10u)
                        {
                            uint32_t w[4] = {};
                            for (int i = 0; i < 4; ++i)
                                readU32(rdram, base + off + 4u * i, w[i]);
                            std::fprintf(stderr, "[rw-watch]   s%u+0x%02x: %08x %08x %08x %08x\n",
                                         r, off, w[0], w[1], w[2], w[3]);
                        }
                    }
                }
                std::fflush(stderr);
            }
            g_originalPTankDestroy(rdram, ctx, runtime);
        }
    }

    void installRwWatch(PS2Runtime &runtime)
    {
        g_originalDestructor = runtime.lookupFunction(kAtomicDestructor);
        g_originalRemove = runtime.lookupFunction(kRpWorldRemoveAtomic);
        g_originalDestroy = runtime.lookupFunction(kRpAtomicDestroy);
        g_originalPTankDestroy = runtime.lookupFunction(kPTankDestroy);
        g_originalCameraClear = runtime.lookupFunction(kRwCameraClear);
        if (g_originalCameraClear)
            runtime.replaceFunction(kRwCameraClear, cameraClearHook);
        g_originalGameAlloc = runtime.lookupFunction(kGameAlloc);
        if (g_originalGameAlloc)
            runtime.replaceFunction(kGameAlloc, gameAllocHook);
        g_originalMallocR = runtime.lookupFunction(kMallocR);
        if (g_originalMallocR)
            runtime.replaceFunction(kMallocR, mallocHook);
        g_originalMemalignR = runtime.lookupFunction(kMemalignR);
        if (g_originalMemalignR)
            runtime.replaceFunction(kMemalignR, memalignHook);
        if (g_originalPTankDestroy)
            runtime.replaceFunction(kPTankDestroy, ptankDestroyHook);
        if (g_originalDestructor)
            runtime.replaceFunction(kAtomicDestructor, destructorHook);
        else
            std::fprintf(stderr, "[rw-watch] no function at 0x%08x (_rpWorldObjAtomicDestructor)\n", kAtomicDestructor);
        if (g_originalRemove)
            runtime.replaceFunction(kRpWorldRemoveAtomic, removeHook);
        else
            std::fprintf(stderr, "[rw-watch] no function at 0x%08x (RpWorldRemoveAtomic)\n", kRpWorldRemoveAtomic);
        if (g_originalDestroy)
            runtime.replaceFunction(kRpAtomicDestroy, destroyHook);
        else
            std::fprintf(stderr, "[rw-watch] no function at 0x%08x (RpAtomicDestroy)\n", kRpAtomicDestroy);
        std::fprintf(stderr, "[rw-watch] watching _rpWorldObjAtomicDestructor, RpWorldRemoveAtomic, RpAtomicDestroy\n");
    }

    void writeRwWatchSummary(std::FILE *out)
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        std::fprintf(out, "[rw-watch] calls: destructor %llu, remove %llu, destroy %llu\n",
                     static_cast<unsigned long long>(g_destructorCalls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_removeCalls.load(std::memory_order_relaxed)),
                     static_cast<unsigned long long>(g_destroyCalls.load(std::memory_order_relaxed)));
        std::fflush(out);
    }
}
