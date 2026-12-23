// Runs ovt::PitchDetector over a mono signal and dumps every hop. Used by tests/real_voice_pitch.py.
//   pitchdump <sampleRate> <soprano|altoTenor|lowMale|instrument|bassInstrument> <tracking 0..1> < in.f32 > out.f32
// Input: raw 32-bit float mono. Output: 32-bit float triplets (index of the newest input sample, hz (0 = unvoiced), confidence).
// The first triplet is a header: (lagSamples, hopSamples, 0).
#include "../dsp/pitch/PitchDetector.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

int main (int argc, char** argv)
{
    static const char* const names[] = { "soprano", "altoTenor", "lowMale", "instrument", "bassInstrument" };
    int voice = -1;
    if (argc == 4) for (int i = 0; i < 5; ++i) if (std::strcmp (argv[2], names[i]) == 0) voice = i;
    if (voice < 0) { std::fprintf (stderr, "usage: pitchdump <sampleRate> <voice type> <tracking> < in.f32 > out.f32\n"); return 2; }
#ifdef _WIN32
    _setmode (_fileno (stdin), _O_BINARY); _setmode (_fileno (stdout), _O_BINARY);
#endif
    ovt::PitchDetector d;
    d.prepare (std::atof (argv[1]));
    d.setVoiceType (static_cast<ovt::VoiceType> (voice));
    d.setTracking (static_cast<float> (std::atof (argv[3])));
    std::vector<float> out { static_cast<float> (d.lagSamples()), static_cast<float> (d.hopSamples()), 0.0f }, in (65536);
    long index = 0;
    for (size_t n; (n = std::fread (in.data(), sizeof (float), in.size(), stdin)) > 0;)
        for (size_t i = 0; i < n; ++i, ++index)
            if (d.pushSample (in[i]))
            {
                const auto& e = d.latest();
                out.push_back (static_cast<float> (index)); out.push_back (e.voiced ? e.hz : 0.0f); out.push_back (e.confidence);
            }
    return std::fwrite (out.data(), sizeof (float), out.size(), stdout) == out.size() ? 0 : 1;
}
