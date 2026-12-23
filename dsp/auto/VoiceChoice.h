#pragma once
// Which voice type to set after "Auto": the measured one, or the user's own when too little was heard to tell.
#include "AutoSetup.h"

namespace ovt
{
// A held note or two say where these notes are, not where the voice goes. Any phrase of 7 s of real singing (120 excerpts of 40 clips) spans
// at least 5.2 semitones between the 5th and the 95th percentile.
inline bool voiceTypeIsKnown (const AutoResult& r) noexcept
{
    return r.ready && r.voice.lowMidi > 0.0f && r.voice.highMidi - r.voice.lowMidi >= 4.0f && r.voice.secondsVoiced >= 4.0f;
}

inline bool voiceTypeCovers (VoiceType t, const VoiceProfile& v) noexcept
{
    const auto range = rangeFor (t);
    return v.lowMidi >= hzToMidi (range.minHz) && v.highMidi <= hzToMidi (range.maxHz);
}

// `proposed` is what AutoSetup::propose() returned, `current` the user's setting. An unsure proposal only replaces a setting that cannot
// even follow the notes heard.
inline VoiceType chooseVoiceType (const AutoResult& proposed, VoiceType current) noexcept
{
    if (voiceTypeIsKnown (proposed)) return proposed.voiceType;
    return proposed.voice.lowMidi > 0.0f && ! voiceTypeCovers (current, proposed.voice) ? proposed.voiceType : current;
}
} // namespace ovt
