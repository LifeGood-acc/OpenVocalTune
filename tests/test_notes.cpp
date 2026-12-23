// Test of dsp/notes: the recording and its stored form, cutting it into notes, editing the list, and the audio thread's view of it.
// Exit code != 0 on any failure. Argument: [section] = take | store | edits | map | cut | voice | speed.
#include "../dsp/notes/Notes.h"
#include "../dsp/pitch/PitchDetector.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <new>
#include <set>
#include <string>
#include <vector>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
constexpr bool sanitized = true;
#elif defined(__has_feature)
 #if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer) || __has_feature(undefined_behavior_sanitizer)
constexpr bool sanitized = true;
 #else
constexpr bool sanitized = false;
 #endif
#else
constexpr bool sanitized = false;
#endif

using namespace ovt;
static std::atomic<long> allocations { 0 };
[[gnu::noinline]] void* operator new (std::size_t n) { ++allocations; if (void* p = std::malloc (n ? n : 1)) return p; throw std::bad_alloc(); }
[[gnu::noinline]] void* operator new (std::size_t n, const std::nothrow_t&) noexcept { ++allocations; return std::malloc (n ? n : 1); }
[[gnu::noinline]] void operator delete (void* p) noexcept { std::free (p); }
[[gnu::noinline]] void operator delete (void* p, std::size_t) noexcept { std::free (p); }
[[gnu::noinline]] void operator delete (void* p, const std::nothrow_t&) noexcept { std::free (p); }

namespace
{
constexpr double kPi = 3.14159265358979323846, kNaN = std::numeric_limits<double>::quiet_NaN(), kInf = std::numeric_limits<double>::infinity();
constexpr double kFrame = SungTake::frameSeconds;
int failures = 0;

bool check (bool ok, const char* what)
{
    static std::set<std::string> seen;                           // a property test can fail a thousand times
    if (! ok) { ++failures; if (seen.insert (what).second) std::printf ("  FAIL: %s\n", what); }
    return ok;
}
bool near (double a, double b, double tolerance) { return std::abs (a - b) <= tolerance; }

struct Rng
{
    std::uint64_t s;
    explicit Rng (std::uint64_t seed) : s (seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) {}
    std::uint64_t bits() { s ^= s << 13; s ^= s >> 7; s ^= s << 17; return s; }
    double uni()         { return static_cast<double> (bits() >> 11) * (1.0 / 9007199254740992.0); }
    double in (double a, double b) { return a + (b - a) * uni(); }
    int    below (int n) { return static_cast<int> (bits() % static_cast<std::uint64_t> (n)); }
    double gauss()       { return std::sqrt (-2 * std::log (uni() + 1e-300)) * std::cos (2 * kPi * uni()); }
};

double millisecondsOf (const std::function<void()>& f)
{
    const auto t = std::chrono::steady_clock::now();
    f();
    return std::chrono::duration<double, std::milli> (std::chrono::steady_clock::now() - t).count();
}

std::vector<SungPoint> points (double from, int count, float midi, float level = 0.2f)
{
    std::vector<SungPoint> p;
    for (int i = 0; i < count; ++i) p.push_back ({ from + i * kFrame, midi, level });
    return p;
}
SungTake::Range add (SungTake& t, const std::vector<SungPoint>& p) { return t.add (p.data(), static_cast<int> (p.size())); }

int countFrames (const SungTake& t, SungTake::Range r = { -1e9, 1e9 })
{
    int n = 0;
    double last = -1e18;
    t.visit (r, [&] (double time, SungTake::Frame) { check (time > last, "visit: in order"); last = time; ++n; });
    return n;
}

//------------------------------------------------------------------------------------------------------------------------------------
void testTake()
{
    std::printf ("take\n");
    SungTake t;
    check (t.empty() && t.extent().empty() && ! t.recordedAt (0.0) && t.at (0.0).midi < 0.0f, "new take is empty");
    check (t.add (nullptr, 5).empty(), "null points");

    auto r = add (t, points (1.0, 200, 60.0f));
    check (near (r.start, 1.0, 1e-9) && near (r.end, 2.0, 1e-9), "add returns what was touched");
    check (countFrames (t) == 200 && countFrames (t, r) == 200 && countFrames (t, t.extent()) == 200, "visit over the touched range finds every frame");
    check (t.recordedAt (1.0) && t.recordedAt (1.995) && ! t.recordedAt (0.99) && ! t.recordedAt (2.01), "recordedAt");
    check (near (t.at (1.5).midi, 60.0, 0) && near (t.at (1.5).level, 0.2, 1e-6), "at");

    // jump back, overwrite the middle; jump far ahead; before zero (count-in)
    r = add (t, points (1.4, 20, 64.0f));
    check (near (r.start, 1.4, 1e-9) && near (r.end, 1.5, 1e-9) && near (t.at (1.45).midi, 64, 0) && near (t.at (1.55).midi, 60, 0) && countFrames (t) == 200, "re-recording overwrites");
    add (t, points (100.0, 10, -1.0f));
    add (t, points (-2.0, 10, 50.0f));
    check (countFrames (t) == 220 && t.recordedAt (100.0) && t.at (100.0).midi < 0.0f && near (t.at (-2.0).midi, 50, 0) && ! t.recordedAt (50.0), "gaps and negative times");
    check (near (t.extent().start, -2.0, 1e-9) && near (t.extent().end, 100.05, 1e-9), "extent");

    const SungPoint bad[] = { { kNaN, 60, 0.1f }, { kInf, 60, 0.1f }, { -kInf, 60, 0.1f }, { 1e300, 60, 0.1f }, { 1e15, 60, 0.1f },
                              { 1.0, std::nanf (""), 0.1f }, { 1.0, 60, std::nanf ("") }, { 1.0, HUGE_VALF, 0.1f }, { 1.0, 5000.0f, 0.1f } };
    check (t.add (bad, 9).empty() && countFrames (t) == 220 && near (t.at (1.0).midi, 60, 0), "garbage is ignored");
    for (double x : { kNaN, kInf, -kInf, 1e300 }) check (! t.recordedAt (x) && t.at (x).midi < 0.0f, "asking for garbage times");
    t.clear();
    check (t.empty(), "clear");

    // 220.5 samples per point at 44.1 kHz with the grid's edge right between them: slots get skipped and hit twice, but no hole and
    // nothing old may shine through.
    for (int phase = 0; phase < 8; ++phase)
    {
        SungTake g;
        for (float midi : { 50.0f, 60.0f })
        {
            std::vector<SungPoint> p;
            for (int i = 0; i < 4000; ++i) p.push_back ({ std::floor (110.0 + phase * 0.25 + i * 220.5 + (midi > 55 ? 1 : 0)) / 44100.0, midi, 0.1f });
            for (size_t i = 0; i < p.size(); i += 12) g.add (p.data() + i, static_cast<int> (std::min<size_t> (12, p.size() - i)));
            const auto e = g.extent();
            check (countFrames (g) == static_cast<int> (std::lround ((e.end - e.start) / kFrame)), "44.1 kHz: no holes");
        }
        int old = 0;
        g.visit (g.extent(), [&] (double, SungTake::Frame f) { old += f.midi < 55.0f ? 1 : 0; });
        check (old <= 12, "44.1 kHz: a re-recording hides the old one");   // at most where two calls meet
    }

    // Against a plain map, with random jumps, block sizes and reversed order.
    Rng rng (3);
    for (int round = 0; round < 30; ++round)
    {
        SungTake a;
        std::vector<float> model (2400, -2.0f);
        for (int k = 0; k < 60; ++k)
        {
            const int from = rng.below (2300), n = 1 + rng.below (99);
            std::vector<SungPoint> p;
            for (int i = 0; i < n; ++i)
            {
                const float midi = static_cast<float> (rng.in (40, 80));
                p.push_back ({ (from + i) * kFrame + rng.in (-0.002, 0.002), midi, 0.1f });
                model[static_cast<size_t> (from + i)] = midi;
            }
            if (rng.below (4) == 0) std::reverse (p.begin(), p.end());
            // Holes of up to two frames count as skipped by rounding and are filled.
            if (p.front().time < p.back().time || n == 1)
                for (int gap = 1; gap <= 2; ++gap)
                    if (from > gap && model[static_cast<size_t> (from - 1)] < -1.5f && model[static_cast<size_t> (from - gap)] < -1.5f && model[static_cast<size_t> (from - gap - 1)] >= -1.5f)
                        for (int i = 1; i <= gap; ++i) model[static_cast<size_t> (from - i)] = p.front().midi;
            const auto touched = add (a, p);
            check (touched.start <= from * kFrame + 1e-9 && near (touched.end, (from + n) * kFrame, 1e-9), "touched range");
        }
        for (int i = 0; i < 2400; ++i)
        {
            const float want = model[static_cast<size_t> (i)];
            const bool there = a.recordedAt (i * kFrame);
            if (want < -1.5f) check (! there, "model: nothing recorded here");
            else              check (there && near (a.at (i * kFrame).midi, want, 0), "model: recorded value");
        }
    }

    // Full after maxSeconds; overwriting still works.
    SungTake full;
    const int most = static_cast<int> (SungTake::maxSeconds / kFrame);
    add (full, points (0.0, most + 1000, 60.0f));
    check (countFrames (full) == most, "stops at maxSeconds");
    check (add (full, points (5000.0, 10, 60.0f)).empty() && ! add (full, points (5.0, 10, 70.0f)).empty() && near (full.at (5.0).midi, 70, 0), "full take can be overwritten");
}

//------------------------------------------------------------------------------------------------------------------------------------
std::uint32_t fnv (const std::vector<std::uint8_t>& d, size_t n) { std::uint32_t h = 2166136261u; for (size_t i = 0; i < n; ++i) h = (h ^ d[i]) * 16777619u; return h; }
void sign (std::vector<std::uint8_t>& d)                         // makes damaged data look genuine
{
    if (d.size() < 4) return;
    const auto h = fnv (d, d.size() - 4);
    for (size_t i = 0; i < 4; ++i) d[d.size() - 4 + i] = static_cast<std::uint8_t> (h >> (8 * i));
}

// A curve like singing: notes with vibrato, slides, breaths, noise in the level.
SungTake randomSinging (Rng& rng, double seconds, double from = 0.0)
{
    std::vector<SungPoint> p;
    double midi = 60, t = from;
    while (t < from + seconds)
    {
        const double goal = std::clamp (midi + rng.below (9) - 4, 45.0, 80.0), length = rng.in (0.1, 0.9), level = rng.in (0.05, 0.7);
        for (double e = t + length; t < e; t += kFrame)
        {
            midi += (goal - midi) * 0.15;
            p.push_back ({ t, static_cast<float> (midi + 0.4 * std::sin (2 * kPi * 5.5 * t) + 0.04 * rng.gauss()), static_cast<float> (level * rng.in (0.8, 1.0)) });
        }
        if (rng.below (3) == 0) for (double e = t + rng.in (0.03, 0.4); t < e; t += kFrame) p.push_back ({ t, -1.0f, static_cast<float> (rng.in (0.0, 0.01)) });
    }
    SungTake take;
    add (take, p);
    return take;
}

void testStore()
{
    std::printf ("store\n");
    Rng rng (5);
    auto take = randomSinging (rng, 600.0);
    add (take, points (-3.0, 50, 48.123f, 3.0f));
    add (take, points (7000.0, 50, -1.0f, 0.0f));
    const auto data = take.save();
    std::printf ("  10 minutes of singing: %.0f KB\n", static_cast<double> (data.size()) / 1024.0);
    check (data.size() < 300 * 1024, "10 minutes stay small");

    SungTake back;
    check (back.load (data.data(), data.size()), "load what was saved");
    double worstPitch = 0, worstLevel = 0;
    int frames = 0;
    take.visit (take.extent(), [&] (double t, SungTake::Frame f)
    {
        const auto g = back.at (t);
        ++frames;
        check (back.recordedAt (t) && (f.midi < 0) == (g.midi < 0), "round trip: frames and voicing");
        worstPitch = std::max (worstPitch, std::abs (static_cast<double> (f.midi - g.midi)));
        if (f.level > 1e-4f) worstLevel = std::max (worstLevel, std::abs (20.0 * std::log10 (static_cast<double> (f.level / g.level))));
    });
    check (frames == countFrames (back) && worstPitch < 0.0051 && worstLevel < 0.51, "round trip: 1 cent, 1 dB");
    check (back.save() == data, "saving again gives the same bytes");

    SungTake none, loaded = back;
    const auto empty = none.save();
    check (loaded.load (empty.data(), empty.size()) && loaded.empty(), "an empty take round trips");
    check (! back.load (nullptr, 0) && back.empty(), "no data");

    // A known file: the format must not change by accident or by platform.
    SungTake small;
    const SungPoint p[] = { { 1.0, 60.0f, 0.5f }, { 1.005, 60.5f, 0.5f }, { 1.01, -1.0f, 0.0f } };
    small.add (p, 3);
    const std::vector<std::uint8_t> known { 'O', 'V', 't', 'k', 1, 1, 0x90, 3, 3, 0, 2, 0xe0, 0x5d, 0x64, 1, 0xff, 0x75, 0x0f, 0x00 };
    auto bytes = small.save();
    const bool same = bytes.size() == known.size() + 4 && std::equal (known.begin(), known.end(), bytes.begin());
    if (! check (same, "stored bytes")) { for (auto b : bytes) std::printf (" %02x", b); std::printf ("\n"); }

    // Fuzz: cut off, flipped, with a valid checksum again.
    auto source = randomSinging (rng, 4.0);
    add (source, points (20.0, 100, 55.0f));
    const auto good = source.save();
    int accepted = 0;
    const auto survives = [&] (std::vector<std::uint8_t> d, bool genuine)
    {
        std::vector<std::uint8_t> exact (d);                     // exact size, so that the sanitizer sees any read beyond
        exact.shrink_to_fit();
        SungTake x;
        add (x, points (0.0, 5, 60.0f));
        const bool ok = x.load (exact.data(), exact.size());
        if (! ok) { check (x.empty(), "damaged data leaves the take empty"); return; }
        check (genuine, "damage is noticed");
        ++accepted;
        x.visit ({ -1e9, 1e9 }, [&] (double, SungTake::Frame f) { check (std::isfinite (f.midi) && f.midi <= 128.0f && f.level >= 0.0f && f.level < 32.0f, "loaded values are sane"); });
        check (countFrames (x) <= static_cast<int> (SungTake::maxSeconds / kFrame + 0.5), "loaded size is bounded");
        if (accepted % 50 == 0) (void) findNotes (x, x.extent());
    };
    for (size_t n = 0; n < good.size(); n += 1 + good.size() / 700)
    {
        std::vector<std::uint8_t> d (good.begin(), good.begin() + static_cast<std::ptrdiff_t> (n));
        survives (d, false);
        sign (d);
        survives (d, true);
    }
    for (int i = 0; i < 20000; ++i)
    {
        auto d = rng.below (2) != 0 ? good : bytes;
        for (int k = 1 + rng.below (4); k > 0; --k) d[static_cast<size_t> (rng.below (rng.below (3) != 0 ? 40 : static_cast<int> (d.size())) % static_cast<int> (d.size()))] = static_cast<std::uint8_t> (rng.below (4) == 0 ? 255 : rng.bits());
        if (rng.below (8) == 0) d.resize (static_cast<size_t> (rng.below (static_cast<int> (d.size()))));
        if (i % 10 == 0) { if (d != good && d != bytes) survives (d, false); }
        sign (d);
        survives (d, true);
    }
    for (int i = 0; i < 20000; ++i)                              // noise behind a valid head
    {
        std::vector<std::uint8_t> d { 'O', 'V', 't', 'k', 1, static_cast<std::uint8_t> (rng.below (4)) };
        for (int k = rng.below (60); k > 0; --k) d.push_back (static_cast<std::uint8_t> (rng.below (3) != 0 ? rng.below (8) : rng.bits()));
        d.resize (d.size() + 4);
        sign (d);
        survives (d, true);
    }
    std::printf ("  fuzz: %d damaged files with a valid checksum were readable\n", accepted);
}

//------------------------------------------------------------------------------------------------------------------------------------
Note note (std::uint32_t id, double start, double end, float sung, NoteMode mode = NoteMode::automatic, float target = 0.0f)
{
    Note n;
    n.id = id; n.start = start; n.end = end; n.sung = sung; n.mode = mode; n.target = target;
    return n;
}
bool same (const Note& a, const Note& b)
{
    return a.id == b.id && a.start == b.start && a.end == b.end && a.sung == b.sung && a.mode == b.mode && a.target == b.target && a.retuneMs == b.retuneMs && a.vibrato == b.vibrato;
}
bool same (const NoteList& a, const NoteList& b) { return a.size() == b.size() && std::equal (a.begin(), a.end(), b.begin(), [] (const Note& x, const Note& y) { return same (x, y); }); }
bool sameEdit (const Note& a, const Note& b) { return a.mode == b.mode && a.target == b.target && a.retuneMs == b.retuneMs && a.vibrato == b.vibrato; }
bool edited (const Note& n) { return n.mode != NoteMode::automatic || n.retuneMs >= 0 || n.vibrato != 0; }

bool valid (const NoteList& list, std::uint32_t nextId)
{
    std::set<std::uint32_t> ids;
    bool ok = true;
    for (size_t i = 0; i < list.size(); ++i)
    {
        const auto& n = list[i];
        ok = ok && n.end > n.start && n.id != 0 && n.id < nextId && ids.insert (n.id).second && std::isfinite (n.sung);
        if (i > 0) ok = ok && list[i - 1].end <= n.start;
    }
    return ok;
}

NoteList randomNotes (Rng& rng, double from, double to, std::uint32_t* nextId, bool edits)
{
    NoteList list;
    for (double t = from + rng.in (0, 0.3); t < to - 0.07;)
    {
        auto n = note (nextId != nullptr ? (*nextId)++ : 0, t, std::min (to, t + rng.in (0.06, 0.8)), static_cast<float> (rng.in (50, 70)));
        if (edits && rng.below (2) == 0)
        {
            n.mode = static_cast<NoteMode> (rng.below (3));
            n.target = static_cast<float> (rng.in (50, 70));
            if (rng.below (2) == 0) n.retuneMs = static_cast<float> (rng.in (0, 400));
            if (rng.below (3) == 0) n.vibrato = static_cast<float> (rng.in (-1, 1));
        }
        list.push_back (n);
        t = n.end + (rng.below (2) == 0 ? 0.0 : rng.in (0.0, 0.3));
    }
    return list;
}

void testEdits()
{
    std::printf ("edits\n");
    SungTake take;
    add (take, points (0.0, 100, 60.0f));
    add (take, points (0.5, 100, 64.0f));
    add (take, points (1.0, 200, -1.0f));

    {   // split and join
        NoteList l { note (1, 0.0, 1.0, 60.0f, NoteMode::fixed, 62.0f) };
        std::uint32_t next = 2;
        const auto before = l;
        check (! splitNote (l, 9, 0.5, take, next) && ! splitNote (l, 0, 0.5, take, next) && ! splitNote (l, 1, 0.02, take, next) && ! splitNote (l, 1, 0.98, take, next)
               && ! splitNote (l, 1, 1.5, take, next) && ! splitNote (l, 1, kNaN, take, next) && same (l, before) && next == 2, "split: nonsense changes nothing");
        check (splitNote (l, 1, 0.5, take, next) && l.size() == 2 && valid (l, next) && l[0].id == 1 && l[1].id == 2 && l[0].end == 0.5 && l[1].start == 0.5, "split");
        check (near (l[0].sung, 60, 0.01) && near (l[1].sung, 64, 0.01) && sameEdit (l[0], before[0]) && sameEdit (l[1], before[0]), "split: new centres, same edit");
        l[1].target = 65.0f;
        const auto two = l;
        check (! joinNotes (l, 1, 1, take) && ! joinNotes (l, 1, 7, take) && ! joinNotes (l, 0, 1, take) && same (l, two), "join: nonsense changes nothing");
        check (moveBoundary (l, 1, false, 0.3, take) && l[0].end == 0.3 && l[1].start == 0.3, "the shared edge of two notes moves both");
        check (joinNotes (l, 1, 2, take) && l.size() == 1 && l[0].start == 0.0 && l[0].end == 1.0 && l[0].id == 1 && l[0].target == 65.0f, "join keeps the edit of the longer one");
        NoteList three { note (1, 0, 0.2, 60), note (2, 0.3, 0.5, 60), note (3, 0.5, 0.9, 64) };
        check (! joinNotes (three, 1, 3, take) && joinNotes (three, 3, 2, take) && three.size() == 2 && three[1].start == 0.3 && three[1].end == 0.9 && near (three[1].sung, 64, 0.05), "join in any order, neighbours only");
        NoteList unvoiced { note (1, 1.1, 1.9, 61.5f) };
        std::uint32_t n2 = 0;                                    // a wrong counter must not produce a double id
        check (splitNote (unvoiced, 1, 1.5, take, n2) && unvoiced[1].id == 2 && unvoiced[1].sung == 61.5f, "split without pitch keeps the old centre");
    }
    {   // edges
        NoteList l { note (1, 0.1, 0.3, 60), note (2, 0.4, 0.6, 60), note (3, 0.6, 0.9, 64) };
        const auto before = l;
        check (! moveBoundary (l, 2, true, kNaN, take) && ! moveBoundary (l, 8, true, 0.2, take) && ! moveBoundary (l, 2, true, 0.4, take) && same (l, before), "move: nonsense changes nothing");
        check (moveBoundary (l, 2, true, 0.35, take) && l[0].end == 0.3 && l[1].start == 0.35, "move into a gap leaves the neighbour alone");
        check (moveBoundary (l, 2, true, 0.2, take) && l[0].end == 0.2 && l[1].start == 0.2, "a neighbour gives way when it is reached");
        check (moveBoundary (l, 2, true, -5.0, take) && near (l[0].end - l[0].start, 0.03, 1e-9) && l[1].start == l[0].end, "but keeps 30 ms");
        check (moveBoundary (l, 2, true, 5.0, take) && near (l[1].end - l[1].start, 0.03, 1e-9), "and so does the note itself");
        check (moveBoundary (l, 3, false, kInf, take) && std::isfinite (l[2].end), "an infinite edge is limited");
    }
    {   // re-recording
        std::uint32_t next = 10;
        const NoteList old { note (1, 0.0, 1.0, 60, NoteMode::fixed, 62), note (2, 1.0, 2.0, 64, NoteMode::fixed, 65), note (3, 2.0, 3.0, 60), note (4, 3.5, 4.5, 60, NoteMode::asSung) };
        auto l = mergeNotes (old, { note (0, 1.05, 1.95, 64.2f), note (0, 2.1, 2.9, 61) }, { 1.0, 3.0 }, next);
        check (valid (l, next) && l.size() == 4 && same (l[0], old[0]) && same (l[3], old[3]) && l[1].target == 65 && l[1].sung == 64.2f && ! edited (l[2]) && l[1].id == 10 && next == 12, "merge: the edit goes to the new note");
        l = mergeNotes (old, {}, { 0.4, 0.6 }, next);
        check (valid (l, next) && l.size() == 5 && l[0].id == 1 && l[0].end == 0.4 && l[1].start == 0.6 && l[1].end == 1.0 && sameEdit (l[1], old[0]), "merge: silence in the middle of a note");
        l = mergeNotes (old, { note (0, 1.0, 1.5, 64), note (0, 1.5, 2.0, 64.3f) }, { 1.0, 2.0 }, next);
        check (l.size() == 5 && l[1].target == 65 && l[2].target == 65, "merge: both halves of an edited note keep the edit");
        l = mergeNotes (old, { note (0, 1.0, 1.7, 64), note (0, 1.7, 2.0, 69) }, { 1.0, 2.0 }, next);
        check (l.size() == 5 && l[1].target == 65 && ! edited (l[2]), "merge: another pitch does not get the edit as well");
        l = mergeNotes (old, { note (0, 1.0, 2.0, 64) }, { 1.0, 1.0 }, next);
        check (same (l, old) && same (mergeNotes (old, {}, { kNaN, 2.0 }, next), old), "merge: empty range");
        l = mergeNotes (old, { note (0, 1.01, 2.0, 64) }, { 1.01, 2.0 }, next);
        check (l.size() == 4 && l[1].id >= 10 && l[1].target == 65, "merge: no splinters");
        // The same song again, as when Record stays armed
        std::uint32_t n = 5;
        auto fresh = old;
        for (auto& f : fresh) f = note (0, f.start, f.end, f.sung);
        l = mergeNotes (old, fresh, { 0.0, 5.0 }, n);
        bool all = l.size() == old.size();
        for (size_t i = 0; all && i < l.size(); ++i) all = sameEdit (l[i], old[i]);
        check (all, "merge: the same recording again keeps every edit");
    }

    {   // cut by hand, and recording again
        NoteList l { note (1, 0.0, 0.5, 60), note (2, 0.5, 1.0, 64) };
        std::uint32_t next = 3;
        check (! isTouched (l[0]) && moveBoundary (l, 1, false, 0.45, take) && l[0].byHand && l[1].byHand, "a shared edge moved: both are cut by hand");
        l = { note (1, 0.0, 0.5, 60), note (2, 0.5, 1.0, 64), note (3, 1.0, 1.5, 64) };
        check (joinNotes (l, 1, 2, take) && l[0].byHand && ! l[1].byHand && splitNote (l, 3, 1.2, take, next = 4) && l[1].byHand && l[2].byHand, "joined and split: cut by hand");

        // 60 | 64 | rest | 62, a second each
        SungTake old, again, other;
        for (auto* t : { &old, &again }) { add (*t, points (0.0, 200, 60.0f)); add (*t, points (1.0, 200, 64.0f)); add (*t, points (3.0, 200, 62.0f)); }
        other = again;
        add (other, points (1.0, 200, 67.0f));
        const SungTake::Range all { 0.0, 4.0 };
        check (compareSung ({ 0, 1 }, old, again) == SungAgain::same && compareSung ({ 1, 2 }, old, other) == SungAgain::other && compareSung ({ 2, 3 }, old, again) == SungAgain::silent
               && compareSung ({ 0, 1 }, old, {}) == SungAgain::silent && compareSung ({ 2.5, 3.5 }, {}, old) == SungAgain::other && compareSung ({ 1, 1 }, old, old) == SungAgain::silent, "compare");
        const NoteList cut { note (0, 0, 1, 60), note (0, 1, 2, 64), note (0, 3, 4, 62) };
        NoteList mine { note (1, 0, 1, 60), note (2, 1, 2, 64), note (3, 3, 4, 62) };
        next = 4;
        check (splitNote (mine, 1, 0.4, old, next) && moveBoundary (mine, 3, true, 3.3, old) && joinNotes (mine, 4, 2, old), "edits");
        mine[0].mode = NoteMode::fixed; mine[0].target = 55;
        mine[1].retuneMs = 5;
        auto r = mergeRecording (mine, old, cut, again, all, all, next);
        check (r.size() == mine.size() && std::equal (r.begin(), r.end(), mine.begin(), [] (const Note& a, const Note& b) { return same (a, b) && a.byHand == b.byHand; }), "the same again: nothing changes, holes stay holes");
        r = mergeRecording (mine, old, {}, {}, all, all, next);
        check (r.size() == mine.size() && same (r[1], mine[1]), "no voice: nothing changes");
        r = mergeRecording ({ note (1, 0, 1, 60) }, old, {}, {}, all, all, next);
        check (r.empty(), "no voice: notes nobody touched go");
        r = mergeRecording (mine, old, { note (0, 0, 1, 60), note (0, 1, 2, 67), note (0, 3, 4, 62) }, other, all, all, next);
        check (valid (r, next) && r.size() == 4 && same (r[0], mine[0]) && same (r[3], mine[2]) && ! r[2].byHand && r[2].sung == 67.0f && r[1].start == 0.4, "only what differs is cut anew");
    }
    {   // erasing and moving a take
        SungTake t;
        add (t, points (0.0, 200, 60.0f));
        add (t, points (2.0, 200, 61.0f));
        auto u = t;
        u.erase ({ 0.5, 2.5 });
        check (countFrames (u) == 200 && u.recordedAt (0.495) && ! u.recordedAt (0.5) && ! u.recordedAt (2.495) && u.recordedAt (2.5) && near (u.seconds(), 1.0, 1e-9), "erase");
        u = t;
        u.erase ({ 0.2, 0.3 });
        check (countFrames (u) == 380 && u.recordedAt (0.195) && ! u.recordedAt (0.2) && ! u.recordedAt (0.295) && u.recordedAt (0.3) && u.at (2.5).midi == 61.0f, "erase inside");
        u.erase ({ -kInf, kInf });
        check (u.empty() && u.seconds() == 0.0, "erase everything");
        u.erase ({ 0, 1 });
        u = t;
        u.erase ({ kNaN, 1 }); u.erase ({ 1, 1 }); u.shift (kNaN); u.shift (1e9);
        check (countFrames (u) == 400 && u.at (0.5).midi == 60.0f, "nonsense changes nothing");
        u.shift (1.5);
        check (countFrames (u) == 400 && ! u.recordedAt (1.495) && u.at (1.5).midi == 60.0f && u.at (3.5).midi == 61.0f, "shift");
        SungTake back;
        const auto bytes = u.save();
        check (back.load (bytes.data(), bytes.size()) && countFrames (back) == 400, "store what was moved");
    }

    // Properties, with random lists
    Rng rng (11);
    for (int round = 0; round < 20000; ++round)
    {
        std::uint32_t next = 1;
        auto list = randomNotes (rng, 0.0, 6.0, &next, true);
        const auto before = list;
        const double a = rng.below (3) == 0 && ! list.empty() ? list[static_cast<size_t> (rng.below (static_cast<int> (list.size())))].start : rng.in (-1, 7);
        const double b = rng.below (3) == 0 && ! list.empty() ? list[static_cast<size_t> (rng.below (static_cast<int> (list.size())))].end : a + rng.in (0, 4);
        const auto fresh = randomNotes (rng, a - (round % 7 == 0 ? 0.5 : 0.0), b, nullptr, false);
        if (round % 11 == 0) next = static_cast<std::uint32_t> (rng.below (5));
        const auto merged = mergeNotes (list, fresh, { a, b }, next);
        check (valid (merged, next), "merge: sorted, no overlap, ids unique");
        {
            auto after = next;
            const SungTake none;
            const auto again = mergeRecording (list, take, fresh, round % 2 == 0 ? take : none, { a, b }, { a, b }, after);
            check (valid (again, after), "merge again: sorted, no overlap, ids unique");
            for (const auto& o : before)
                if (round % 2 != 0 && isTouched (o)) check (std::any_of (again.begin(), again.end(), [&] (const Note& n) { return same (n, o); }), "merge again: without a voice every edit stays");
        }
        if (b > a)
            for (const auto& o : before)
            {
                if (o.end <= a || o.start >= b) { check (std::any_of (merged.begin(), merged.end(), [&] (const Note& n) { return same (n, o); }), "merge: outside nothing changes"); continue; }
                for (const auto& part : { std::array { o.start, a }, std::array { b, o.end } })
                    if (part[1] - part[0] >= 0.0301)
                        check (std::any_of (merged.begin(), merged.end(), [&] (const Note& n) { return n.start == part[0] && n.end == part[1] && sameEdit (n, o); }), "merge: what sticks out keeps its edit");
            }

        for (int k = 0; k < 12 && ! list.empty(); ++k)
        {
            const auto was = list;
            const auto i = static_cast<size_t> (rng.below (static_cast<int> (list.size())));
            const auto id = list[i].id;
            bool did = false;
            switch (rng.below (4))
            {
                case 0: did = splitNote (list, id, rng.in (list[i].start - 0.05, list[i].end + 0.05), take, next); check (list.size() == was.size() + (did ? 1 : 0), "split: one more"); break;
                case 1: did = joinNotes (list, id, list[static_cast<size_t> (rng.below (static_cast<int> (list.size())))].id, take); check (list.size() == was.size() - (did ? 1 : 0), "join: one less"); break;
                default: did = moveBoundary (list, id, rng.below (2) == 0, rng.in (-1, 7), take); check (list.size() == was.size(), "move: same number"); break;
            }
            if (! did) check (same (list, was), "false = unchanged");
            check (valid (list, std::max (next, 1000000u)) && list.size() + 2 > was.size(), "edits: sorted, no overlap, ids unique");
            for (const auto& n : list) check (n.end - n.start >= 0.03 - 1e-9, "edits: at least 30 ms");
        }
    }

    // What a session file may bring
    const auto junk = [&] () -> double { switch (rng.below (9)) { case 0: return kNaN; case 1: return kInf; case 2: return -1e200; default: return rng.in (-5, 5); } };
    for (int round = 0; round < 20000; ++round)
    {
        NoteList l;
        for (int i = rng.below (12); i > 0; --i)
        {
            Note n;
            n.id = rng.below (6) == 0 ? 0xffffffffu : static_cast<std::uint32_t> (rng.below (6));
            n.start = junk(); n.end = junk();
            n.sung = static_cast<float> (junk() * 40); n.target = static_cast<float> (junk() * 40); n.retuneMs = static_cast<float> (junk() * 200); n.vibrato = static_cast<float> (junk());
            n.mode = static_cast<NoteMode> (rng.below (5));
            l.push_back (n);
        }
        std::uint32_t next = rng.below (5) == 0 ? 0xffffffffu : static_cast<std::uint32_t> (rng.below (4));
        sanitise (l, next);
        check (valid (l, next), "sanitise: valid list");
        for (const auto& n : l)
            check (n.sung >= 0 && n.sung <= 127 && n.target >= 0 && n.target <= 127 && (n.retuneMs == -1.0f || (n.retuneMs >= 0 && n.retuneMs <= 400))
                   && n.vibrato >= -1 && n.vibrato <= 1 && static_cast<int> (n.mode) <= 2, "sanitise: values in range");
        const auto once = l;
        sanitise (l, next);
        check (same (l, once), "sanitise: a good list stays as it is");
    }
}

//------------------------------------------------------------------------------------------------------------------------------------
void testMap()
{
    std::printf ("map\n");
    Rng rng (17);
    int hint = 5;
    check (NoteMap().empty() && NoteMap().at (1.0, hint) == nullptr, "empty map");
    for (int round = 0; round < 300; ++round)
    {
        std::uint32_t next = 1;
        const auto list = randomNotes (rng, 0.0, 20.0, &next, true);
        const NoteMap map (list);
        check (map.empty() == std::none_of (list.begin(), list.end(), edited), "only edited notes are kept");
        double t = 0.0;
        int cursor = 0;
        for (int k = 0; k < 2000; ++k)
        {
            switch (rng.below (12))
            {
                case 0: t = rng.in (-1, 21); break;
                case 1: cursor = rng.below (2) == 0 ? static_cast<int> (rng.bits()) : rng.below (2) == 0 ? INT_MAX : INT_MIN; break;
                case 2: { const auto& n = list[static_cast<size_t> (rng.below (static_cast<int> (list.size())))]; t = rng.below (2) == 0 ? n.start : n.end; break; }
                default: t += rng.in (0, 0.02);
            }
            const Note* want = nullptr;
            for (const auto& n : list) if (edited (n) && t >= n.start && t < n.end) want = &n;
            const long a = allocations;
            const Note* got = map.at (t, cursor);
            check (a == allocations, "at() does not allocate");
            check ((got == nullptr) == (want == nullptr) && (got == nullptr || same (*got, *want)), "at() against a plain search");
        }
        for (double x : { kNaN, kInf, -kInf }) check (map.at (x, cursor) == nullptr, "at() with garbage");
    }

    std::uint32_t next = 1;
    const NoteMap big (randomNotes (rng, 0.0, 5000.0, &next, true));
    long found = 0;
    int cursor = 0;
    constexpr int calls = 5000000;
    const double ms = millisecondsOf ([&] { for (int i = 0; i < calls; ++i) found += big.at (i * 0.001, cursor) != nullptr ? 1 : 0; });
    std::printf ("  at(): %.1f ns per call in order, %ld hits\n", ms * 1e6 / calls, found);
    if (! sanitized) check (ms * 1e6 / calls < 200.0, "at() is cheap");
}

//------------------------------------------------------------------------------------------------------------------------------------
// Curves without audio: exact control over what the detector might deliver.
struct Curve
{
    std::vector<SungPoint> p;
    Rng rng { 23 };
    double cents = 0.05;                                         // jitter in semitones

    // `f`: pitch over 0..1 of the part
    Curve& part (double seconds, const std::function<double (double)>& f, double level = 0.3)
    {
        const int n = static_cast<int> (std::lround (seconds / kFrame));
        for (int i = 0; i < n; ++i) p.push_back ({ static_cast<double> (p.size()) * kFrame, static_cast<float> (f ((i + 0.5) / n) + cents * rng.gauss()), static_cast<float> (level * rng.in (0.85, 1.0)) });
        return *this;
    }
    Curve& hold (double seconds, double midi, double level = 0.3)    { return part (seconds, [midi] (double) { return midi; }, level); }
    Curve& slide (double seconds, double a, double b, double level = 0.3) { return part (seconds, [=] (double x) { return a + (b - a) * (0.5 - 0.5 * std::cos (kPi * x)); }, level); }
    Curve& vibrato (double seconds, double midi, double depth, double hz) { return part (seconds, [=] (double x) { return midi + depth * std::sin (2 * kPi * hz * x * seconds); }); }
    Curve& rest (double seconds, double level = 0.001)
    {
        for (int n = static_cast<int> (std::lround (seconds / kFrame)); n > 0; --n) p.push_back ({ static_cast<double> (p.size()) * kFrame, -1.0f, static_cast<float> (level) });
        return *this;
    }
    // Changes what is there already.
    Curve& dropout (double at, double seconds, double level = -1.0)  { return change (at, seconds, [&] (SungPoint& x) { x.midi = -1.0f; if (level >= 0) x.level = static_cast<float> (level); }); }
    Curve& octave (double at, double seconds, float by)              { return change (at, seconds, [&] (SungPoint& x) { x.midi += by; }); }
    Curve& dip (double at, double seconds, double db)                { return change (at, seconds, [&] (SungPoint& x) { const double k = std::sin (kPi * (x.time - at + 0.5 * kFrame) / seconds); x.level *= static_cast<float> (std::pow (10.0, -db * std::max (0.0, k) / 20.0)); }); }
    Curve& change (double at, double seconds, const std::function<void (SungPoint&)>& f) { for (auto& x : p) if (x.time >= at - 1e-9 && x.time < at + seconds - 1e-9) f (x); return *this; }

    NoteList cut() const { SungTake t; t.add (p.data(), static_cast<int> (p.size())); return findNotes (t, t.extent()); }
};

struct Expected { double start, end, sung; };

bool expect (const char* what, const NoteList& got, const std::vector<Expected>& want, double onset = 0.03, double pitch = 0.25)
{
    bool ok = got.size() == want.size();
    for (size_t i = 0; ok && i < got.size(); ++i)
        ok = near (got[i].start, want[i].start, onset) && near (got[i].end, want[i].end, 0.05) && near (got[i].sung, want[i].sung, pitch) && got[i].id == 0 && ! edited (got[i]);
    check (ok, what);
    if (! ok)
    {
        std::printf ("        got:");
        for (const auto& n : got) std::printf (" [%.3f %.3f %.2f]", n.start, n.end, static_cast<double> (n.sung));
        std::printf ("\n       want:");
        for (const auto& n : want) std::printf (" [%.3f %.3f %.2f]", n.start, n.end, n.sung);
        std::printf ("\n");
    }
    return ok;
}

void testCut()
{
    std::printf ("cut\n");
    check (findNotes (SungTake(), { 0, 10 }).empty() && Curve().rest (2).cut().empty(), "silence has no notes");
    expect ("one note", Curve().rest (0.2).hold (0.5, 60).rest (0.2).cut(), { { 0.2, 0.7, 60 } });
    expect ("legato steps", Curve().hold (0.3, 60).slide (0.04, 60, 62).hold (0.3, 62).slide (0.04, 62, 61).hold (0.3, 61).cut(), { { 0, 0.31, 60 }, { 0.31, 0.65, 62 }, { 0.65, 0.98, 61 } });
    expect ("a slide belongs to the note it leads to", Curve().hold (0.4, 60).slide (0.12, 60, 65).hold (0.4, 65).cut(), { { 0, 0.43, 60 }, { 0.43, 0.92, 65 } });
    expect ("scoop at the start", Curve().slide (0.12, 56.5, 60).hold (0.4, 60).cut(), { { 0, 0.52, 60 } });
    expect ("fall at the end", Curve().hold (0.4, 60).slide (0.12, 60, 56).cut(), { { 0, 0.52, 60 } });
    expect ("rest between equal pitches", Curve().hold (0.3, 60).rest (0.1).hold (0.3, 60).cut(), { { 0, 0.3, 60 }, { 0.4, 0.7, 60 } });
    expect ("short unvoiced consonant", Curve().hold (0.3, 60).rest (0.05, 0.1).hold (0.3, 60).cut(), { { 0, 0.3, 60 }, { 0.35, 0.65, 60 } });
    expect ("level dip on the same pitch", Curve().hold (0.6, 60).dip (0.27, 0.06, 14).cut(), { { 0, 0.3, 60 }, { 0.3, 0.6, 60 } });
    expect ("dropout with a stop consonant", Curve().hold (0.6, 60).dropout (0.3, 0.03, 0.01).cut(), { { 0, 0.3, 60 }, { 0.33, 0.6, 60 } });
    expect ("swell without a new syllable", Curve().hold (1.2, 60).dip (0.2, 0.8, 5).cut(), { { 0, 1.2, 60 } });
    for (double gap : { 0.005, 0.01, 0.02, 0.03 }) expect ("dropouts do not cut", Curve().hold (0.8, 60).dropout (0.2, gap).dropout (0.5, gap).cut(), { { 0, 0.8, 60 } });
    for (double length : { 0.005, 0.02, 0.05, 0.1 })
        for (float by : { -12.0f, 12.0f })
        {
            expect ("octave glitches do not cut", Curve().hold (0.9, 60).octave (0.2, length, by).octave (0.6, length, by).cut(), { { 0, 0.9, 60 } });
            if (length < 0.06) expect ("octave glitch at the edges", Curve().rest (0.1).hold (0.6, 60).rest (0.1).octave (0.1, length, by).octave (0.7 - length, length, by).cut(), { { 0.1, 0.7, 60 } });
        }
    expect ("dropout and octave glitch together", Curve().hold (0.8, 60).octave (0.3, 0.04, -12).dropout (0.32, 0.01).cut(), { { 0, 0.8, 60 } });
    expect ("a real octave", Curve().hold (0.4, 55).hold (0.4, 67).cut(), { { 0, 0.4, 55 }, { 0.4, 0.8, 67 } });
    expect ("crumbs in noise", Curve().rest (0.3).hold (0.02, 70, 0.002).rest (0.2).hold (0.4, 60).rest (0.2).hold (0.03, 50, 0.002).rest (0.2).cut(), { { 0.52, 0.92, 60 } });
    expect ("hum far below the voice", Curve().hold (0.5, 60).rest (0.2).hold (0.5, 43, 0.004).rest (0.2).hold (0.5, 60).cut(), { { 0, 0.5, 60 }, { 1.4, 1.9, 60 } });
    expect ("a word that slides down", Curve().part (0.45, [] (double x) { return 50 - 5 * x; }).cut(), { { 0, 0.45, 47.5 } }, 0.03, 0.8);
    expect ("speech melody", Curve().part (0.5, [] (double x) { return 50 + 1.2 * std::sin (kPi * x); }).cut(), { { 0, 0.5, 50.9 } }, 0.03, 0.4);

    // Vibrato: one note around its centre, whatever its phase.
    int cuts = 0, runs = 0;
    double off = 0.0;
    for (double hz : { 4.5, 5.5, 6.5, 7.5 })
        for (double depth : { 0.3, 0.6, 1.0, 1.4 })
            for (double seconds : { 0.4, 0.77, 1.5, 3.0 })
                for (double sign : { -1.0, 1.0 })
                {
                    const auto n = Curve().hold (0.1, 60).vibrato (seconds, 60, sign * depth, hz).cut();
                    ++runs;
                    if (n.size() != 1) { ++cuts; if (depth <= 1.0) std::printf ("  vibrato %.1f Hz +-%.1f, %.2f s: %zu notes\n", hz, depth, seconds, n.size()); }
                    else off = std::max (off, std::abs (static_cast<double> (n[0].sung) - 60.0));
                }
    std::printf ("  vibrato: %d of %d cut wrongly, centre off by at most %.2f\n", cuts, runs, off);
    check (cuts == 0 && off < 0.25, "vibrato stays one note");

    // Semitone and whole-tone runs of 125 ms (sixteenths at 120 bpm)
    Curve run;
    std::vector<Expected> steps;
    const double scale[] = { 60, 62, 64, 65, 67, 65, 64, 62, 60 };
    for (int i = 0; i < 9; ++i)
    {
        if (i > 0) run.slide (0.025, scale[i - 1], scale[i]);
        run.hold (i > 0 ? 0.1 : 0.125, scale[i]);
        steps.push_back ({ i * 0.125, (i + 1) * 0.125, scale[i] });
    }
    expect ("sixteenth notes", run.cut(), steps, 0.03, 0.4);

    // Whatever the curve: valid notes inside the range, never below 60 ms unless the range cuts them, the same after storing.
    Rng rng (31);
    for (int round = 0; round < 300; ++round)
    {
        SungTake t;
        if (round % 3 == 0) t = randomSinging (rng, 6.0, rng.in (-2, 2));
        else
        {
            std::vector<SungPoint> p;
            for (int i = 0; i < 1200; ++i)
                if (rng.below (round % 3 == 1 ? 40 : 4000) != 0) p.push_back ({ i * kFrame, rng.below (3) == 0 ? -1.0f : static_cast<float> (rng.in (0, 127.9)), static_cast<float> (rng.uni() * rng.uni()) });
            add (t, p);
        }
        const double a = rng.in (-3, 3);
        const SungTake::Range r { a, a + rng.in (0, 5) };
        const auto notes = findNotes (t, r);
        for (size_t i = 0; i < notes.size(); ++i)
            check (notes[i].start >= r.start && notes[i].end <= r.end && notes[i].end > notes[i].start && (i == 0 || notes[i].start >= notes[i - 1].end) && notes[i].sung >= 0 && notes[i].sung < 128, "any curve: valid notes inside the range");
        SungTake u;
        const auto data = t.save();
        check (u.load (data.data(), data.size()), "store and load");
        if (round % 3 == 0) check (std::abs (static_cast<int> (findNotes (u, u.extent()).size()) - static_cast<int> (findNotes (t, t.extent()).size())) <= 1, "practically the same notes after loading");
    }
}

//------------------------------------------------------------------------------------------------------------------------------------
// A voice: glottal pulses with jitter and shimmer through formants, breath noise, consonants; through the real detector.
struct Syllable { double start, length, midi; bool consonant; };

std::vector<float> sing (const std::vector<Syllable>& song, double fs, double seconds, Rng& rng, double vibrato, double scoop)
{
    std::vector<float> out (static_cast<size_t> (seconds * fs), 0.0f);
    struct Formant { double hz, width, gain, a = 0, b = 0, y1 = 0, y2 = 0; };
    std::array<Formant, 4> formants { { { 650, 80, 1.0 }, { 1150, 100, 0.6 }, { 2600, 140, 0.35 }, { 3400, 200, 0.2 } } };
    for (auto& f : formants) { const double r = std::exp (-kPi * f.width / fs); f.a = 2 * r * std::cos (2 * kPi * f.hz / fs); f.b = -r * r; f.gain *= 1 - r; }
    double phase = 0, period = 1, shimmer = 1, midi = song.front().midi, env = 0;
    for (size_t i = 0; i < out.size(); ++i)
    {
        const double t = static_cast<double> (i) / fs;
        const Syllable* now = nullptr;
        for (const auto& s : song) if (t >= s.start && t < s.start + s.length) now = &s;
        double excitation = 0;
        if (now != nullptr)
        {
            const double u = t - now->start;
            const double goal = now->midi + (u < 0.1 && now->consonant ? -scoop * (1 - u / 0.1) : 0.0) + (now->length > 0.35 && u > 0.15 ? vibrato * std::sin (2 * kPi * 5.7 * (u - 0.15)) : 0.0);
            midi += (goal - midi) * (1 - std::exp (-1 / (0.012 * fs)));
            const bool closed = now->consonant && u < 0.045;     // stop or fricative before the vowel
            env += ((closed ? 0.0 : 1.0) - env) * (1 - std::exp (-1 / (0.006 * fs)));
            if (closed) excitation += 0.02 * rng.gauss();
            phase += 440 * std::exp2 ((midi - 69) / 12) / fs * period;
            if (phase >= 1) { phase -= 1; period = 1 + 0.006 * rng.gauss(); shimmer = 1 + 0.05 * rng.gauss(); }
        }
        else env += (0 - env) * (1 - std::exp (-1 / (0.02 * fs)));
        const double open = phase < 0.6 ? 3 * phase / 0.6 * phase / 0.6 * (1 - phase / 0.6) : 0, slope = open * shimmer * env;
        excitation += slope + 0.01 * env * rng.gauss() + 0.0002 * rng.gauss();
        double y = 0;
        for (auto& f : formants) { const double v = excitation * f.gain + f.a * f.y1 + f.b * f.y2; f.y2 = f.y1; f.y1 = v; y += v; }
        out[i] = static_cast<float> (0.5 * y);
    }
    return out;
}

SungTake listen (const std::vector<float>& x, double fs, VoiceType voice)
{
    PitchDetector d;
    d.prepare (fs);
    d.setVoiceType (voice);
    d.setTracking (0.5f);
    std::vector<SungPoint> p;
    const int lag = d.lagSamples();
    double next = 0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        d.pushSample (x[i]);
        if (static_cast<double> (i) < next) continue;
        next += kFrame * fs;
        float peak = 0;
        const size_t centre = i >= static_cast<size_t> (lag) ? i - static_cast<size_t> (lag) : 0, half = static_cast<size_t> (0.0025 * fs);
        for (size_t j = centre > half ? centre - half : 0; j < centre + half && j < x.size(); ++j) peak = std::max (peak, std::abs (x[j]));
        const auto& e = d.latest();
        p.push_back ({ (static_cast<double> (i) - lag) / fs, e.voiced ? hzToMidi (e.hz) : -1.0f, peak });
    }
    SungTake t;
    for (size_t i = 0; i < p.size(); i += 6) t.add (p.data() + i, static_cast<int> (std::min<size_t> (6, p.size() - i)));
    return t;
}

void testVoice()
{
    std::printf ("voice\n");
    Rng rng (41);
    int wanted = 0, found = 0, hit = 0;
    double worst = 0;
    for (int round = 0; round < (sanitized ? 3 : 12); ++round)
    {
        const bool   low = round % 2 != 0;
        const double fs = round % 3 == 0 ? 44100.0 : round % 3 == 1 ? 48000.0 : 96000.0;
        std::vector<Syllable> song;
        double t = 0.2, midi = low ? 48 : 60;
        while (t < 9.0)
        {
            const double length = rng.in (0.14, 0.7);
            const bool consonant = song.empty() || rng.below (3) != 0;
            const double before = midi;
            midi = std::clamp (midi + rng.below (7) - 3, low ? 43.0 : 55.0, low ? 55.0 : 68.0);
            if (! consonant && std::abs (midi - before) < 0.5) midi += midi > (low ? 49 : 61) ? -2 : 2;
            song.push_back ({ t, length, midi, consonant });
            t += length;
            if (rng.below (4) == 0) t += rng.in (0.08, 0.4);
        }
        // After a rest there is always a consonant.
        for (size_t i = 1; i < song.size(); ++i) if (song[i].start > song[i - 1].start + song[i - 1].length + 0.01) song[i].consonant = true;
        const auto audio = sing (song, fs, t + 0.3, rng, round % 4 < 2 ? 0.5 : 0.15, 1.5);
        const auto take = listen (audio, fs, low ? VoiceType::lowMale : VoiceType::altoTenor);
        const auto notes = findNotes (take, take.extent());
        wanted += static_cast<int> (song.size());
        found += static_cast<int> (notes.size());
        std::vector<bool> used (notes.size(), false);
        for (const auto& s : song)
            for (size_t i = 0; i < notes.size(); ++i)
            {
                const double onset = s.start + (s.consonant ? 0.045 : 0.0);
                if (used[i] || ! near (notes[i].start, onset, 0.05) || ! near (notes[i].sung, s.midi, 0.5)) continue;
                used[i] = true;
                ++hit;
                worst = std::max (worst, std::abs (static_cast<double> (notes[i].sung) - s.midi));
                break;
            }
    }
    const double precision = 100.0 * hit / found, recall = 100.0 * hit / wanted;
    std::printf ("  synthetic singing: %d notes, precision %.1f %%, recall %.1f %% (50 ms, 50 cents), centre off by at most %.2f\n", wanted, precision, recall, worst);
    check (precision > 93 && recall > 93, "synthetic singing is cut right");
}

//------------------------------------------------------------------------------------------------------------------------------------
void testSpeed()
{
    std::printf ("speed\n");
    Rng rng (51);
    auto take = randomSinging (rng, 1190.0);
    const auto few = points (600.0, 6, 61.0f);
    const auto append = points (take.extent().end, 6, 61.0f);
    const double overwrite = millisecondsOf ([&] { for (int i = 0; i < 10000; ++i) add (take, few); }) / 10000;
    const double appending = millisecondsOf ([&] { auto p = append; for (int i = 0; i < 300; ++i) { add (take, p); for (auto& x : p) x.time += 6 * kFrame; } }) / 300;
    std::vector<std::uint8_t> data;
    NoteList notes;
    SungTake back;
    const double save = millisecondsOf ([&] { data = take.save(); }), load = millisecondsOf ([&] { back.load (data.data(), data.size()); });
    const double cut = millisecondsOf ([&] { notes = findNotes (take, take.extent()); });
    std::printf ("  20 minutes: add 6 points %.4f / %.4f ms, save %.0f ms (%.0f KB), load %.0f ms, findNotes %.0f ms (%zu notes)\n", overwrite, appending, save, static_cast<double> (data.size()) / 1024, load, cut, notes.size());

    std::vector<SungPoint> noise, drone;
    for (int i = 0; i < 239000; ++i) { noise.push_back ({ i * kFrame, static_cast<float> (rng.in (0, 127.9)), static_cast<float> (rng.uni()) }); drone.push_back ({ i * kFrame, static_cast<float> (60 + 8 * std::sin (i * 0.004)), 0.3f }); }
    SungTake wild, endless;
    add (wild, noise);
    add (endless, drone);
    const double worst = millisecondsOf ([&] { (void) findNotes (wild, wild.extent()); }), worst2 = millisecondsOf ([&] { (void) findNotes (endless, endless.extent()); });
    std::printf ("  findNotes on 20 minutes of noise %.0f ms, without a single rest %.0f ms\n", worst, worst2);
    if (! sanitized)
    {
        check (overwrite < 0.2 && appending < 0.5, "adding a few points is cheap");
        check (save < 400 && load < 400 && cut < 2000, "20 minutes are handled quickly");
        check (worst < 12000 && worst2 < 8000, "no input takes for ever");
    }
}
} // namespace

int main (int argc, char** argv)
{
    const std::string only = argc > 1 ? argv[1] : "";
    const std::pair<const char*, void (*)()> sections[] = { { "take", testTake }, { "store", testStore }, { "edits", testEdits }, { "map", testMap }, { "cut", testCut }, { "voice", testVoice }, { "speed", testSpeed } };
    for (const auto& [name, run] : sections) if (only.empty() || only == name) run();
    std::printf (failures == 0 ? "PASS\n" : "%d failures\n", failures);
    return failures == 0 ? 0 : 1;
}
