#pragma once
// Editing notes by hand: what was sung (recorded against the host's timeline) and what each note shall become.
// JUCE-free contract between engine, processor and editor. Owned by the lead: do not edit.
//
// How it works: "Record" captures the pitch while the host plays. findNotes() cuts it into notes. The user moves notes; while the host
// plays, the engine takes the target of an edited note instead of choosing one from the scale. No audio is stored, and timing never changes.
//
// Time   = seconds on the host's timeline (sample position / sample rate) of the INPUT signal.
// Pitch  = `sung` values are MIDI numbers at A = 440 Hz, whatever Concert A says. `target` counts from Concert A: 69.0 is always in tune
//          with the current Concert A, fractions are cents.
#include <cstdint>
#include <stddef.h>
#include <vector>

namespace ovt
{
struct SungPoint { double time = 0.0; float midi = -1.0f, level = 0.0f; };      // -1 = unvoiced; level = linear peak

enum class NoteMode : std::uint8_t
{
    automatic,      // like Live: the scale decides. Every note starts like this
    fixed,          // `target` decides
    asSung          // no correction in this note (transpose, detune, throat etc. still apply)
};

struct Note
{
    std::uint32_t id = 0;                    // unique within a NoteList, stable across edits, 0 = none
    double   start = 0.0, end = 0.0;         // start < end; notes never overlap
    float    sung = 0.0f;                    // centre of what was sung, for display and for snapping
    NoteMode mode = NoteMode::automatic;
    float    target = 0.0f;                  // for NoteMode::fixed
    float    retuneMs = -1.0f;               // -1 = as the Retune speed knob; else 0..400. Not for asSung
    float    vibrato = 0.0f;                 // -1..1, added to the Natural knob: damp / boost the vibrato that was sung
    bool     byHand = false;                 // cut by hand: split, joined, or an edge was moved. Recording the same voice again keeps the cut
};

using NoteList = std::vector<Note>;          // sorted by start

// The recording: one frame every 5 ms at index round (time / frameSeconds). Message thread only.
class SungTake
{
public:
    static constexpr double frameSeconds = 0.005;
    static constexpr double maxSeconds   = 20.0 * 60.0;                          // recorded frames, not the length of the song
    struct Frame { float midi = -1.0f, level = 0.0f; };
    struct Range { double start = 0.0, end = 0.0; bool empty() const noexcept { return ! (end > start); } };

    void  clear();
    Range add (const SungPoint*, int count);                                    // overwrites; returns what was touched. Ignores garbage (NaN, huge times)
    void  erase (Range);                                                        // as if never recorded
    void  shift (double seconds);                                               // moves everything, by whole frames
    bool  empty() const noexcept;
    double seconds() const noexcept;                                            // recorded frames, at most maxSeconds
    Range extent() const noexcept;                                              // first .. last recorded frame
    bool  recordedAt (double time) const noexcept;
    Frame at (double time) const noexcept;                                      // {-1, 0} where nothing was recorded
    // For drawing: calls f (time, Frame) for the recorded frames in the range, in order.
    template <class F> void visit (Range r, F&& f) const
    {
        for (const auto& c : chunks)
            for (size_t i = 0; i < c.frames.size(); ++i)
            {
                const double t = static_cast<double> (c.first + static_cast<long long> (i)) * frameSeconds;
                if (t >= r.end) break;
                if (t >= r.start) f (t, c.frames[i]);
            }
    }

    std::vector<std::uint8_t> save() const;                                     // compact (pitch to 1 cent, level to 1 dB), versioned
    bool load (const std::uint8_t*, size_t);                                    // false = damaged; leaves the take empty. Never trusts sizes

private:
    struct Chunk { long long first = 0; std::vector<Frame> frames; };           // sorted, gaps between them
    std::vector<Chunk> chunks;
};

// Cuts a range of the take into notes: rests, new syllables on the same pitch, pitch changes. Slides belong to the note they lead to,
// vibrato stays one note, half-spoken parts give few long notes rather than confetti. ids are 0: the caller numbers them.
NoteList findNotes (const SungTake&, SungTake::Range);

// After a new recording: notes inside `range` are replaced by `fresh`; an edited old note hands its edit to the fresh note it mostly overlaps.
// Notes that only touch the range are kept or trimmed. Numbers new notes from nextId on and raises it.
NoteList mergeNotes (const NoteList& old, const NoteList& fresh, SungTake::Range, std::uint32_t& nextId);

// What a new recording says about a stretch of an older one. `same`: the same melody at the same time, not necessarily the same performance.
enum class SungAgain { silent, same, other };
SungAgain compareSung (SungTake::Range, const SungTake& old, const SungTake& now);

// mergeNotes for a pass that may repeat what was recorded before: notes with an edit or cut by hand stay exactly as they are where the new
// recording has no voice or the same voice again. `now` holds only what the pass has recorded, `heard` is the stretch it has covered: `range`
// without what a note held across its edge adds.
NoteList mergeRecording (const NoteList& old, const SungTake& oldTake, const NoteList& fresh, const SungTake& now, SungTake::Range heard,
                         SungTake::Range range, std::uint32_t& nextId);
bool isTouched (const Note&) noexcept;                                           // has an edit or was cut by hand

// Pure edits. Return false (list unchanged) if they make no sense. The result is always sorted and free of overlaps.
bool splitNote (NoteList&, std::uint32_t id, double at, const SungTake&, std::uint32_t& nextId);     // both parts keep the edit and get a new `sung`
bool joinNotes (NoteList&, std::uint32_t first, std::uint32_t second, const SungTake&);              // neighbours; keeps the edit of the longer one
bool moveBoundary (NoteList&, std::uint32_t id, bool startEdge, double to, const SungTake&);         // a touching neighbour gives way, min. length 30 ms
void sanitise (NoteList&, std::uint32_t& nextId);                                                    // for lists read from a session

// What the audio thread reads: built on the message thread, never changed afterwards.
class NoteMap
{
public:
    NoteMap() = default;
    explicit NoteMap (const NoteList&);                                          // keeps only notes whose mode is not automatic or that have own settings
    bool empty() const noexcept { return notes.empty(); }
    const Note* at (double time, int& hint) const noexcept;                      // nullptr = no edited note there. hint: caller's cursor, any value is safe

private:
    NoteList notes;
};
} // namespace ovt
