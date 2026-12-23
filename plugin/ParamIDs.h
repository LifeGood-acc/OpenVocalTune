#pragma once
// Parameter contract between processor and UI. Owned by the lead: do not edit. IDs are frozen once shipped.
namespace ovt::id
{
//  id                                   type / range / default
inline constexpr auto voice        = "voice";        // choice Soprano|Alto/Tenor|Low Male|Instrument|Bass Instrument  (1)
inline constexpr auto quality      = "quality";      // choice Low Latency|High Quality|Live  (1)
inline constexpr auto key          = "key";          // choice C|C#|D|Eb|E|F|F#|G|Ab|A|Bb|B  (0)
inline constexpr auto scale        = "scale";        // choice, order of ovt::Scale, last = Custom  (chromatic)
inline constexpr auto notePrefix   = "note";         // note0..note11 bool, absolute pitch class, only active when scale == Custom  (true)
inline constexpr auto retune       = "retune";       // 0..400 ms, skewed  (20)
inline constexpr auto transition   = "transition";   // 0..400 ms, skewed: glide to the next note; below retune = as retune  (0)
inline constexpr auto humanize     = "humanize";     // 0..100 %  (0)
inline constexpr auto flex         = "flex";         // 0..100 %  (0)
inline constexpr auto amount       = "amount";       // 0..100 %  (100)
inline constexpr auto tracking     = "tracking";     // 0..100 %  (50)
inline constexpr auto natVibrato   = "natvibrato";   // -100..100 %  (0)
inline constexpr auto transpose    = "transpose";    // -24..24 st, integer  (0)
inline constexpr auto detune       = "detune";       // -100..100 cent  (0)
inline constexpr auto concertA     = "concerta";     // 415..466 Hz  (440)
inline constexpr auto formant      = "formant";      // bool formant preserve  (true)
inline constexpr auto throat       = "throat";       // -12..12 st formant shift  (0)
inline constexpr auto vibShape     = "vibshape";     // choice Off|Sine|Ramp|Square  (0)
inline constexpr auto vibRate      = "vibrate";      // 0.1..10 Hz  (5.5)
inline constexpr auto vibDepth     = "vibdepth";     // 0..200 cent  (30)
inline constexpr auto vibOnset     = "vibonset";     // 0..2000 ms  (300)
inline constexpr auto midiMode     = "midimode";     // choice Off|MIDI Target; exists in both variants, shown only in the MIDI variant  (0)
inline constexpr auto keyLink      = "keylink";      // bool, not automatable: accept keys sent by "OVT Key"  (true)
inline constexpr auto mix          = "mix";          // 0..100 %  (100)
inline constexpr auto gain         = "gain";         // -24..12 dB  (0)
inline constexpr auto bypass       = "bypass";       // bool, returned by getBypassParameter()  (false)
}
