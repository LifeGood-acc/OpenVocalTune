#pragma once
// Does what is sung now belong to the recording that the notes were made from? Edits would hit the wrong words after the audio was moved in the
// host, after a change of tempo, or with the preset of another song. Message thread.
//
// Compared are the melodies, octaves folded: another tracking mode, another plug-in before this one, noise or a second take of the same melody
// shall not count as another voice. The figures come from measurements on 18 recordings of singing and speech: the same voice scored at least
// 0.67 in every stretch of 3 s, a second take 0.57, while 99 % of all pairs of different songs stayed below 0.3.
#include "notes/Notes.h"

namespace ovt
{
class FitCheck
{
public:
    struct Answer
    {
        bool   off = false;                                    // clearly another melody, or the same one at another time
        double shift = 0.0;                                    // seconds by which moving the recording would make it fit, 0 = no clear answer
        bool   away = false;                                   // off, but only because the voice is now where nothing was recorded: whatever
    };                                                         // is sung in the old place may still be right

    void clear();
    void add (const SungPoint*, int count);                    // as it is sung; may jump
    void hostStopped (const SungTake&);                        // things may have been changed: what fitted before counts less
    void takeChanged() noexcept                                { untilSearch = untilLoopSearch = 0; lastShift = 0.0; }
    bool wantsToJudge() const noexcept                         { return news >= 100; }     // half a second has come since the last time
    Answer judge (const SungTake&, Answer before);             // without enough to compare it stays as it was

private:
    struct Frame { long long k; float midi; };                 // k in units of SungTake::frameSeconds
    using Frames = std::vector<Frame>;
    struct Score
    {
        double value = 0.0;                                    // 0..1
        double seconds = 0.0, distinct = 0.0;                  // with a voice in both; distinct: a round of a loop does not count again
        size_t from = 0;                                       // the frames it is based on begin here
    };

    static Score score (const Frames&, const SungTake&, double seconds, long long shift = 0);    // of the last so many seconds with a voice in both
    static double findShift (const Frames&, const SungTake&, double least);                     // least: seconds of voice it needs
    static bool sameSinging (const Frames&, const SungTake&, double shift);
    static Frames withoutRepeats (Frames::const_iterator, Frames::const_iterator);
    double shiftFor (const SungTake&);                         // findShift(), but not more often than useful
    Answer judgeLoop (const SungTake&);
    Answer judgeAway (const SungTake&, Answer before);

    Frames heard;                                              // in the order it was sung, no time twice: the last one counts
    Frames played;                                             // since the host stopped, with every round of a loop
    int news = 0, untilSearch = 0, untilLoopSearch = 0;        // frames
    double lastShift = 0.0;
};
} // namespace ovt
