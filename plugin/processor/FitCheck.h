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
    };

    void clear();
    void add (const SungPoint*, int count);                    // as it is sung; may jump
    void hostStopped (const SungTake&);                        // things may have been changed: what fitted before counts less
    void takeChanged() noexcept                                { untilSearch = 0; lastShift = 0.0; }
    bool wantsToJudge() const noexcept                         { return news >= 100; }     // half a second has come since the last time
    Answer judge (const SungTake&, Answer before);             // without enough to compare it stays as it was

private:
    struct Frame { long long k; float midi; };                 // k in units of SungTake::frameSeconds
    struct Score { double value = 0.0, seconds = 0.0; };       // 0..1, and how much voice it is based on

    Score score (const SungTake&, double seconds) const;       // of the last so many seconds with a voice in both
    double shiftFor (const SungTake&);                         // findShift(), but not more often than useful
    double findShift (const SungTake&) const;

    std::vector<Frame> heard;                                  // in the order it was sung, no time twice
    int news = 0, untilSearch = 0;                             // frames
    double lastShift = 0.0;
};
} // namespace ovt
