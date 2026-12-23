// Everything that changes a list of notes: re-recording, cutting, joining, moving edges, repairing what a session file brings. Also what
// re-recording and moving need from a take: erasing, moving, comparing.
#include "SungCentre.h"
#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_set>

namespace ovt
{
namespace
{
constexpr double tiny = 1.0e-9;              // rounding of times, far below a sample
constexpr double farthest = 400.0 * 3600.0;  // seconds; beyond any song

double lengthOf (const Note& n) noexcept { return n.end - n.start; }
template <class B> double overlapOf (const Note& a, const B& b) noexcept { return std::min (a.end, b.end) - std::max (a.start, b.start); }

void takeEdit (Note& to, const Note& from) noexcept
{
    to.mode = from.mode;
    to.target = from.target;
    to.retuneMs = from.retuneMs;
    to.vibrato = from.vibrato;
}

// Raises nextId above everything in use, so that whatever a caller passes, a new id is new.
void raise (std::uint32_t& nextId, const NoteList& list) noexcept
{
    nextId = std::max (nextId, 1u);
    for (const auto& n : list)
        if (n.id >= nextId && n.id < std::numeric_limits<std::uint32_t>::max()) nextId = n.id + 1;
}

NoteList::iterator find (NoteList& list, std::uint32_t id) noexcept
{
    return id == 0 ? list.end() : std::find_if (list.begin(), list.end(), [id] (const Note& n) { return n.id == id; });
}

bool earlier (const Note& a, const Note& b) noexcept { return a.start < b.start; }

SungTake::Range common (SungTake::Range a, SungTake::Range b) noexcept { return { std::max (a.start, b.start), std::min (a.end, b.end) }; }
} // namespace

bool isTouched (const Note& n) noexcept { return n.byHand || isEdited (n); }

//------------------------------------------------------------------------------------------------------------------------------------
void SungTake::erase (Range r)
{
    if (r.empty()) return;
    // The frames that visit() would show for this range.
    const auto from = std::ceil (r.start / frameSeconds - 1.0e-6), to = std::ceil (r.end / frameSeconds - 1.0e-6);

    std::vector<Chunk> kept;
    kept.reserve (chunks.size() + 1);
    for (auto& c : chunks)
    {
        const auto size = static_cast<double> (c.frames.size());
        const auto a = static_cast<std::ptrdiff_t> (std::clamp (from - static_cast<double> (c.first), 0.0, size));
        const auto b = static_cast<std::ptrdiff_t> (std::clamp (to - static_cast<double> (c.first), 0.0, size));
        if (a >= b) { kept.push_back (std::move (c)); continue; }
        if (b < static_cast<std::ptrdiff_t> (c.frames.size()))
        {
            Chunk behind { c.first + b, { c.frames.begin() + b, c.frames.end() } };
            c.frames.resize (static_cast<size_t> (a));
            if (a > 0) kept.push_back (std::move (c));
            kept.push_back (std::move (behind));
        }
        else if (a > 0)
        {
            c.frames.resize (static_cast<size_t> (a));
            kept.push_back (std::move (c));
        }
    }
    chunks = std::move (kept);
}

void SungTake::shift (double seconds)
{
    const double limit = farthest * 0.25;                    // as add(): +-100 hours
    if (chunks.empty() || ! (std::abs (seconds) < limit)) return;
    const auto all = extent();
    if (all.start + seconds < -limit || all.end + seconds > limit) return;
    const auto by = std::llround (seconds / frameSeconds);
    for (auto& c : chunks) c.first += by;
}

double SungTake::seconds() const noexcept
{
    size_t n = 0;
    for (const auto& c : chunks) n += c.frames.size();
    return static_cast<double> (n) * frameSeconds;
}

//------------------------------------------------------------------------------------------------------------------------------------
SungAgain compareSung (SungTake::Range r, const SungTake& old, const SungTake& now)
{
    constexpr double step = SungTake::frameSeconds;
    constexpr int    late = 8;                               // frames (40 ms): nobody sings twice at the very same moment
    constexpr float  near = 0.6f;                            // semitones
    if (r.empty()) return SungAgain::silent;

    std::vector<float> was, is;
    const auto frames = static_cast<int> (std::min (std::ceil ((r.end - r.start) / step - 1.0e-6), 1.0e6));
    int oldVoice = 0, newVoice = 0;
    for (int i = -late; i < frames + late; ++i) was.push_back (old.at (r.start + i * step).midi);
    for (int i = 0; i < frames; ++i)
    {
        is.push_back (now.at (r.start + i * step).midi);
        newVoice += is.back() >= 0.0f ? 1 : 0;
        oldVoice += was[static_cast<size_t> (i + late)] >= 0.0f ? 1 : 0;
    }
    if (newVoice < std::max (std::min (8, 1 + frames / 3), oldVoice / 7)) return SungAgain::silent;

    int best = 0;
    for (int lag = -late + 1; lag < late; ++lag)
    {
        int fits = 0;
        for (int i = 0; i < frames; ++i)
        {
            const float x = is[static_cast<size_t> (i)];
            bool hit = false;
            for (int k = -1; k <= 1; ++k)
            {
                const float y = was[static_cast<size_t> (i + late + lag + k)];
                hit = hit || (y >= 0.0f && std::abs (x - y) < near);
            }
            fits += x >= 0.0f && hit ? 1 : 0;
        }
        best = std::max (best, fits);
    }
    return best >= 0.65 * std::max (oldVoice, newVoice) ? SungAgain::same : SungAgain::other;
}

NoteList mergeRecording (const NoteList& old, const SungTake& oldTake, const NoteList& fresh, const SungTake& now, SungTake::Range heard,
                         SungTake::Range range, std::uint32_t& nextId)
{
    raise (nextId, old);
    if (range.empty()) return old;

    // A note at the edge of the pass that ended only because the recording did: now it goes on.
    const auto wasCutOff = [&] (const Note& n)
    {
        const bool atStart = n.end < heard.start + shortestNote;
        if (! atStart && n.start <= heard.end - shortestNote) return false;
        const double edge = atStart ? n.end : n.start, outward = atStart ? 1.0 : -1.0;
        bool goesOn = false;
        for (double d = 0.0025; d < shortestNote; d += SungTake::frameSeconds)
        {
            if (oldTake.at (edge + outward * d).midi >= 0.0f) return false;
            goesOn = goesOn || now.at (edge + outward * d).midi >= 0.0f;
        }
        return goesOn;
    };

    NoteList kept, rest;
    for (const auto& n : old)
    {
        const bool stays = overlapOf (n, range) > tiny && isTouched (n) && ! wasCutOff (n)
                        && compareSung (common ({ n.start, n.end }, heard), oldTake, now) != SungAgain::other;
        (stays ? kept : rest).push_back (n);
    }
    if (kept.empty()) return mergeNotes (old, fresh, range, nextId);

    // What the kept notes leave of the new ones. Next to them there may be a hole that was made by hand: where the voice was there before
    // but no note, there is none now either.
    NoteList pieces;
    const auto add = [&] (Note n, double from, double to)
    {
        n.start = from;
        n.end = to;
        if (lengthOf (n) < shortestNote) return;
        double covered = 0.0;
        for (const auto& o : rest) covered += std::max (0.0, overlapOf (o, n));
        if (covered < 0.5 * lengthOf (n) && compareSung ({ from, to }, oldTake, now) == SungAgain::same) return;
        n.sung = sungCentre (now, from, to, n.sung);
        pieces.push_back (n);
    };
    auto next = kept.begin();
    for (const auto& f : fresh)
    {
        while (next != kept.end() && next->end <= f.start) ++next;
        if (next == kept.end() || next->start >= f.end) { pieces.push_back (f); continue; }
        double from = f.start;
        for (auto k = next; k != kept.end() && k->start < f.end; ++k)
        {
            if (k->start > from) add (f, from, k->start);
            from = std::max (from, k->end);
        }
        if (from < f.end) add (f, from, f.end);
    }

    auto result = mergeNotes (rest, pieces, range, nextId);
    result.insert (result.end(), kept.begin(), kept.end());
    std::stable_sort (result.begin(), result.end(), earlier);
    return result;
}

//------------------------------------------------------------------------------------------------------------------------------------

NoteList mergeNotes (const NoteList& old, const NoteList& fresh, SungTake::Range range, std::uint32_t& nextId)
{
    raise (nextId, old);
    if (range.empty()) return old;                           // also NaN

    NoteList result, replaced, added;
    result.reserve (old.size() + fresh.size() + 1);

    for (const auto& n : old)
    {
        if (n.end <= range.start + tiny || n.start >= range.end - tiny) { result.push_back (n); continue; }

        // What sticks out stays, unless it is a mere splinter.
        const bool before = range.start - n.start >= shortestNote - tiny, after = n.end - range.end >= shortestNote - tiny;
        if (before) { result.push_back (n); result.back().end = range.start; }
        if (after)  { result.push_back (n); result.back().start = range.end; if (before) result.back().id = nextId++; }
        if (isEdited (n))
        {
            replaced.push_back (n);
            replaced.back().start = std::max (n.start, range.start);
            replaced.back().end = std::min (n.end, range.end);
        }
    }

    for (auto n : fresh)
    {
        n.start = std::max (n.start, range.start);
        n.end = std::min (n.end, range.end);
        if (! (n.end > n.start)) continue;                   // also NaN
        added.push_back (n);
    }
    std::stable_sort (added.begin(), added.end(), earlier);
    for (size_t i = 1; i < added.size(); ++i) added[i].start = std::max (added[i].start, added[i - 1].end);
    added.erase (std::remove_if (added.begin(), added.end(), [] (const Note& n) { return ! (n.end > n.start); }), added.end());

    // An edit goes to the new note that covers most of the old one, and to further ones that are clearly parts of it: mostly inside it
    // and on its pitch (the same note, only cut differently this time). A new note wanted by several takes the one it shares most time with.
    std::vector<double> best (added.size(), 0.0);
    size_t first = 0;
    for (const auto& o : replaced)
    {
        while (first < added.size() && added[first].end <= o.start) ++first;
        size_t main = added.size();
        double most = 0.0;
        for (size_t i = first; i < added.size() && added[i].start < o.end; ++i)
            if (const double shared = overlapOf (o, added[i]); shared > most) { most = shared; main = i; }

        for (size_t i = first; i < added.size() && added[i].start < o.end; ++i)
        {
            const double shared = overlapOf (o, added[i]);
            const bool   part = shared >= 0.5 * lengthOf (added[i]) && std::abs (added[i].sung - o.sung) < 0.7f;
            const bool   mostly = i == main && shared >= 0.5 * std::min (lengthOf (o), lengthOf (added[i]));
            if ((part || mostly) && shared > best[i])
            {
                best[i] = shared;
                takeEdit (added[i], o);
            }
        }
    }

    for (auto& n : added) n.id = nextId++;
    result.insert (result.end(), added.begin(), added.end());
    std::stable_sort (result.begin(), result.end(), earlier);
    return result;
}

bool splitNote (NoteList& list, std::uint32_t id, double at, const SungTake& take, std::uint32_t& nextId)
{
    const auto n = find (list, id);
    if (n == list.end() || ! (at - n->start >= shortestNote - tiny) || ! (n->end - at >= shortestNote - tiny)) return false;

    raise (nextId, list);
    Note left = *n, right = *n;
    left.end = right.start = at;
    left.byHand = right.byHand = true;
    right.id = nextId++;
    left.sung  = sungCentre (take, left.start, left.end, n->sung);
    right.sung = sungCentre (take, right.start, right.end, n->sung);
    *n = left;
    list.insert (n + 1, right);
    return true;
}

bool joinNotes (NoteList& list, std::uint32_t first, std::uint32_t second, const SungTake& take)
{
    auto a = find (list, first), b = find (list, second);
    if (a == list.end() || b == list.end() || a == b) return false;
    if (b < a) std::swap (a, b);
    if (b - a != 1) return false;

    const Note& longer = lengthOf (*b) > lengthOf (*a) + tiny ? *b : *a;
    Note joined = longer;
    joined.id = first;
    joined.byHand = true;
    joined.start = a->start;
    joined.end = b->end;
    joined.sung = sungCentre (take, joined.start, joined.end, longer.sung);
    *a = joined;
    list.erase (b);
    return true;
}

bool moveBoundary (NoteList& list, std::uint32_t id, bool startEdge, double to, const SungTake& take)
{
    const auto n = find (list, id);
    if (n == list.end() || std::isnan (to)) return false;

    // The edge may go as far as both notes keep their minimum. A note that is shorter already cannot shrink further.
    const auto spare = [] (const Note& x) { return std::max (0.0, lengthOf (x) - shortestNote); };
    const bool hasNeighbour = startEdge ? n != list.begin() : n + 1 != list.end();
    const auto neighbour = ! hasNeighbour ? n : startEdge ? n - 1 : n + 1;
    double& edge = startEdge ? n->start : n->end;

    if (startEdge) to = std::clamp (to, hasNeighbour ? neighbour->end - spare (*neighbour) : -farthest, n->start + spare (*n));
    else           to = std::clamp (to, n->end - spare (*n), hasNeighbour ? neighbour->start + spare (*neighbour) : farthest);
    if (std::abs (to - edge) < tiny) return false;

    // Two notes that touch share the edge, whichever way it goes. Otherwise the neighbour only gives way when it is reached.
    if (hasNeighbour)
    {
        double& other = startEdge ? neighbour->end : neighbour->start;
        if (std::abs (other - edge) < 1.0e-6 || (startEdge ? to < other : to > other))
        {
            other = to;
            neighbour->byHand = true;
            neighbour->sung = sungCentre (take, neighbour->start, neighbour->end, neighbour->sung);
        }
    }
    edge = to;
    n->byHand = true;
    n->sung = sungCentre (take, n->start, n->end, n->sung);
    return true;
}

void sanitise (NoteList& list, std::uint32_t& nextId)
{
    const auto useless = [] (const Note& n) { return ! (std::abs (n.start) < farthest && std::abs (n.end) < farthest && n.end > n.start); };
    list.erase (std::remove_if (list.begin(), list.end(), useless), list.end());
    std::stable_sort (list.begin(), list.end(), earlier);

    size_t kept = 0;
    for (size_t i = 0; i < list.size(); ++i)
    {
        Note n = list[i];
        if (kept > 0)
        {
            Note& last = list[kept - 1];
            if (n.start < last.end)
            {
                if (n.start - last.start >= shortestNote) last.end = n.start;
                else                                      n.start = last.end;
            }
            if (! (n.end > n.start)) continue;
        }

        const bool hasTarget = std::isfinite (n.target);
        if (n.mode != NoteMode::fixed && n.mode != NoteMode::asSung) n.mode = NoteMode::automatic;
        if (n.mode == NoteMode::fixed && ! hasTarget) n.mode = NoteMode::automatic;
        n.target = hasTarget ? std::clamp (n.target, 0.0f, 127.0f) : 0.0f;
        n.sung = std::isfinite (n.sung) ? std::clamp (n.sung, 0.0f, 127.0f) : n.mode == NoteMode::fixed ? n.target : 60.0f;
        n.retuneMs = n.retuneMs >= 0.0f ? std::min (n.retuneMs, 400.0f) : -1.0f;
        n.vibrato = std::isfinite (n.vibrato) ? std::clamp (n.vibrato, -1.0f, 1.0f) : 0.0f;
        list[kept++] = n;
    }
    list.resize (kept);

    // Numbers close to the end of the range cannot be continued: start over.
    std::unordered_set<std::uint32_t> used;
    bool restart = nextId >= 0xf0000000u;
    for (const auto& n : list) restart = restart || n.id >= 0xf0000000u;
    if (restart) nextId = 1;
    else         raise (nextId, list);
    for (auto& n : list)
        if (restart || n.id == 0 || ! used.insert (n.id).second) n.id = nextId++;
}
} // namespace ovt
