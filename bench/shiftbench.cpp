// Drives one ovt::IPitchShifter (chosen at compile time) through a job list and through contract checks.
//   shiftbench render   <jobs.txt> <results.jsonl>   every job runs in its own process, so a crash costs one job only
//   shiftbench contract <results.json>
// Job line: id in.f32 frames.f32 out.f32 channels sampleRate voiceType quality controlLag
//   in/out: interleaved float32; frames: f0, ratio, formantRatio per sample, already arranged on the control time axis.
#if defined(ARM_PSOLA)
 #include "shift_psola/PsolaShifter.h"
 #define MAKE_SHIFTER ovt::makePsolaShifter()
#elif defined(ARM_CYCLE)
 #include "shift_cycle/CycleShifter.h"
 #define MAKE_SHIFTER ovt::makeCycleShifter()
#elif defined(ARM_LIVE)
 #include "shift_cycle/CycleShifter.h"
 #define MAKE_SHIFTER ovt::makeLiveShifter()
#elif defined(ARM_SPECTRAL)
 #include "shift_spectral/SpectralShifter.h"
 #define MAKE_SHIFTER ovt::makeSpectralShifter()
#elif defined(ARM_NAIVE)
 #define MAKE_SHIFTER std::make_unique<ovt::bench::NaiveControl>()
#elif defined(ARM_FAULTY)
 #define MAKE_SHIFTER std::make_unique<ovt::bench::FaultyControl>()
#else
 #define MAKE_SHIFTER std::make_unique<ovt::bench::DelayControl>()
#endif
#include "controls.h"
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <memory>
#include <new>
#include <sstream>
#include <string>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include <vector>

// ---- allocation watch -------------------------------------------------------------------------------------------------------
static thread_local bool gWatch = false;
static thread_local long gAllocs = 0;

#if defined(__GLIBC__)
extern "C" void* __libc_malloc (size_t);
extern "C" void  __libc_free (void*);
extern "C" void* __libc_calloc (size_t, size_t);
extern "C" void* __libc_realloc (void*, size_t);
extern "C" void* malloc (size_t n)            { if (gWatch) ++gAllocs; return __libc_malloc (n); }
extern "C" void  free (void* p)               { if (gWatch && p != nullptr) ++gAllocs; __libc_free (p); }
extern "C" void* calloc (size_t a, size_t b)  { if (gWatch) ++gAllocs; return __libc_calloc (a, b); }
extern "C" void* realloc (void* p, size_t n)  { if (gWatch) ++gAllocs; return __libc_realloc (p, n); }
#else
void* operator new (size_t n)               { if (gWatch) ++gAllocs; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
void* operator new[] (size_t n)             { return operator new (n); }
void  operator delete (void* p) noexcept    { if (gWatch && p) ++gAllocs; std::free (p); }
void  operator delete[] (void* p) noexcept  { operator delete (p); }
void  operator delete (void* p, size_t) noexcept   { operator delete (p); }
void  operator delete[] (void* p, size_t) noexcept { operator delete (p); }
#endif

// Lock watch: run.sh links with --wrap=pthread_mutex_lock where the linker offers it.
static thread_local long gLocks = 0;
#if defined(WRAP_LOCKS)
 #include <pthread.h>
extern "C" int __real_pthread_mutex_lock (pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock (pthread_mutex_t*);
extern "C" int __wrap_pthread_mutex_lock (pthread_mutex_t* m) { if (gWatch) ++gLocks; return __real_pthread_mutex_lock (m); }
#endif

namespace
{
using namespace ovt;
constexpr double kPi = 3.14159265358979323846;

double cpuSeconds()
{
    timespec t {};
    clock_gettime (CLOCK_THREAD_CPUTIME_ID, &t);
    return double (t.tv_sec) + 1e-9 * double (t.tv_nsec);
}

struct Audio { int nch = 1; std::vector<std::vector<float>> ch; };

std::vector<float> readFloats (const std::string& path)
{
    std::ifstream f (path, std::ios::binary | std::ios::ate);
    if (! f) { std::fprintf (stderr, "cannot read %s\n", path.c_str()); std::exit (3); }
    std::vector<float> v (size_t (f.tellg()) / sizeof (float));
    f.seekg (0);
    f.read (reinterpret_cast<char*> (v.data()), std::streamsize (v.size() * sizeof (float)));
    return v;
}

enum class Blocks { fixed, wild };

struct RunStats { long allocs = 0, bad = 0; bool latencyMoved = false; std::vector<double> blockCpu; };

// Pushes the whole signal through; aliased = in-place processing.
RunStats run (IPitchShifter& s, const Audio& in, const std::vector<ShiftFrame>& fr, Audio& out, Blocks mode, int block,
              bool aliased, int maxBlock)
{
    const int n = int (in.ch[0].size());
    out.nch = in.nch;
    out.ch.assign (size_t (in.nch), std::vector<float> (size_t (n), 0.0f));
    constexpr int guard = 256;
    const float nan = std::nanf ("");
    const size_t gs = size_t (std::max (maxBlock, block) + 2 * guard);
    std::vector<std::vector<float>> gi (2, std::vector<float> (gs)), go = gi;
    std::vector<ShiftFrame> gf (gs);
    RunStats st;
    st.blockCpu.reserve (size_t (n / std::max (1, block) + 2));
    uint32_t rng = 12345;
    const int lat0 = s.latencySamples();
    for (int pos = 0; pos < n;)
    {
        int m = block;
        if (mode == Blocks::wild)
        {
            rng = rng * 1664525u + 1013904223u;
            const uint32_t r = rng >> 8;
            m = (r & 3u) == 0 ? 1 + int ((r >> 2) % 8u) : 1 + int ((r >> 2) % uint32_t (maxBlock));
        }
        m = std::min (m, n - pos);
        // The shifter sees nothing but the current block: both sides of it are NaN, so reading ahead or behind shows up at once.
        const float* i[2]; float* o[2];
        for (int c = 0; c < in.nch; ++c)
        {
            auto& a = gi[size_t (c)]; auto& b = go[size_t (c)];
            std::fill (a.begin(), a.end(), nan); std::fill (b.begin(), b.end(), nan);
            std::copy_n (in.ch[size_t (c)].begin() + pos, m, a.begin() + guard);
            std::copy_n (in.ch[size_t (c)].begin() + pos, aliased ? m : 0, b.begin() + guard);
            o[c] = b.data() + guard;
            i[c] = aliased ? o[c] : a.data() + guard;
        }
        std::fill (gf.begin(), gf.end(), ShiftFrame { nan, nan, nan });
        std::copy_n (fr.begin() + pos, m, gf.begin() + guard);
        gAllocs = 0; gWatch = true;
        const double t0 = cpuSeconds();
        s.process (i, o, in.nch, m, gf.data() + guard);
        const double t1 = cpuSeconds();
        gWatch = false;
        for (int c = 0; c < in.nch; ++c)
            std::copy_n (go[size_t (c)].begin() + guard, m, out.ch[size_t (c)].begin() + pos);
        st.allocs += gAllocs;
        st.blockCpu.push_back (t1 - t0);
        pos += m;
    }
    st.latencyMoved = s.latencySamples() != lat0;
    for (auto& c : out.ch) for (float& v : c) if (! std::isfinite (v)) { ++st.bad; v = 0.0f; }
    return st;
}

int renderJob (const std::string& line, int fd)
{
    std::istringstream is (line);
    std::string id, fi, ff, fo;
    int nch = 1, vt = 1, q = 1, lag = 0; double sr = 48000;
    is >> id >> fi >> ff >> fo >> nch >> sr >> vt >> q >> lag;
    const auto raw = readFloats (fi), rf = readFloats (ff);
    const size_t n = raw.size() / size_t (nch);
    Audio in; in.nch = nch; in.ch.assign (size_t (nch), std::vector<float> (n));
    for (size_t k = 0; k < n; ++k) for (int c = 0; c < nch; ++c) in.ch[size_t (c)][k] = raw[k * size_t (nch) + size_t (c)];
    // pad so that the tail leaves the shifter; frames repeat their last value
    auto s = MAKE_SHIFTER;
    s->setVoiceType (VoiceType (vt)); s->setQuality (QualityMode (q));
    s->prepare (sr, 512, nch);
    s->setVoiceType (VoiceType (vt)); s->setQuality (QualityMode (q)); s->setControlLag (lag);
    s->reset();
    const int lat = s->latencySamples();
    const size_t total = n + size_t (std::max (0, lat));
    for (auto& c : in.ch) c.resize (total, 0.0f);
    std::vector<ShiftFrame> fr (total);
    for (size_t k = 0; k < total; ++k)
    {
        const size_t j = std::min (k, n - 1) * 3;
        fr[k] = { rf[j], rf[j + 1], rf[j + 2] };
    }
    Audio out;
    const auto st = run (*s, in, fr, out, Blocks::fixed, 128, false, 512);
    std::vector<float> w (total * size_t (nch));
    for (size_t k = 0; k < total; ++k) for (int c = 0; c < nch; ++c) w[k * size_t (nch) + size_t (c)] = out.ch[size_t (c)][k];
    std::ofstream (fo, std::ios::binary).write (reinterpret_cast<const char*> (w.data()), std::streamsize (w.size() * sizeof (float)));
    double cpu = 0; for (double c : st.blockCpu) cpu += c;
    char msg[512];
    const int len = std::snprintf (msg, sizeof msg, "{\"id\":\"%s\",\"status\":\"ok\",\"latency\":%d,\"allocs\":%ld,\"nan\":%ld,\"latency_moved\":%s,\"load\":%.6f}\n",
        id.c_str(), lat, st.allocs, st.bad, st.latencyMoved ? "true" : "false", cpu / (double (total) / sr));
    return write (fd, msg, size_t (len)) == len ? 0 : 1;
}

// Runs f in a child process; returns its text output or a crash description.
template <class F> std::string isolated (const std::string& id, F&& f)
{
    int p[2];
    if (pipe (p) != 0) return "{}\n";
    std::fflush (nullptr);
    const pid_t pid = fork();
    if (pid == 0) { close (p[0]); alarm (60); const int rc = f (p[1]); close (p[1]); _exit (rc); }
    close (p[1]);
    std::string s; char b[4096]; ssize_t r;
    while ((r = read (p[0], b, sizeof b)) > 0) s.append (b, size_t (r));
    close (p[0]);
    int st = 0; waitpid (pid, &st, 0);
    if (WIFSIGNALED (st) || WEXITSTATUS (st) != 0 || s.empty())
        return "{\"id\":\"" + id + "\",\"status\":\"" + (WIFSIGNALED (st) ? "signal " + std::to_string (WTERMSIG (st)) : "exit " + std::to_string (WEXITSTATUS (st))) + "\"}\n";
    return s;
}

// ---- contract checks -------------------------------------------------------------------------------------------------------
float testHz (VoiceType v) { const auto r = rangeFor (v); return std::sqrt (r.minHz * r.maxHz) * 0.8f; }

// Simple glottal-like tone with vibrato and matching frames that keep moving.
void testSignal (double sr, VoiceType vt, int nch, double seconds, Audio& a, std::vector<ShiftFrame>& fr)
{
    const size_t n = size_t (sr * seconds);
    a.nch = nch; a.ch.assign (size_t (nch), std::vector<float> (n));
    fr.resize (n);
    double ph = 0; uint32_t rng = 99; double y1 = 0, y2 = 0, peak = 1e-9;
    const double w = 2 * kPi * 700 / sr, rr = std::exp (-kPi * 90 / sr);
    for (size_t k = 0; k < n; ++k)
    {
        const double t = double (k) / sr;
        const bool voiced = std::fmod (t, 0.5) < 0.42;
        const double f = testHz (vt) * std::exp2 (0.03 * std::sin (2 * kPi * 5.5 * t) + 0.3 * std::sin (2 * kPi * 0.8 * t));
        ph += f / sr; ph -= std::floor (ph);
        const double g = voiced ? (ph < 0.4 ? std::sin (kPi * ph / 0.4) : (ph < 0.5 ? -1.6 * std::sin (kPi * (ph - 0.4) / 0.1) : 0.0)) : 0.0;
        rng = rng * 1664525u + 1013904223u;
        const double nz = double (rng >> 8) / double (1u << 24) - 0.5;
        const double x = 0.05 * g + (voiced ? 0.002 : 0.02) * nz;
        const double y = x + 2 * rr * std::cos (w) * y1 - rr * rr * y2; y2 = y1; y1 = y;
        for (int c = 0; c < nch; ++c) a.ch[size_t (c)][k] = float (y * (c == 0 ? 1.0 : 0.7) + (c == 0 ? 0.0 : 0.02 * nz));
        peak = std::max (peak, std::abs (y));
        fr[k] = { voiced ? float (f) : 0.0f, float (std::exp2 (0.25 * std::sin (2 * kPi * 1.3 * t))), float (std::exp2 (0.1 * std::sin (2 * kPi * 0.9 * t))) };
    }
    for (auto& c : a.ch) for (float& v : c) v *= float (0.5 / peak);
}

double maxDiffDb (const Audio& a, const Audio& b)
{
    double d = 0, m = 1e-12;
    for (size_t c = 0; c < a.ch.size(); ++c) for (size_t k = 0; k < a.ch[c].size(); ++k)
    { d = std::max (d, double (std::abs (a.ch[c][k] - b.ch[c][k]))); m = std::max (m, double (std::abs (a.ch[c][k]))); }
    return 20 * std::log10 (std::max (d, 1e-12) / m);
}

std::unique_ptr<IPitchShifter> fresh (double sr, int maxBlock, int nch, VoiceType v, QualityMode q, int lag)
{
    auto s = MAKE_SHIFTER;
    s->prepare (sr, maxBlock, nch);
    s->setVoiceType (v); s->setQuality (q); s->setControlLag (lag); s->reset();
    return s;
}

int contract (int fd)
{
    std::string j = "{\"id\":\"contract\",\"status\":\"ok\"";
    auto add = [&] (const std::string& k, double v) { char b[128]; std::snprintf (b, sizeof b, ",\"%s\":%.6g", k.c_str(), v); j += b; };
    j += ",\"name\":\"" + std::string ((MAKE_SHIFTER)->name()) + "\"";
    long allocs = 0, bad = 0;
    double blockDb = -400, aliasDb = -400, resetDb = -400, maxOut = 0, silenceOut = 0;
    const QualityMode modes[] = { QualityMode::lowLatency, QualityMode::highQuality };
    for (int q = 0; q < 2; ++q)
    {
        const std::string m = q == 0 ? "ll_" : "hq_";
        for (int v = 0; v < 5; ++v)
            for (double sr : { 44100.0, 48000.0, 96000.0, 192000.0 })
            {
                auto s = fresh (sr, 512, 1, VoiceType (v), modes[q], 0);
                add (m + "lat_ms_v" + std::to_string (v) + "_" + std::to_string (int (sr)), 1000.0 * s->latencySamples() / sr);
            }
        // block partitioning, aliasing, reset
        for (int v : { 0, 1, 2 })
        {
            Audio in, ref, o; std::vector<ShiftFrame> fr;
            const double sr = v == 1 ? 48000.0 : (v == 0 ? 96000.0 : 44100.0);
            testSignal (sr, VoiceType (v), 2, 1.5, in, fr);
            auto s = fresh (sr, 1024, 2, VoiceType (v), modes[q], 300);
            auto st = run (*s, in, fr, ref, Blocks::fixed, 256, false, 1024); allocs += st.allocs; bad += st.bad;
            s->reset();
            st = run (*s, in, fr, o, Blocks::fixed, 256, false, 1024); allocs += st.allocs; bad += st.bad;
            resetDb = std::max (resetDb, maxDiffDb (ref, o));
            for (int b : { 1, 37, 1024, 0 })
            {
                auto s2 = fresh (sr, 1024, 2, VoiceType (v), modes[q], 300);
                st = run (*s2, in, fr, o, b == 0 ? Blocks::wild : Blocks::fixed, b, false, 1024); allocs += st.allocs; bad += st.bad;
                blockDb = std::max (blockDb, maxDiffDb (ref, o));
            }
            auto s3 = fresh (sr, 1024, 2, VoiceType (v), modes[q], 300);
            st = run (*s3, in, fr, o, Blocks::fixed, 256, true, 1024); allocs += st.allocs; bad += st.bad;
            aliasDb = std::max (aliasDb, maxDiffDb (ref, o));
        }
        // stress: full-scale noise with frantic controls, DC, silence, steps; switching voice/quality while running
        for (double sr : { 44100.0, 48000.0, 192000.0 })
            for (int kind = 0; kind < 4; ++kind)
            {
                const size_t n = size_t (sr * 0.6);
                Audio in, o; in.nch = 2; in.ch.assign (2, std::vector<float> (n)); std::vector<ShiftFrame> fr (n);
                uint32_t rng = 7; auto rnd = [&] { rng = rng * 1664525u + 1013904223u; return float (rng >> 8) / float (1u << 24); };
                ShiftFrame cur;
                for (size_t k = 0; k < n; ++k)
                {
                    if (rnd() < 0.002f)
                    {
                        cur.f0Hz = rnd() < 0.3f ? 0.0f : 25.0f * std::exp2 (6.0f * rnd());
                        cur.ratio = std::exp2 (4.0f * rnd() - 2.0f);
                        cur.formantRatio = std::exp2 (4.0f * rnd() - 2.0f);
                    }
                    fr[k] = cur;
                    for (auto& c : in.ch)
                        c[k] = kind == 0 ? (rnd() < 0.5f ? -1.0f : 1.0f) : kind == 1 ? 1.0f : kind == 2 ? 0.0f : ((k / 700) % 2 ? 1.0f : -1.0f);
                }
                auto s = fresh (sr, 512, 2, VoiceType::altoTenor, modes[q], 400);
                const auto st = run (*s, in, fr, o, Blocks::wild, 0, true, 512); allocs += st.allocs; bad += st.bad;
                double pk = 0; for (auto& c : o.ch) for (float x : c) pk = std::max (pk, double (std::abs (x)));
                if (kind == 2) silenceOut = std::max (silenceOut, pk); else maxOut = std::max (maxOut, pk);
            }
        // CPU: stereo 48 kHz, 64-sample blocks. The minimum over repeats per block removes scheduler and cache noise
        // but keeps real, repeatable spikes.
        for (int v : { 0, 1, 2 })
        {
            Audio in, o; std::vector<ShiftFrame> fr;
            testSignal (48000, VoiceType (v), 2, 4.0, in, fr);
            std::vector<double> best;
            for (int rep = 0; rep < 5; ++rep)
            {
                auto s = fresh (48000, 512, 2, VoiceType (v), modes[q], 500);
                const auto st = run (*s, in, fr, o, Blocks::fixed, 64, false, 512); allocs += st.allocs; bad += st.bad;
                if (best.empty()) best = st.blockCpu;
                for (size_t k = 0; k < best.size(); ++k) best[k] = std::min (best[k], st.blockCpu[k]);
            }
            double sum = 0; for (double b : best) sum += b;
            std::sort (best.begin(), best.end());
            const double budget = 64.0 / 48000.0;
            add (m + "cpu_mean_v" + std::to_string (v), 100 * sum / (double (best.size()) * budget));
            add (m + "cpu_p999_v" + std::to_string (v), 100 * best[size_t (double (best.size() - 1) * 0.999)] / budget);
            add (m + "cpu_max_v" + std::to_string (v), 100 * best.back() / budget);
        }
    }
    add ("block_invariance_db", blockDb); add ("alias_db", aliasDb); add ("reset_db", resetDb);
    add ("stress_peak", maxOut); add ("silence_peak", silenceOut); add ("allocs", double (allocs)); add ("locks", double (gLocks)); add ("nan", double (bad));
    j += "}\n";
    return write (fd, j.data(), j.size()) == ssize_t (j.size()) ? 0 : 1;
}
} // namespace

int main (int argc, char** argv)
{
    if (argc >= 4 && std::string (argv[1]) == "render")
    {
        std::ifstream jobs (argv[2]);
        std::ofstream res (argv[3]);
        std::string line;
        while (std::getline (jobs, line))
            if (! line.empty())
                res << isolated (line.substr (0, line.find (' ')), [&] (int fd) { return renderJob (line, fd); }) << std::flush;
        return 0;
    }
    if (argc >= 3 && std::string (argv[1]) == "contract")
    {
        std::ofstream (argv[2]) << isolated ("contract", [&] (int fd) { return contract (fd); });
        return 0;
    }
    std::fprintf (stderr, "usage: shiftbench render jobs.txt results.jsonl | contract results.json\n");
    return 2;
}
