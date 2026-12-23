// The edited notes as the audio thread sees them.
#include "Notes.h"
#include <algorithm>
#include <cmath>

namespace ovt
{
NoteMap::NoteMap (const NoteList& all)
{
    for (const auto& n : all)
    {
        const bool changes = n.mode != NoteMode::automatic || n.retuneMs >= 0.0f || std::abs (n.vibrato) > 0.0f;
        if (changes && std::isfinite (n.start) && std::isfinite (n.end) && n.end > n.start) notes.push_back (n);
    }
    // at() relies on order and no overlap. The list promises both, so this normally changes nothing.
    std::stable_sort (notes.begin(), notes.end(), [] (const Note& a, const Note& b) { return a.start < b.start; });
    for (size_t i = 1; i < notes.size(); ++i) notes[i - 1].end = std::min (notes[i - 1].end, notes[i].start);
    notes.erase (std::remove_if (notes.begin(), notes.end(), [] (const Note& n) { return ! (n.end > n.start); }), notes.end());
}

const Note* NoteMap::at (double time, int& hint) const noexcept
{
    // The cursor is the first note that ends after `time`: it stays put during a note and during the gap before the next one.
    const int size = static_cast<int> (notes.size());
    if (size == 0 || std::isnan (time)) return nullptr;
    const auto note = [this] (int i) -> const Note& { return notes[static_cast<size_t> (i)]; };

    int i = hint;
    bool found = false;
    if (i >= 0 && i <= size && (i == 0 || note (i - 1).end <= time))
        for (int steps = 0; steps < 3 && ! found; ++steps)
        {
            if (i == size || note (i).end > time) found = true;
            else ++i;
        }

    if (! found)
        i = static_cast<int> (std::upper_bound (notes.begin(), notes.end(), time, [] (double t, const Note& n) { return t < n.end; }) - notes.begin());

    hint = i;
    return i < size && note (i).start <= time ? &note (i) : nullptr;
}
} // namespace ovt
