// Everything that changes a list of notes: re-recording, cutting, joining, moving edges, repairing what a session file brings.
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
double overlapOf (const Note& a, const Note& b) noexcept { return std::min (a.end, b.end) - std::max (a.start, b.start); }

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
} // namespace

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
            neighbour->sung = sungCentre (take, neighbour->start, neighbour->end, neighbour->sung);
        }
    }
    edge = to;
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
