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
constexpr int    searchEvery = 400;                            // frames

// A short loop never brings three different seconds. It gets a verdict from many rounds, and to pause only where hardly anything fits.
constexpr double loopRounds = 8.0, someRounds = 4.0;           // seconds in all
constexpr double loopLeast  = 1.2, loopFits = 0.6;             // different seconds needed to find another place / to go on
constexpr double loopWrong  = 1.6;                             // to pause without one: a single long note may just have been tuned before
constexpr double loopBad    = 0.2;
constexpr double awayLeast  = 4.0;                             // seconds of voice where nothing was recorded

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
    played.clear();
    news = 0;
    takeChanged();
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
    played.insert (played.end(), fresh.begin(), fresh.end());
    if (played.size() > maxHeard)
        played.erase (played.begin(), played.end() - static_cast<std::ptrdiff_t> (maxHeard));

    const int added = static_cast<int> (fresh.size());
    news += added;
    untilSearch = std::max (0, untilSearch - added);
    untilLoopSearch = std::max (0, untilLoopSearch - added);
}

void FitCheck::hostStopped (const SungTake& take)
{
    size_t from = heard.size();
    for (double both = 0.0; from > 0 && both < afterStop; --from)
        if (heard[from - 1].midi >= 0.0f && take.at (timeOf (heard[from - 1].k)).midi >= 0.0f)
            both += frame;
    heard.erase (heard.begin(), heard.begin() + static_cast<std::ptrdiff_t> (from));
    played.clear();
}

FitCheck::Frames FitCheck::withoutRepeats (Frames::const_iterator from, Frames::const_iterator to)
{
    Frames last;
    for (auto i = to; i != from;) last.push_back (*--i);
    std::stable_sort (last.begin(), last.end(), [] (const Frame& a, const Frame& b) { return a.k < b.k; });
    last.erase (std::unique (last.begin(), last.end(), [] (const Frame& a, const Frame& b) { return a.k == b.k; }), last.end());
    return last;
}

FitCheck::Score FitCheck::score (const Frames& frames, const SungTake& take, double seconds, long long shift)
{
    constexpr int step = 2, lags = reach / step * 2 + 1, width = 2 * reach + 3;
    std::array<int, lags> same {}, both {}, old {};
    int now = 0;
    const int wanted = static_cast<int> (seconds / (step * frame));

    std::vector<long long> places;
    Score best;

    for (size_t i = frames.size(); i-- > 0 && both[lags / 2] < wanted;)
    {
        const auto& f = frames[i];
        best.from = i;
        if (f.k % step != 0)
            continue;

        const bool voiced = f.midi >= 0.0f;
        now += voiced ? 1 : 0;
        std::array<bool, width> there {}, hit {};
        for (int j = 0; j < width; ++j)
        {
            const float was = take.at (timeOf (f.k - shift + j - reach - 1)).midi;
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
        if (voiced && (there[reach] || there[reach + 1] || there[reach + 2]))
            places.push_back (f.k);
    }

    std::sort (places.begin(), places.end());
    best.seconds  = both[lags / 2] * step * frame;
    best.distinct = static_cast<double> (std::distance (places.begin(), std::unique (places.begin(), places.end()))) * step * frame;
    for (size_t n = 0; n < lags; ++n)
        if (const int most = std::min (now, old[n]); most > 0)
            best.value = std::max (best.value, std::min (1.0, static_cast<double> (same[n]) / most));
    return best;
}

double FitCheck::findShift (const Frames& frames, const SungTake& take, double needed)
{
    // What was sung last, up to 20 s of voice
    std::vector<Frame> sung;
    for (size_t i = frames.size(); i-- > 0 && sung.size() < 4000;)
        if (frames[i].midi >= 0.0f)
            sung.push_back (frames[i]);
    if (static_cast<double> (sung.size()) * frame < needed)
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
        lastShift = findShift (heard, take, enough);           // some 40 ms with a recording of 20 minutes
        untilSearch = searchEvery;
    }
    return lastShift;
}

// The very same recording at another time, not the same melody sung once more: its pitch agrees everywhere.
bool FitCheck::sameSinging (const Frames& frames, const SungTake& take, double shift)
{
    const auto by = std::llround (shift / frame);
    int voiced = 0, exact = 0;
    for (size_t i = frames.size(); i-- > 0 && voiced < 4000;)
        if (const auto& f = frames[i]; f.midi >= 0.0f)
        {
            ++voiced;
            for (int j = -1; j <= 1; ++j)
                if (const float was = take.at (timeOf (f.k - by + j)).midi; was >= 0.0f && std::abs (was - f.midi) < 0.1f)
                {
                    ++exact;
                    break;
                }
        }
    return voiced > 0 && exact >= 0.85 * voiced;
}

FitCheck::Answer FitCheck::judge (const SungTake& take, Answer before)
{
    news = 0;

    if (before.off && ! before.away)
    {
        const auto last = score (heard, take, 2.0), more = score (heard, take, 4.0), loop = score (played, take, someRounds);
        const auto voiced = std::count_if (heard.begin(), heard.end(), [] (const Frame& f) { return f.midi >= 0.0f; });
        const double shift = static_cast<double> (voiced) * frame < enough ? before.shift : shiftFor (take);
        const auto fits = [&] (const Frames& frames, const Score& s, double seconds, double least)
        {
            return s.seconds >= seconds - 0.1 && s.value >= least
                && (std::abs (shift) <= 0.0 || s.value >= 0.9 || score (frames, take, seconds, std::llround (shift / frame)).value < s.value + 0.05);
        };
        const bool again = loop.distinct >= loopFits && fits (played, loop, someRounds, loop.distinct >= 2.0 ? doubtful : 0.8);

        if (! (again || fits (heard, last, 2.0, 0.8) || fits (heard, more, 4.0, doubtful)))
            return { true, shift, false };

        // What did not fit is over and must not count any more.
        if (again)
            heard = withoutRepeats (played.begin() + static_cast<std::ptrdiff_t> (loop.from), played.end());
        else
            heard.erase (heard.begin(), heard.begin() + static_cast<std::ptrdiff_t> (last.value >= 0.8 ? last.from : more.from));
        played = heard;
        takeChanged();
        return {};
    }

    const auto all = score (heard, take, window);
    if (all.seconds >= enough && all.value < doubtful && score (heard, take, 2.0).value < doubtful)
    {
        const double shift = shiftFor (take);
        if (std::abs (shift) > 0.0 || all.value < (all.seconds < longer ? veryBad : bad))
            return { true, shift, false };
    }

    const auto loop = judgeLoop (take);
    return loop.off ? loop : judgeAway (take, before);
}

FitCheck::Answer FitCheck::judgeLoop (const SungTake& take)
{
    const auto isLoop = [] (const Score& s, double least) { return s.distinct >= least && s.distinct < enough; };
    const auto some = score (played, take, someRounds);
    if (some.seconds < someRounds - 0.1 || ! isLoop (some, loopLeast) || some.value >= 0.5)
        return {};

    if (untilLoopSearch == 0)
    {
        untilLoopSearch = searchEvery;
        const auto round = withoutRepeats (played.begin() + static_cast<std::ptrdiff_t> (some.from), played.end());
        if (const double shift = findShift (round, take, loopLeast); std::abs (shift) > 0.0 && sameSinging (round, take, shift))
            return { true, shift, false };
    }

    const auto many = score (played, take, loopRounds);
    return { many.seconds >= loopRounds - 0.1 && isLoop (many, loopWrong) && many.value < loopBad, 0.0, false };
}

// The voice was moved to where nothing was recorded: nothing can sound wrong there, but the edits are missing.
FitCheck::Answer FitCheck::judgeAway (const SungTake& take, Answer before)
{
    if (const auto here = score (played, take, 2.0); here.seconds >= 0.5 && here.value >= doubtful)
        return {};                                             // it is still in its old place. This is another part of the song

    int voiced = 0, recorded = 0;
    for (size_t i = heard.size(); i-- > 0 && voiced < 4000;)
        if (heard[i].midi >= 0.0f)
        {
            ++voiced;
            recorded += take.at (timeOf (heard[i].k)).midi >= 0.0f ? 1 : 0;
        }

    if (recorded > 0.1 * voiced)
        return {};
    if (voiced * frame < awayLeast)
        return before;

    const double shift = shiftFor (take);
    return std::abs (shift) > 0.0 && sameSinging (heard, take, shift) ? Answer { true, shift, true } : Answer {};
}
} // namespace ovt
