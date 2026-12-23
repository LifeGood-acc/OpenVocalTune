#include "FitCheck.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace ovt
{
namespace
{
constexpr double frame      = SungTake::frameSeconds;
constexpr size_t maxHeard   = 12000;                           // 60 s
constexpr double enough     = 3.0;                             // seconds with a voice in both before anything is said
constexpr double window     = 10.0;                            // what fitted lately speaks against an alarm: one phrase may be new
constexpr double afterStop  = 1.5;
constexpr double veryBad = 0.3, bad = 0.4, doubtful = 0.65;    // scores. Doubtful is off only if another place fits clearly,
constexpr double longer     = 5.0;                             // and bad only after a while
constexpr float  near       = 0.6f;                            // semitones
constexpr int    reach      = 20;                              // frames: nobody sings twice at the very same moment
constexpr int    coarse     = 4;                               // frames, for the first search
constexpr double maxShift   = 3600.0;

float distance (float a, float b) noexcept                     // octaves do not count
{
    const float d = a - b;
    return std::abs (d - 12.0f * std::round (d / 12.0f));
}

double timeOf (long long k) noexcept   { return static_cast<double> (k) * frame; }
} // namespace

void FitCheck::clear()
{
    heard.clear();
    news = untilSearch = 0;
    lastShift = 0.0;
}

void FitCheck::add (const SungPoint* points, int count)
{
    std::vector<Frame> fresh;
    fresh.reserve (static_cast<size_t> (std::max (0, count)));
    long long low = std::numeric_limits<long long>::max(), high = std::numeric_limits<long long>::min();

    for (int i = 0; i < count; ++i)
        if (std::abs (points[i].time) < 1.0e6 && std::isfinite (points[i].midi))
        {
            fresh.push_back ({ std::llround (points[i].time / frame), points[i].midi });
            low  = std::min (low, fresh.back().k);
            high = std::max (high, fresh.back().k);
        }

    if (fresh.empty())
        return;

    // A loop does not bring anything new.
    std::vector<bool> again (static_cast<size_t> (std::min (high - low, 1000000LL)) + 1);
    const auto place = [&] (long long k) { return static_cast<size_t> (k - low); };
    for (const auto& f : fresh)
        if (place (f.k) < again.size()) again[place (f.k)] = true;
    heard.erase (std::remove_if (heard.begin(), heard.end(), [&] (const Frame& f) { return f.k >= low && place (f.k) < again.size() && again[place (f.k)]; }), heard.end());

    heard.insert (heard.end(), fresh.begin(), fresh.end());
    if (heard.size() > maxHeard)
        heard.erase (heard.begin(), heard.end() - static_cast<std::ptrdiff_t> (maxHeard));
    news += static_cast<int> (fresh.size());
    untilSearch = std::max (0, untilSearch - static_cast<int> (fresh.size()));
}

void FitCheck::hostStopped (const SungTake& take)
{
    size_t from = heard.size();
    for (double both = 0.0; from > 0 && both < afterStop; --from)
        if (heard[from - 1].midi >= 0.0f && take.at (timeOf (heard[from - 1].k)).midi >= 0.0f)
            both += frame;
    heard.erase (heard.begin(), heard.begin() + static_cast<std::ptrdiff_t> (from));
}

FitCheck::Score FitCheck::score (const SungTake& take, double seconds) const
{
    constexpr int step = 2, lags = reach / step * 2 + 1, width = 2 * reach + 3;
    std::array<int, lags> same {}, both {}, old {};
    int now = 0;
    const int wanted = static_cast<int> (seconds / (step * frame));

    for (size_t i = heard.size(); i-- > 0 && both[lags / 2] < wanted;)
    {
        const auto& f = heard[i];
        if (f.k % step != 0)
            continue;

        const bool voiced = f.midi >= 0.0f;
        now += voiced ? 1 : 0;
        std::array<bool, width> there {}, hit {};
        for (int j = 0; j < width; ++j)
        {
            const float was = take.at (timeOf (f.k + j - reach - 1)).midi;
            there[static_cast<size_t> (j)] = was >= 0.0f;
            hit[static_cast<size_t> (j)]   = voiced && was >= 0.0f && distance (was, f.midi) < near;
        }
        for (size_t n = 0; n < lags; ++n)
        {
            const size_t j = n * step + 1;
            old[n]  += there[j] ? 1 : 0;
            both[n] += voiced && (there[j - 1] || there[j] || there[j + 1]) ? 1 : 0;
            same[n] += hit[j - 1] || hit[j] || hit[j + 1] ? 1 : 0;
        }
    }

    Score best { 0.0, both[lags / 2] * step * frame };
    for (size_t n = 0; n < lags; ++n)
        if (const int most = std::min (now, old[n]); most > 0)
            best.value = std::max (best.value, std::min (1.0, static_cast<double> (same[n]) / most));
    return best;
}

double FitCheck::findShift (const SungTake& take) const
{
    // What was sung last, up to 20 s of voice
    std::vector<Frame> sung;
    for (size_t i = heard.size(); i-- > 0 && sung.size() < 4000;)
        if (heard[i].midi >= 0.0f)
            sung.push_back (heard[i]);
    if (static_cast<double> (sung.size()) * frame < enough)
        return 0.0;

    const auto [first, last] = std::minmax_element (sung.begin(), sung.end(), [] (const Frame& a, const Frame& b) { return a.k < b.k; });
    const auto extent = take.extent();
    const SungTake::Range part { std::max (extent.start, timeOf (first->k) - maxShift), std::min (extent.end, timeOf (last->k) + maxShift) };
    if (part.empty())
        return 0.0;

    // The recording as a plain row of pitches
    const long long origin = std::llround (part.start / frame);
    std::vector<float> row (static_cast<size_t> (std::llround (part.end / frame) - origin) + 1, -1.0f);
    take.visit (part, [&] (double time, SungTake::Frame f)
    {
        const auto i = std::llround (time / frame) - origin;
        if (i >= 0 && i < static_cast<long long> (row.size())) row[static_cast<size_t> (i)] = f.midi;
    });
    const auto was = [&] (long long k) { const auto i = k - origin; return i >= 0 && i < static_cast<long long> (row.size()) ? row[static_cast<size_t> (i)] : -1.0f; };

    // Every place, first with few frames; those that promise something with all of them.
    const auto thinned = [&] (size_t most) { std::vector<Frame> v; const size_t step = std::max<size_t> (1, sung.size() / most); for (size_t i = 0; i < sung.size(); i += step) v.push_back (sung[i]); return v; };
    const auto few = thinned (100), many = thinned (1000);
    const auto fits = [&] (const std::vector<Frame>& v, long long shift, double least)
    {
        int misses = 0;
        const int allowed = static_cast<int> ((1.0 - least) * static_cast<double> (v.size()));
        for (const auto& f : v)
        {
            const float old = was (f.k - shift);
            if (! (old >= 0.0f && distance (old, f.midi) < near) && ++misses > allowed)
                return 0.0;
        }
        return 1.0 - static_cast<double> (misses) / static_cast<double> (v.size());
    };

    std::vector<std::pair<long long, double>> places;
    const auto lowest = first->k - (origin + static_cast<long long> (row.size())), highest = last->k - origin;
    for (auto shift = lowest; shift <= highest; shift += coarse)
        if (fits (few, shift, 0.5) > 0.0)
        {
            if (const double s = fits (many, shift, 0.5); s > 0.0)
                places.push_back ({ shift, s });
            if (places.size() > 5000)
                return 0.0;                                    // one long note: it fits everywhere
        }
    if (places.empty())
        return 0.0;

    const auto best = *std::max_element (places.begin(), places.end(), [] (const auto& a, const auto& b) { return a.second < b.second; });
    if (best.second < 0.8)
        return 0.0;
    for (const auto& p : places)
        if (std::abs (p.first - best.first) > 60 && p.second > best.second - 0.2)
            return 0.0;                                        // the same words again, such as a second chorus

    // To the frame
    double least = std::numeric_limits<double>::max();
    long long exact = best.first;
    for (long long shift = best.first - 12; shift <= best.first + 12; ++shift)
    {
        double sum = 0.0;
        for (const auto& f : many)
        {
            const float old = was (f.k - shift);
            sum += old >= 0.0f ? static_cast<double> (std::min (1.0f, distance (old, f.midi))) : 1.0;
        }
        if (sum < least) { least = sum; exact = shift; }
    }
    return std::abs (exact) > reach ? timeOf (exact) : 0.0;
}

double FitCheck::shiftFor (const SungTake& take)
{
    if (untilSearch == 0)
    {
        lastShift = findShift (take);                          // some 40 ms with a recording of 20 minutes
        untilSearch = 400;
    }
    return lastShift;
}

FitCheck::Answer FitCheck::judge (const SungTake& take, Answer before)
{
    news = 0;

    if (before.off)
    {
        const auto last = score (take, 2.0), more = score (take, 4.0);
        const auto voiced = std::count_if (heard.begin(), heard.end(), [] (const Frame& f) { return f.midi >= 0.0f; });
        const double shift = static_cast<double> (voiced) * frame < enough ? before.shift : shiftFor (take);
        const bool fits = (last.seconds >= 1.9 && last.value >= 0.8) || (more.seconds >= 3.9 && more.value >= doubtful);
        const bool elsewhere = std::abs (shift) > 0.0 && last.value < 0.9;
        return fits && ! elsewhere ? Answer {} : Answer { true, shift };
    }

    const auto all = score (take, window);
    if (all.seconds < enough || all.value >= doubtful || score (take, 2.0).value >= doubtful)
        return {};

    const double shift = shiftFor (take);
    const bool off = std::abs (shift) > 0.0 || all.value < (all.seconds < longer ? veryBad : bad);
    return off ? Answer { true, shift } : Answer {};
}
} // namespace ovt
