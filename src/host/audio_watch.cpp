// Spoken dialogue is silent and no _S.RWS is ever opened (docs/RUNTIME.md, "Open"). FUN_0039b818 builds
// the stream's path and passes it to FUN_003e7310, which fills the descriptor RWA gets; FUN_0039b9e8
// polls the stream's state through FUN_003e7430. These hooks log each step, so a run shows which one
// is never reached or where the state stops changing. Every hook runs the original function.

#include "audio_watch.h"

#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <map>
#include <mutex>
#include <string>

namespace cw::host
{
    namespace
    {
        constexpr uint32_t kBuildStreamPath = 0x0039b818u; // FUN_0039b818(stream, params)
        constexpr uint32_t kStreamRequest = 0x0039b960u;   // FUN_0039b960(stream, stop, params)
        constexpr uint32_t kStreamPoll = 0x0039b9e8u;      // FUN_0039b9e8(stream)
        constexpr uint32_t kSetDescriptor = 0x003e7310u;   // FUN_003e7310(voice, descriptor)
        constexpr uint32_t kVoiceStart = 0x003e6e28u;      // FUN_003e6e28(voice, params)
        constexpr uint32_t kVoiceState = 0x003e7430u;      // FUN_003e7430(voice) -> state
        constexpr uint32_t kVoiceCommand = 0x003e7410u;    // FUN_003e7410(voice, command)

        constexpr unsigned kMaxLines = 4000;
        constexpr uint32_t kRamMask = 0x01ffffffu;

        std::mutex g_mutex;
        unsigned g_lines = 0;
        std::map<uint32_t, uint32_t> g_lastState; // voice -> last state seen

        PS2Runtime::RecompiledFunction g_buildPath, g_request, g_poll, g_descriptor, g_start, g_state, g_command;

        uint32_t word(const uint8_t *rdram, uint32_t address)
        {
            if (address < 0x1000u || (address & 3u))
                return 0;
            uint32_t v;
            std::memcpy(&v, rdram + (address & kRamMask), 4);
            return v;
        }

        std::string text(const uint8_t *rdram, uint32_t address)
        {
            std::string s;
            if (address < 0x1000u)
                return s;
            for (uint32_t i = 0; i < 160; ++i)
            {
                const char c = static_cast<char>(rdram[(address + i) & kRamMask]);
                if (!c)
                    break;
                s.push_back(c);
            }
            return s;
        }

        double elapsed()
        {
            static const auto start = std::chrono::steady_clock::now();
            return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        }

#define WATCH_LOG(...)                                 \
    do                                                 \
    {                                                  \
        std::lock_guard<std::mutex> lock(g_mutex);     \
        if (g_lines < kMaxLines)                       \
        {                                              \
            ++g_lines;                                 \
            std::fprintf(stderr, "[audio-watch %7.2fs] ", elapsed()); \
            std::fprintf(stderr, __VA_ARGS__);         \
            std::fflush(stderr);                       \
        }                                              \
    } while (0)

        void buildPathHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t stream = getRegU32(ctx, 4), params = getRegU32(ctx, 5), ra = getRegU32(ctx, 31);
            WATCH_LOG("build path stream=0x%08x voice=0x%08x params=0x%08x name=0x%08x ra=0x%08x\n", stream,
                      word(rdram, stream + 4), params, word(rdram, params), ra);
            g_buildPath(rdram, ctx, runtime);
            const std::string built = text(rdram, stream + 0x19);
            WATCH_LOG("  path now '%s'\n", built.c_str());
        }

        void requestHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t params = getRegU32(ctx, 6);
            WATCH_LOG("request stream=0x%08x stop=%u params=0x%08x name=0x%08x ra=0x%08x\n", getRegU32(ctx, 4),
                      getRegU32(ctx, 5), params, word(rdram, params), getRegU32(ctx, 31));
            g_request(rdram, ctx, runtime);
        }

        void pollHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t stream = getRegU32(ctx, 4);
            const uint32_t mode = word(rdram, stream + 0x16c), count = word(rdram, stream + 0x168);
            static unsigned s_polls = 0;
            if (++s_polls <= 40 || s_polls % 2000 == 0)
                WATCH_LOG("poll #%u stream=0x%08x voice=0x%08x mode=%u count=%u\n", s_polls, stream,
                          word(rdram, stream + 4), mode, count);
            // The dialogue stream: follow its mode/count once a second.
            static std::map<uint32_t, unsigned> s_dialoguePolls;
            if (word(rdram, stream + 4) != 0u)
            {
                const std::string path = text(rdram, stream + 0x19);
                if (path.find("PRBR_S") != std::string::npos && ++s_dialoguePolls[stream] % 60u == 0u)
                {
                    const uint32_t voice = word(rdram, stream + 4);
                    WATCH_LOG("dialogue poll stream=0x%08x mode=%u count=%u voiceState=%u status:", stream, mode,
                              count, word(rdram, voice + 0xf40));
                    for (uint32_t i = 0; i < 64; ++i)
                        std::fprintf(stderr, " %08x", word(rdram, voice + 0xf40 + i * 4));
                    std::fprintf(stderr, "\n");
                }
            }
            g_poll(rdram, ctx, runtime);
        }

        void descriptorHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t voice = getRegU32(ctx, 4), desc = getRegU32(ctx, 5);
            WATCH_LOG("descriptor voice=0x%08x desc=0x%08x type=%u file='%s' ra=0x%08x\n", voice, desc,
                      word(rdram, desc + 4), text(rdram, word(rdram, desc)).c_str(), getRegU32(ctx, 31));
            WATCH_LOG("  desc words:");
            for (uint32_t i = 0; i < 16; ++i)
                std::fprintf(stderr, " %08x", word(rdram, desc + i * 4));
            std::fprintf(stderr, "\n");
            g_descriptor(rdram, ctx, runtime);
        }

        void startHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t params = getRegU32(ctx, 5);
            WATCH_LOG("voice start voice=0x%08x params=0x%08x ra=0x%08x\n", getRegU32(ctx, 4), params,
                      getRegU32(ctx, 31));
            WATCH_LOG("  param words:");
            for (uint32_t i = 0; i < 16; ++i)
                std::fprintf(stderr, " %08x", word(rdram, params + i * 4));
            std::fprintf(stderr, "\n");
            g_start(rdram, ctx, runtime);
            WATCH_LOG("  voice start returned %d\n", static_cast<int>(getRegU32(ctx, 2)));
        }

        void stateHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            const uint32_t voice = getRegU32(ctx, 4);
            g_state(rdram, ctx, runtime);
            uint32_t state = getRegU32(ctx, 2);
            bool changed;
            {
                std::lock_guard<std::mutex> lock(g_mutex);
                const auto it = g_lastState.find(voice);
                changed = it == g_lastState.end() || it->second != state;
                g_lastState[voice] = state;
            }
            if (changed)
                WATCH_LOG("voice 0x%08x state -> %u\n", voice, state);
        }

        void commandHook(uint8_t *rdram, R5900Context *ctx, PS2Runtime *runtime)
        {
            WATCH_LOG("voice command voice=0x%08x command=%u ra=0x%08x\n", getRegU32(ctx, 4), getRegU32(ctx, 5),
                      getRegU32(ctx, 31));
            g_command(rdram, ctx, runtime);
        }

        void wrap(PS2Runtime &runtime, uint32_t address, PS2Runtime::RecompiledFunction &original,
                  PS2Runtime::RecompiledFunction hook)
        {
            original = runtime.lookupFunction(address);
            if (original)
                runtime.replaceFunction(address, hook);
            else
                std::fprintf(stderr, "[audio-watch] no function at 0x%08x\n", address);
        }
    }

    void installAudioWatch(PS2Runtime &runtime)
    {
        wrap(runtime, kBuildStreamPath, g_buildPath, buildPathHook);
        wrap(runtime, kStreamRequest, g_request, requestHook);
        wrap(runtime, kStreamPoll, g_poll, pollHook);
        wrap(runtime, kSetDescriptor, g_descriptor, descriptorHook);
        wrap(runtime, kVoiceStart, g_start, startHook);
        wrap(runtime, kVoiceState, g_state, stateHook);
        wrap(runtime, kVoiceCommand, g_command, commandHook);
    }
}
