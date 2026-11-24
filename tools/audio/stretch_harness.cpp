// Runs the runtime's TimeStretch on a raw interleaved stereo int16 file.
// Built from the exact class in ps2xRuntime/src/lib/host_audio.cpp, so the
// numbers describe what the old playback path did to the SPU2 mix.
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

namespace ps2x
{
    class TimeStretch
    {
    public:
        static constexpr size_t kSequence = 1200u;
        static constexpr size_t kOverlap = 240u;
        static constexpr size_t kSeek = 384u;
        static constexpr size_t kLookahead = kSeek + kSequence;

        size_t process(const int16_t *in, size_t available, double tempo, size_t wanted, std::vector<int16_t> &out)
        {
            size_t consumed = 0u;
            while (out.size() / 2u < wanted && available - consumed >= kLookahead)
            {
                const int16_t *window = in + consumed * 2u;
                size_t offset = 0u;
                if (m_hasTail)
                {
                    double best = -1.0e300;
                    for (size_t candidate = 0u; candidate < kSeek; ++candidate)
                    {
                        const int16_t *x = window + candidate * 2u;
                        double dot = 0.0, energy = 1.0e-9;
                        for (size_t i = 0u; i < kOverlap; ++i)
                        {
                            const double a = double(x[i * 2u]) + x[i * 2u + 1u];
                            dot += a * (double(m_tail[i * 2u]) + m_tail[i * 2u + 1u]);
                            energy += a * a;
                        }
                        const double score = dot / std::sqrt(energy);
                        if (score > best)
                        {
                            best = score;
                            offset = candidate;
                        }
                    }
                }
                const int16_t *segment = window + offset * 2u;
                for (size_t i = 0u; i < kOverlap; ++i)
                {
                    const double weight = (double(i) + 0.5) / double(kOverlap);
                    for (size_t c = 0u; c < 2u; ++c)
                    {
                        const double from = m_hasTail ? m_tail[i * 2u + c] : segment[i * 2u + c];
                        out.push_back(int16_t(std::lrint(from + (segment[i * 2u + c] - from) * weight)));
                    }
                }
                out.insert(out.end(), segment + kOverlap * 2u, segment + (kSequence - kOverlap) * 2u);
                std::copy(segment + (kSequence - kOverlap) * 2u, segment + kSequence * 2u, m_tail.begin());
                m_hasTail = true;
                m_skip += tempo * double(kSequence - kOverlap);
                const size_t whole = size_t(m_skip);
                m_skip -= double(whole);
                consumed += whole;
            }
            return consumed;
        }

        void reset()
        {
            m_hasTail = false;
            m_skip = 0.0;
        }

    private:
        std::array<int16_t, kOverlap * 2u> m_tail{};
        bool m_hasTail = false;
        double m_skip = 0.0;
    };
}

int main(int argc, char **argv)
{
    if (argc < 4)
    {
        std::fprintf(stderr, "usage: %s in.raw out.raw tempo\n", argv[0]);
        return 2;
    }
    const double tempo = std::atof(argv[3]);
    std::FILE *in = std::fopen(argv[1], "rb");
    if (!in)
        return 3;
    std::fseek(in, 0, SEEK_END);
    const long bytes = std::ftell(in);
    std::fseek(in, 0, SEEK_SET);
    std::vector<int16_t> pcm(size_t(bytes) / 2u);
    std::fread(pcm.data(), 2, pcm.size(), in);
    std::fclose(in);
    const size_t frames = pcm.size() / 2u;

    ps2x::TimeStretch stretch;
    std::vector<int16_t> out;
    const size_t consumed = stretch.process(pcm.data(), frames, tempo, frames + frames, out);
    std::FILE *o = std::fopen(argv[2], "wb");
    if (!o)
        return 4;
    std::fwrite(out.data(), 2, out.size(), o);
    std::fclose(o);
    std::printf("in %zu frames, consumed %zu, out %zu frames\n", frames, consumed, out.size() / 2u);
    return 0;
}
