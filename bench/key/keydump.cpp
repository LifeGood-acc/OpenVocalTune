// Dumps front-end features for model fitting: keydump <sampleRate> <out.f32> < interleaved stereo float32
// One row per 5 hops (about 0.93 s): seconds, tuneCos, tuneSin, then the sum of the 420 spectrum bins.
#include "../../dsp/key/KeyFrontEnd.h"
#include <cstdio>
#include <cstdlib>

using namespace ovt::keydetail;

int main (int argc, char** argv)
{
    if (argc < 3) return 2;
    static FrontEnd fe;
    const double fs = std::atof (argv[1]);
    fe.prepare (fs);
    std::FILE* out = std::fopen (argv[2], "wb");
    if (out == nullptr) return 3;
    constexpr int rowHops = 5;
    std::vector<float> row (3 + kFineBins, 0.0f);
    int hops = 0;
    static float buf[8192], l[4096], r[4096];
    const auto frame = [&] (const Frame& f)
    {
        if (f.musical)
        {
            row[0] += static_cast<float> (fe.hopSeconds());
            row[1] += f.tuneCos; row[2] += f.tuneSin;
            for (size_t k = 0; k < kFineBins; ++k) row[3 + k] += f.spectrum[k];
        }
        if (++hops == rowHops)
        {
            std::fwrite (row.data(), sizeof (float), row.size(), out);
            std::fill (row.begin(), row.end(), 0.0f);
            hops = 0;
        }
    };
    for (size_t n; (n = std::fread (buf, 2 * sizeof (float), 4096, stdin)) > 0;)
    {
        for (size_t i = 0; i < n; ++i) { l[i] = buf[2 * i]; r[i] = buf[2 * i + 1]; }
        fe.process (l, r, static_cast<int> (n), frame);
    }
    std::fclose (out);
    return 0;
}
