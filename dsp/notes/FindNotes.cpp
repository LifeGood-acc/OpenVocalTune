// Cuts the recorded pitch curve into the notes a listener would name.
//
//   1. repair     short octave errors and dropouts of the detector are bridged, crumbs of pitch in noise are removed
//   2. syllables  a cut wherever the voice pauses or the level dips and recovers
//   3. pitches    inside a syllable: the cheapest way to explain the curve by steps, where every step costs something and a frame never
//                 costs more than a fixed amount, however far off it is (so slides and scoops do not pay for a note of their own)
//   4. tidy up    pieces without a pitch that is held go to their neighbour, waves around one pitch (vibrato) become one note
//   5. edges      a note begins where the voice leaves the pitch of the one before
#include "SungCentre.h"
#include <algorithm>
#include <array>
#include <cmath>

namespace ovt
{
namespace
{
constexpr double frame = SungTake::frameSeconds;

// Lengths in frames of 5 ms, pitches in semitones, levels in dB.
constexpr int   kGlitch        = 12;       // longest detector error by any jump ...
constexpr int   kOctaveGlitch  = 24;       // ... and by an octave
constexpr float kJump          = 3.0f;     // between two frames: no voice does that, the detector does
constexpr int   kDropout       = 6;        // longest gap that is bridged if the level holds
constexpr int   kUsualStep     = 100;      // see usualPitch()
constexpr float kDropoutDip    = 6.0f;     // it does not hold if it falls by more than this
constexpr int   kShortest      = 12;       // notes below 60 ms are merged or dropped
constexpr int   kDipReach      = 30;       // where the level is compared on both sides of a dip
constexpr float kDip           = 8.0f;     // a dip this deep is a new syllable
constexpr float kDipPitched    = 5.0f;     // enough if the pitch is disturbed as well
constexpr float kDisturbed     = 0.65f;    // by this much against the line from before to after
constexpr float kGrid          = 0.2f;     // resolution of the steps
constexpr float kFree          = 0.2f;     // deviation from a step that costs nothing
constexpr float kMostCost      = 1.2f;     // and the most a frame can cost
constexpr float kStepCost      = 13.5f;    // price of a new note, in semitones * frames
constexpr float kHeld          = 0.6f;     // a pitch is held while it stays within +- this ...
constexpr float kHeldRaw       = 0.2f;     // (less for the curve before vibrato is averaged out)
constexpr int   kHalfWave      = 14;       // half the length of that average
constexpr int   kHeldFrames    = 13;       // ... for so long
constexpr float kFar           = 2.5f;     // this far from its neighbours a note may be shorter: ...
constexpr int   kFarFrames     = 9;        // ... this long ...
constexpr float kStill         = 0.8f;     // ... if it moves less than this meanwhile
constexpr float kGlide         = 0.5f;     // two pieces are one glide if a line misses the curve by less than this share of what steps do
constexpr float kSame          = 0.5f;     // neighbours closer than this are one note
constexpr float kLeave         = 0.3f;     // a note begins where this share of the way from the pitch before is done ...
constexpr float kLeaveLeast    = 0.5f;     // ... within these limits
constexpr float kLeaveMost     = 1.0f;
constexpr int   kLongestSlide  = 40;       // and never earlier than this before the middle of the way
constexpr int   kAround        = 800;      // loudness is compared with 4 s on both sides
constexpr float kQuiet         = 26.0f;    // what is lower than the loudest there by more than this is not singing
constexpr int   kNear          = 1;        // a crumb this close to a note belongs to it
constexpr int   kPad           = 1;        // frames a note reaches into the silence around it: voicing begins and ends between two frames

struct Piece { int start = 0, end = 0; float pitch = 0.0f; int held = 0; };     // held: frames, see heldFrames()

struct Block                                                     // a stretch without larger holes
{
    long long first = 0;
    std::vector<float> midi, level, db;                          // midi < 0: unvoiced
    int size() const noexcept { return static_cast<int> (midi.size()); }
    float& p (int i) noexcept { return midi[static_cast<size_t> (i)]; }
    float  p (int i) const noexcept { return midi[static_cast<size_t> (i)]; }
    float  l (int i) const noexcept { return db[static_cast<size_t> (i)]; }
    bool   voiced (int i) const noexcept { return p (i) >= 0.0f; }
};

void bridge (Block& b, int from, int to)                         // [from, to) becomes a line between its neighbours
{
    const bool left = from > 0 && b.voiced (from - 1), right = to < b.size() && b.voiced (to);
    if (! left && ! right) return;
    const float a = left ? b.p (from - 1) : b.p (to), c = right ? b.p (to) : a;
    for (int i = from; i < to; ++i) b.p (i) = a + (c - a) * static_cast<float> (i - from + 1) / static_cast<float> (to - from + 1);
}

// How far the level falls below both sides, looking `reach` frames around.
float dipAt (const Block& b, int from, int to, int lo, int hi)
{
    float before = -200.0f, after = -200.0f, bottom = 200.0f;
    for (int i = std::max (lo, from - kDipReach); i < from; ++i) before = std::max (before, b.l (i));
    for (int i = to; i < std::min (hi, to + kDipReach); ++i)     after = std::max (after, b.l (i));
    for (int i = from; i < to; ++i)                              bottom = std::min (bottom, b.l (i));
    return std::min (before, after) - bottom;
}

template <class F> void forVoiced (const Block& b, F&& f)
{
    for (int i = 0; i < b.size();)
    {
        if (! b.voiced (i)) { ++i; continue; }
        int e = i;
        while (e < b.size() && b.voiced (e)) ++e;
        f (i, e);
        i = e;
    }
}

// The median pitch of some seconds around, every kUsualStep frames. Tells which of two octaves is meant.
std::vector<float> usualPitch (const Block& b)
{
    const int steps = b.size() / kUsualStep + 1, reach = 5;
    std::vector<std::array<int, 128>> counts (static_cast<size_t> (steps));
    for (auto& c : counts) c.fill (0);
    for (int i = 0; i < b.size(); ++i) if (b.voiced (i)) ++counts[static_cast<size_t> (i / kUsualStep)][static_cast<size_t> (std::min (127.0f, b.p (i)))];

    std::vector<float> usual;
    for (int k = 0; k < steps; ++k)
    {
        std::array<int, 128> sum {};
        int total = 0, below = 0, pitch = 0;
        for (int j = std::max (0, k - reach); j <= std::min (steps - 1, k + reach); ++j)
            for (size_t p = 0; p < 128; ++p) { sum[p] += counts[static_cast<size_t> (j)][p]; total += counts[static_cast<size_t> (j)][p]; }
        while (pitch < 127 && 2 * (below += sum[static_cast<size_t> (pitch)]) < total) ++pitch;
        usual.push_back (static_cast<float> (pitch) + 0.5f);
    }
    return usual;
}

void repair (Block& b)
{
    const int n = b.size();
    b.db.resize (b.midi.size());
    for (int i = 0; i < n; ++i)
    {
        // A low voice has periods of more than two frames: the peak of three frames is steady.
        float peak = 0.0f;
        for (int j = std::max (0, i - 1); j <= std::min (n - 1, i + 1); ++j) peak = std::max (peak, b.level[static_cast<size_t> (j)]);
        b.db[static_cast<size_t> (i)] = 20.0f * std::log10 (peak + 1.0e-5f);
    }

    // Detector errors: the curve jumps away and is back shortly after.
    const auto runLength = [&] (int i, int step)                 // frames without a jump from i on, as far as it matters
    {
        int length = 1;
        for (int j = i + step; j >= 0 && j < n && length <= kOctaveGlitch && b.voiced (j) && std::abs (b.p (j) - b.p (j - step)) < kJump; j += step) ++length;
        return length;
    };
    const auto usual = usualPitch (b);
    for (int i = 1; i < n; ++i)
    {
        if (! b.voiced (i - 1) || (b.voiced (i) && std::abs (b.p (i) - b.p (i - 1)) < kJump)) continue;
        const float before = b.p (i - 1);
        float off = 0.0f;
        int   wrong = 0, back = i;
        for (; back < n && back - i <= kOctaveGlitch; ++back)
        {
            if (! b.voiced (back)) continue;
            if (std::abs (b.p (back) - before) < kJump) break;
            off += b.p (back) - before;
            ++wrong;
        }
        const int length = back - i;
        if (back >= n || length > kOctaveGlitch || wrong == 0 || length - wrong > kDropout) continue;
        off /= static_cast<float> (wrong);
        const bool octave = std::abs (std::abs (off) - 12.0f) < 1.5f;
        const float home = usual[static_cast<size_t> (i / kUsualStep)];
        if (octave && std::abs (before + off - home) + 4.0f < std::abs (before - home)) continue;    // it is `before` that is wrong
        if (length > (octave ? kOctaveGlitch : kGlitch) || dipAt (b, i, back, 0, n) > kDropoutDip) continue;
        if (std::max (runLength (i - 1, -1), runLength (back, 1)) > length / 2) bridge (b, i, back);
    }

    // The same at the beginning and end of a voiced stretch: a short wrong piece next to a longer one.
    forVoiced (b, [&] (int lo, int hi)
    {
        for (int i = lo + 1; i <= std::min (hi - 1, lo + kGlitch); ++i)
            if (std::abs (b.p (i) - b.p (i - 1)) >= kJump && runLength (i, 1) > i - lo) { for (int j = lo; j < i; ++j) b.p (j) = b.p (i); break; }
        for (int i = hi - 1; i > std::max (lo, hi - 1 - kGlitch); --i)
            if (std::abs (b.p (i) - b.p (i - 1)) >= kJump && runLength (i - 1, -1) > hi - i) { for (int j = i; j < hi; ++j) b.p (j) = b.p (i - 1); break; }
    });

    // Dropouts while the voice goes on.
    for (int i = 1; i < n;)
    {
        if (b.voiced (i) || ! b.voiced (i - 1)) { ++i; continue; }
        int e = i;
        while (e < n && ! b.voiced (e)) ++e;
        if (e < n && e - i <= kDropout && dipAt (b, i, e, 0, n) < kDropoutDip) bridge (b, i, e);
        i = e;
    }
}

// Pitch steps inside [lo, hi): dynamic programming over a grid of pitches.
void steps (const Block& b, int lo, int hi, std::vector<Piece>& out)
{
    float low = 200.0f, high = 0.0f;
    for (int i = lo; i < hi; ++i) { low = std::min (low, b.p (i)); high = std::max (high, b.p (i)); }
    const int states = static_cast<int> ((high - low) / kGrid) + 2, n = hi - lo;

    std::vector<float> cost (static_cast<size_t> (states), 0.0f);
    std::vector<std::int16_t> cameFrom (static_cast<size_t> (n), 0);
    std::vector<bool> switched (static_cast<size_t> (n) * static_cast<size_t> (states), false);
    for (int i = 0; i < n; ++i)
    {
        const auto best = std::min_element (cost.begin(), cost.end());
        const float change = *best + kStepCost;
        cameFrom[static_cast<size_t> (i)] = static_cast<std::int16_t> (best - cost.begin());
        const float base = *best;                                // keeps the sums small on long notes
        for (int s = 0; s < states; ++s)
        {
            float& c = cost[static_cast<size_t> (s)];
            if (i > 0 && c > change) { c = change; switched[static_cast<size_t> (i) * static_cast<size_t> (states) + static_cast<size_t> (s)] = true; }
            const float off = std::abs (b.p (lo + i) - (low + static_cast<float> (s) * kGrid)) - kFree;
            c += std::clamp (off, 0.0f, kMostCost) - base;
        }
    }

    const size_t at = out.size();
    int state = static_cast<int> (std::min_element (cost.begin(), cost.end()) - cost.begin()), end = hi;
    for (int i = n - 1; i >= 0; --i)
        if (i == 0 || switched[static_cast<size_t> (i) * static_cast<size_t> (states) + static_cast<size_t> (state)])
        {
            out.push_back ({ lo + i, end, low + static_cast<float> (state) * kGrid });
            end = lo + i;
            state = cameFrom[static_cast<size_t> (i)];
        }
    std::reverse (out.begin() + static_cast<std::ptrdiff_t> (at), out.end());
}

float centre (const Block& b, int start, int end)
{
    std::vector<float> m, l;
    for (int i = start; i < end; ++i) if (b.voiced (i)) { m.push_back (b.p (i)); l.push_back (b.level[static_cast<size_t> (i)]); }
    return sungCentre (m, l, 0.0f);
}

int heldFrames (const Block& b, const std::vector<float>& smooth, const Piece& x, int lo)
{
    int best = 0;
    for (int i = x.start, run = 0; i < x.end; ++i)
    {
        run = std::min (std::abs (smooth[static_cast<size_t> (i - lo)] - x.pitch), std::abs (b.p (i) - x.pitch) + kHeldRaw) <= kHeld ? run + 1 : 0;
        best = std::max (best, run);
    }
    return best;
}

// A short note far from its neighbours is a note as well if it really stands still.
bool standsOut (const Block& b, const std::vector<Piece>& v, size_t i)
{
    if ((i > 0 && std::abs (v[i].pitch - v[i - 1].pitch) < kFar) || (i + 1 < v.size() && std::abs (v[i].pitch - v[i + 1].pitch) < kFar)) return false;
    for (int s = v[i].start; s + kFarFrames <= v[i].end; ++s)
    {
        float low = b.p (s), high = low;
        for (int j = s; j < s + kFarFrames; ++j) { low = std::min (low, b.p (j)); high = std::max (high, b.p (j)); }
        if (high - low <= kStill) return true;
    }
    return false;
}

// Spoken words slide all the way: a line explains them better than two steps do.
bool isGlide (const Block& b, const Piece& x, const Piece& y)
{
    const auto spread = [&b] (int from, int to, bool line)       // sum of squares around the mean or around the best line
    {
        double st = 0.0, sp = 0.0, stt = 0.0, stp = 0.0, spp = 0.0;
        for (int i = from; i < to; ++i)
        {
            const double t = i - from, p = static_cast<double> (b.p (i) - b.p (from));
            st += t; sp += p; stt += t * t; stp += t * p; spp += p * p;
        }
        const double n = to - from, vt = stt - st * st / n, vtp = stp - st * sp / n, vp = spp - sp * sp / n;
        return std::max (0.0, line && vt > 0.0 ? vp - vtp * vtp / vt : vp);
    };
    const double steps = spread (x.start, x.end, false) + spread (y.start, y.end, false);
    return spread (x.start, y.end, true) < static_cast<double> (kGlide * kGlide) * steps;
}

void tidy (const Block& b, std::vector<Piece>& v)                // pieces of one syllable, touching
{
    // The curve without vibrato.
    const int lo = v.front().start, hi = v.back().end;
    std::vector<float> smooth;
    for (int i = lo; i < hi; ++i)
    {
        const int h = std::min ({ kHalfWave, i - lo, hi - 1 - i });
        float sum = 0.0f;
        for (int j = i - h; j <= i + h; ++j) sum += b.p (j);
        smooth.push_back (sum / static_cast<float> (2 * h + 1));
    }

    const auto measure = [&] (Piece& x) { x.pitch = centre (b, x.start, x.end); x.held = heldFrames (b, smooth, x, lo); };
    for (auto& x : v) measure (x);

    size_t distinct = 0;                                         // the first so many pairs are known to be different notes
    const auto join = [&] (size_t i)                             // i and i + 1
    {
        v[i].end = v[i + 1].end;
        measure (v[i]);
        v.erase (v.begin() + static_cast<std::ptrdiff_t> (i) + 1);
        distinct = std::min (distinct, i > 0 ? i - 1 : 0);
    };

    while (v.size() > 1)
    {
        // The weakest piece first: the one that holds its pitch for the shortest time.
        size_t weakest = 0;
        int least = kHeldFrames;
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i].held < least && ! standsOut (b, v, i)) { least = v[i].held; weakest = i; }
        if (least < kHeldFrames)
        {
            const bool toNext = weakest == 0
                             || (weakest + 1 < v.size() && std::abs (v[weakest + 1].pitch - v[weakest].pitch) < std::abs (v[weakest - 1].pitch - v[weakest].pitch) + 1.0f);
            join (toNext ? weakest : weakest - 1);
            continue;
        }
        while (distinct + 1 < v.size() && std::abs (v[distinct].pitch - v[distinct + 1].pitch) >= kSame && ! isGlide (b, v[distinct], v[distinct + 1])) ++distinct;
        if (distinct + 1 >= v.size()) break;
        join (distinct);
    }
}

// Syllables of a voiced stretch: cuts at level dips.
std::vector<int> syllables (const Block& b, int lo, int hi)
{
    std::vector<int> cuts { lo };
    for (int i = lo + 1; i < hi - 1; ++i)
    {
        if (! (b.l (i) <= b.l (i - 1) && b.l (i) < b.l (i + 1))) continue;
        const float dip = dipAt (b, i, i + 1, cuts.back(), hi);
        if (dip < kDipPitched || i - cuts.back() < kShortest || hi - i < kShortest) continue;
        bool lowest = true;
        for (int j = std::max (cuts.back(), i - kShortest); j < std::min (hi, i + kShortest); ++j) lowest = lowest && ! (b.l (j) < b.l (i));
        if (! lowest) continue;

        const int a = std::max (lo, i - 10), c = std::min (hi - 1, i + 10);
        float disturbed = 0.0f;
        for (int j = a; j <= c; ++j)
            disturbed = std::max (disturbed, std::abs (b.p (j) - (b.p (a) + (b.p (c) - b.p (a)) * static_cast<float> (j - a) / static_cast<float> (std::max (1, c - a)))));
        if (dip < kDip && disturbed < kDisturbed) continue;
        cuts.push_back (i);
    }
    cuts.push_back (hi);
    return cuts;
}

void cut (Block& b, SungTake::Range range, NoteList& notes)
{
    repair (b);
    std::vector<Piece> all;
    forVoiced (b, [&] (int lo, int hi)
    {
        const auto cuts = syllables (b, lo, hi);
        for (size_t c = 0; c + 1 < cuts.size(); ++c)
        {
            std::vector<Piece> v;
            steps (b, cuts[c], cuts[c + 1], v);
            tidy (b, v);

            // The slide goes to the note it leads to.
            for (size_t i = 1; i < v.size(); ++i)
            {
                const float from = v[i - 1].pitch, way = v[i].pitch - from;
                const float leave = std::clamp (std::abs (way) * kLeave, kLeaveLeast, kLeaveMost);
                int s = v[i].start;
                const int earliest = std::max (v[i - 1].start + kShortest, s - kLongestSlide);
                while (s > earliest && (b.p (s - 1) - from) * (way > 0.0f ? 1.0f : -1.0f) > leave) --s;
                v[i - 1].end = v[i].start = s;
            }
            all.insert (all.end(), v.begin(), v.end());
        }
    });

    // Crumbs: to a neighbour if they touch, else away.
    for (size_t i = 0; i < all.size();)
    {
        if (all[i].end - all[i].start >= kShortest) { ++i; continue; }
        if (i + 1 < all.size() && all[i + 1].start - all[i].end <= kNear)      all[i + 1].start = all[i].start;
        else if (i > 0 && all[i].start - all[i - 1].end <= kNear)              all[i - 1].end = all[i].end;
        all.erase (all.begin() + static_cast<std::ptrdiff_t> (i));
    }

    // Hum and spill: far below the singing around it.
    std::vector<float> loud;
    for (const auto& x : all) { float peak = -200.0f; for (int i = x.start; i < x.end; ++i) peak = std::max (peak, b.l (i)); loud.push_back (peak); }
    size_t kept = 0;
    for (size_t i = 0, from = 0; i < all.size(); ++i)
    {
        float around = -200.0f;
        while (all[from].end < all[i].start - kAround) ++from;
        for (size_t j = from; j < all.size() && all[j].start < all[i].end + kAround; ++j) around = std::max (around, loud[j]);
        if (loud[i] > around - kQuiet) all[kept++] = all[i];
    }
    all.resize (kept);

    for (size_t i = 0; i < all.size(); ++i)
    {
        const int before = i > 0 ? (all[i].start - all[i - 1].end) / 2 : all[i].start;
        const int after = i + 1 < all.size() ? (all[i + 1].start - all[i].end + 1) / 2 : b.size() - all[i].end;
        Note n;
        n.start = std::max (range.start, static_cast<double> (b.first + all[i].start - std::min (kPad, before)) * frame);
        n.end   = std::min (range.end, static_cast<double> (b.first + all[i].end + std::min (kPad, after)) * frame);
        n.sung  = centre (b, all[i].start, all[i].end);
        if (! notes.empty()) n.start = std::max (n.start, notes.back().end);
        if (n.end > n.start) notes.push_back (n);
    }
}
} // namespace

float sungCentre (const std::vector<float>& midi, const std::vector<float>& level, float fallback)
{
    const int n = static_cast<int> (midi.size());
    if (n == 0) return fallback;

    // A moving average over a period of vibrato, always symmetric so that slides keep their shape.
    std::vector<double> sum (static_cast<size_t> (n) + 1, 0.0);
    for (int i = 0; i < n; ++i) sum[static_cast<size_t> (i) + 1] = sum[static_cast<size_t> (i)] + static_cast<double> (midi[static_cast<size_t> (i)]);
    const int half = std::min (18, n / 6);
    std::vector<float> smooth (static_cast<size_t> (n)), weight (static_cast<size_t> (n));
    for (int i = 0; i < n; ++i)
    {
        const int h = std::min ({ half, i, n - 1 - i });
        smooth[static_cast<size_t> (i)] = static_cast<float> ((sum[static_cast<size_t> (i + h) + 1] - sum[static_cast<size_t> (i - h)]) / (2 * h + 1));
    }

    // Loud and steady parts count more. The pitch most time is spent at, then the mean around it.
    constexpr float bin = 0.05f;
    const auto [least, most] = std::minmax_element (smooth.begin(), smooth.end());
    const float low = *least;
    std::vector<float> histogram (static_cast<size_t> ((*most - low) / bin) + 2, 0.0f);
    for (int i = 0; i < n; ++i)
    {
        const auto k = static_cast<size_t> (i);
        const int a = std::max (0, i - 1), c = std::min (n - 1, i + 1);
        const float slope = c > a ? (smooth[static_cast<size_t> (c)] - smooth[static_cast<size_t> (a)]) / static_cast<float> (c - a) : 0.0f;
        const float steady = slope * 20.0f;                      // 1 at 10 semitones per second
        weight[k] = std::sqrt (std::max (level[k], 0.0f) + 1.0e-5f) / (1.0f + steady * steady);
        histogram[static_cast<size_t> ((smooth[k] - low) / bin + 0.5f)] += weight[k];
    }

    std::array<float, 25> kernel {};
    for (size_t i = 0; i < kernel.size(); ++i) { const float x = static_cast<float> (i) * bin / 0.45f; kernel[i] = std::exp (-0.5f * x * x); }
    float centreOf = low, best = -1.0f;
    const int bins = static_cast<int> (histogram.size());
    for (int i = 0; i < bins; ++i)
    {
        float density = 0.0f;
        for (int j = std::max (0, i - 24); j <= std::min (bins - 1, i + 24); ++j)
            density += histogram[static_cast<size_t> (j)] * kernel[static_cast<size_t> (std::abs (i - j))];
        if (density > best) { best = density; centreOf = low + static_cast<float> (i) * bin; }
    }
    for (int pass = 0; pass < 3; ++pass)
    {
        double total = 0.0, weights = 0.0;
        for (size_t k = 0; k < smooth.size(); ++k)
            if (std::abs (smooth[k] - centreOf) < 0.9f) { total += static_cast<double> (weight[k] * (smooth[k] - centreOf)); weights += static_cast<double> (weight[k]); }
        if (weights > 0.0) centreOf += static_cast<float> (total / weights);
    }

    // Speech that slides all the way has no such pitch: its middle then.
    float all = 0.0f, inside = 0.0f, middle = low;
    for (size_t k = 0; k < smooth.size(); ++k) { all += weight[k]; inside += std::abs (smooth[k] - centreOf) < 0.9f ? weight[k] : 0.0f; }
    const float share = std::clamp ((inside / all - 0.4f) / 0.25f, 0.0f, 1.0f);
    float sumTo = 0.0f;
    for (int i = 0; i < bins && 2.0f * (sumTo += histogram[static_cast<size_t> (i)]) < all; ++i) middle = low + static_cast<float> (i + 1) * bin;
    return middle + share * (centreOf - middle);
}

float sungCentre (const SungTake& take, double start, double end, float fallback)
{
    std::vector<float> midi, level;
    take.visit ({ start, end }, [&] (double, SungTake::Frame f) { if (f.midi >= 0.0f) { midi.push_back (f.midi); level.push_back (f.level); } });
    return sungCentre (midi, level, fallback);
}

NoteList findNotes (const SungTake& take, SungTake::Range range)
{
    NoteList notes;
    if (range.empty()) return notes;

    Block block;
    const auto flush = [&] { if (block.size() > 0) cut (block, range, notes); block = {}; };
    take.visit (range, [&] (double time, SungTake::Frame f)
    {
        const long long index = std::llround (time / frame);
        const long long next = block.first + block.size();
        if (block.size() > 0 && index - next > 50) flush();
        if (block.size() == 0) block.first = index;
        else for (auto i = next; i < index; ++i) { block.midi.push_back (-1.0f); block.level.push_back (0.0f); }
        block.midi.push_back (f.midi);
        block.level.push_back (f.level);
    });
    flush();
    return notes;
}
} // namespace ovt
