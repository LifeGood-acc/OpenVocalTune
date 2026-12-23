// keyeval <sampleRate> <seconds> [<seconds> ...] < interleaved stereo float32
// Streams the input through ovt::KeyAnalyzer as a host would and prints one line per listening time (and one for the end of the input):
// seconds heard, class (key + 12 for minor), confidence, tuning in cents, second class, third class, lowest chroma value.
#include "../../dsp/key/KeyAnalyzer.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <vector>

int main (int argc, char** argv)
{
    if (argc < 2) return 2;
    const double fs = std::atof (argv[1]);
    std::vector<double> marks;
    for (int i = 2; i < argc; ++i) marks.push_back (std::atof (argv[i]));
    ovt::KeyAnalyzer a;
    a.prepare (fs);
    const auto print = [&] (double t)
    {
        const auto r = a.result();
        const auto cls = [] (const ovt::KeyCandidate& c) { return c.key + (c.scale == ovt::Scale::naturalMinor ? 12 : 0); };
        std::printf ("%.1f %d %.4f %.1f %d %d %.3f\n", t, cls (r.best), static_cast<double> (r.confidence), static_cast<double> (r.tuningCents),
                     cls (r.ranking[1]), cls (r.ranking[2]), static_cast<double> (*std::min_element (r.chroma.begin(), r.chroma.end())));
    };
    static float buf[1024], l[512], r[512];
    double t = 0.0;
    size_t next = 0;
    for (size_t n; (n = std::fread (buf, 2 * sizeof (float), 512, stdin)) > 0;)
    {
        for (size_t i = 0; i < n; ++i) { l[i] = buf[2 * i]; r[i] = buf[2 * i + 1]; }
        const float* ch[2] = { l, r };
        a.process (ch, 2, static_cast<int> (n));
        t += static_cast<double> (n) / fs;
        while (next < marks.size() && t >= marks[next]) print (marks[next++]);
    }
    print (t);
    return 0;
}
