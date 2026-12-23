// keysynth drums <seed>: a drum pattern without a key, 30 s of raw stereo float32 to stdout.
// keysynth <first seed> <count> <seconds> <folder>: renders random pieces as raw stereo float32 at 44.1 kHz, prints "seed style key mode detune".
#include "KeySynth.h"
#include <cstdio>
#include <cstdlib>
#include <string>

// A drum pattern without any key (kick, snare, hats), or noise for seeds 0 and 1.
static keysynth::Piece drums (unsigned seed)
{
    using namespace keysynth;
    Rng r (seed);
    constexpr float fs = 44100.0f;
    Piece p;
    p.l.assign (30 * 44100, 0.0f);
    p.r = p.l;
    if (seed < 2)
    {
        for (auto* c : { &p.l, &p.r })
        {
            float state = 0.0f;
            for (auto& x : *c) x = seed == 0 ? 0.2f * r.bi() : (state = 0.99f * state + 0.03f * r.bi());
        }
        return p;
    }
    const float beat = 60.0f / r.uni (70.0f, 150.0f), base = r.uni (40.0f, 65.0f), decay = r.uni (0.06f, 0.4f), snare = r.uni (160.0f, 250.0f);
    for (int b = 0; static_cast<float> (b) * beat < 30.0f; ++b)
    {
        const float t = static_cast<float> (b) * beat;
        if (r.chance (0.7f)) detail::addKick (p, fs, t, 0.8f, base, decay);
        if (b % 2 == 1)
        {
            detail::addNoise (p, fs, t, 0.06f, 0.6f, 900.0f, 9000.0f, 0.0f, r);
            detail::addKick (p, fs, t, 0.3f, snare, 0.05f);
        }
        if (r.chance (0.4f)) detail::addKick (p, fs, t + 0.5f * beat, 0.7f, base, decay);
        for (int h = 0; h < 4; ++h) detail::addNoise (p, fs, t + 0.25f * beat * static_cast<float> (h), 0.02f, 0.2f, 6000.0f, 16000.0f, 0.1f, r);
    }
    return p;
}

int main (int argc, char** argv)
{
    if (argc == 3 && std::string (argv[1]) == "drums")
    {
        const auto p = drums (static_cast<unsigned> (std::atoi (argv[2])));
        for (size_t n = 0; n < p.l.size(); ++n)
        {
            const float x[2] = { p.l[n], p.r[n] };
            std::fwrite (x, sizeof (float), 2, stdout);
        }
        return 0;
    }
    if (argc < 5) return 2;
    const auto first = std::strtoull (argv[1], nullptr, 10);
    for (unsigned long long i = first; i < first + std::strtoull (argv[2], nullptr, 10); ++i)
    {
        const auto spec = keysynth::randomSpec (i, static_cast<float> (std::atof (argv[3])));
        const auto p = keysynth::render (spec);
        std::vector<float> x (p.l.size() * 2);
        for (size_t n = 0; n < p.l.size(); ++n) { x[2 * n] = p.l[n]; x[2 * n + 1] = p.r[n]; }
        std::FILE* f = std::fopen ((std::string (argv[4]) + "/" + std::to_string (i) + ".raw").c_str(), "wb");
        if (f == nullptr) return 3;
        std::fwrite (x.data(), sizeof (float), x.size(), f);
        std::fclose (f);
        std::printf ("%llu %s %d %s %.1f\n", i, keysynth::styleName (spec.style), spec.key, spec.minor ? "minor" : "major", static_cast<double> (spec.detuneCents));
        std::fflush (stdout);
    }
    return 0;
}
