#pragma once
// Internal to dsp/notes: which pitch the ear takes for the part of a recording between two times.
#include "Notes.h"

namespace ovt
{
constexpr double shortestNote = 0.030;       // seconds; what editing by hand can shrink a note to

// MIDI number at A = 440 Hz, or `fallback` where nothing was voiced.
float sungCentre (const SungTake&, double start, double end, float fallback);
float sungCentre (const std::vector<float>& midi, const std::vector<float>& level, float fallback);   // voiced frames in order

inline bool isEdited (const Note& n) noexcept { return n.mode != NoteMode::automatic || n.retuneMs >= 0.0f || n.vibrato < 0.0f || n.vibrato > 0.0f; }
} // namespace ovt
