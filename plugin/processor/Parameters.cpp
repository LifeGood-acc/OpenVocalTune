#include "Parameters.h"
#include "../../dsp/correct/PitchCorrector.h"

namespace ovt::param
{
juce::String idOf (int index)
{
    if (index >= note0 && index < note0 + 12)
        return juce::String (id::notePrefix) + juce::String (index - note0);

    switch (index)
    {
        case voice:      return id::voice;
        case quality:    return id::quality;
        case key:        return id::key;
        case scale:      return id::scale;
        case retune:     return id::retune;
        case transition: return id::transition;
        case humanize:   return id::humanize;
        case flex:       return id::flex;
        case amount:     return id::amount;
        case tracking:   return id::tracking;
        case natVibrato: return id::natVibrato;
        case transpose:  return id::transpose;
        case detune:     return id::detune;
        case concertA:   return id::concertA;
        case formant:    return id::formant;
        case throat:     return id::throat;
        case vibShape:   return id::vibShape;
        case vibRate:    return id::vibRate;
        case vibDepth:   return id::vibDepth;
        case vibOnset:   return id::vibOnset;
        case midiMode:   return id::midiMode;
        case keyLink:    return id::keyLink;
        case mix:        return id::mix;
        case gain:       return id::gain;
        case bypass:     return id::bypass;
        default:         break;
    }

    jassertfalse;
    return {};
}

namespace
{
using Range = juce::NormalisableRange<float>;

const juce::StringArray keyNames   { "C", "C#", "D", "Eb", "E", "F", "F#", "G", "Ab", "A", "Bb", "B" };
const juce::StringArray scaleNames { "Major", "Natural Minor", "Harmonic Minor", "Melodic Minor", "Chromatic", "Major Pentatonic",
                                     "Minor Pentatonic", "Blues", "Dorian", "Phrygian", "Lydian", "Mixolydian", "Locrian",
                                     "Whole Tone", "Custom" };

juce::ParameterID pid (int index)   { return { idOf (index), 1 }; }

/*  Every value is the float closest to a whole number of steps, the same on every processor. juce's own snapping computes
    start + interval * n, which Apple silicon fuses into one rounding: 0 dB then becomes 0.00000036 dB, and "neutral" settings are
    not neutral any more. `centre` != 0: the value in the middle of the knob.
*/
Range steps (float lo, float hi, int perUnit, float centre = 0.0f)
{
    const double skew = juce::exactlyEqual (centre, 0.0f) ? 1.0 : std::log (0.5) / std::log ((double) (centre - lo) / (double) (hi - lo));

    Range r { lo, hi,
              [skew] (float a, float b, float p)
              {
                  const double x = juce::jlimit (0.0, 1.0, (double) p);
                  return (float) (a + ((double) b - a) * (juce::exactlyEqual (skew, 1.0) ? x : std::pow (x, 1.0 / skew)));
              },
              [skew] (float a, float b, float v)
              {
                  const double x = juce::jlimit (0.0, 1.0, ((double) v - a) / ((double) b - a));
                  return (float) (juce::exactlyEqual (skew, 1.0) ? x : std::pow (x, skew));
              },
              [perUnit] (float a, float b, float v)
              {
                  return juce::jlimit (a, b, (float) (std::round ((double) v * perUnit) / perUnit));
              } };
    r.interval = 1.0f / (float) perUnit;                           // for sliders and hosts that ask
    return r;
}

juce::String limited (const juce::String& s, int maxLength)
{
    return maxLength > 0 ? s.substring (0, maxLength) : s;
}

// Fixed decimals, optional explicit sign, no "-0".
juce::String number (float v, int decimals, bool withSign)
{
    const auto s = juce::String (v, decimals);

    if (juce::exactlyEqual (s.getFloatValue(), 0.0f))
        return juce::String (0.0f, decimals);

    return withSign && v > 0.0f ? "+" + s : s;
}

// Accepts what people type: "12", "12 ms", "+3 st", "5,5".
float parseNumber (const juce::String& text)
{
    const auto v = text.trim().replaceCharacter (',', '.').getFloatValue();
    return std::isfinite (v) ? v : 0.0f;
}

// decimals < 0: |decimals| digits, but only when there is a fraction to show
std::unique_ptr<juce::RangedAudioParameter> number (int index, const char* name, const Range& range, float def, const char* unit,
                                                    int decimals, bool withSign = false)
{
    auto toText = [decimals, withSign] (float v, int maxLength)
    {
        const bool whole = std::abs (v - std::round (v)) < 0.005f;
        return limited (number (v, decimals >= 0 ? decimals : (whole ? 0 : -decimals), withSign), maxLength);
    };

    return std::make_unique<juce::AudioParameterFloat> (pid (index), name, range, def,
                                                        juce::AudioParameterFloatAttributes().withLabel (unit)
                                                                                             .withStringFromValueFunction (toText)
                                                                                             .withValueFromStringFunction (parseNumber));
}

std::unique_ptr<juce::RangedAudioParameter> choice (int index, const char* name, const juce::StringArray& items, int def,
                                                    bool automatable = true)
{
    return std::make_unique<juce::AudioParameterChoice> (pid (index), name, items, def,
                                                         juce::AudioParameterChoiceAttributes().withAutomatable (automatable));
}

// juce::AudioParameterBool reports back whatever fraction the host wrote; this one always is 0 or 1, so sessions restore exactly.
struct Switch final : public juce::AudioParameterBool
{
    using juce::AudioParameterBool::AudioParameterBool;
    float getValue() const override   { return get() ? 1.0f : 0.0f; }
};

std::unique_ptr<juce::RangedAudioParameter> onOff (int index, const juce::String& name, bool def, bool automatable = true)
{
    auto toText   = [] (bool b, int maxLength)     { return limited (b ? "On" : "Off", maxLength); };
    auto fromText = [] (const juce::String& s)
    {
        const auto t = s.trim();
        return t.equalsIgnoreCase ("on") || t.equalsIgnoreCase ("yes") || t.equalsIgnoreCase ("true") || t.getFloatValue() >= 0.5f;
    };

    return std::make_unique<Switch> (pid (index), name, def,
                                     juce::AudioParameterBoolAttributes().withAutomatable (automatable)
                                                                         .withStringFromValueFunction (toText)
                                                                         .withValueFromStringFunction (fromText));
}

std::unique_ptr<juce::RangedAudioParameter> semitones (int index, const char* name, int lo, int hi)
{
    auto toText   = [] (int v, int maxLength)      { return limited (v > 0 ? "+" + juce::String (v) : juce::String (v), maxLength); };
    auto fromText = [] (const juce::String& s)     { return juce::roundToInt (juce::jlimit (-1000.0f, 1000.0f, parseNumber (s))); };

    return std::make_unique<juce::AudioParameterInt> (pid (index), name, lo, hi, 0,
                                                      juce::AudioParameterIntAttributes().withLabel ("st")
                                                                                         .withStringFromValueFunction (toText)
                                                                                         .withValueFromStringFunction (fromText));
}
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout createLayout (bool midiVariant)
{
    jassert (scaleNames.size() == (int) Scale::count);

    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    auto group = [] (const char* groupId, const char* name)
    {
        return std::make_unique<juce::AudioProcessorParameterGroup> (groupId, name, "|");
    };

    // Voice type and quality change the latency, which no host can follow from automation: they are settings, not automation lanes.
    auto input = group ("g_input", "Input");
    input->addChild (choice (voice,   "Voice Type", { "Soprano", "Alto/Tenor", "Low Male", "Instrument", "Bass Instrument" }, 1, false));
    input->addChild (choice (quality, "Quality",    { "Low Latency", "High Quality", "Live" }, 1, false));

    auto scales = group ("g_scale", "Scale");
    scales->addChild (choice (key,   "Key",   keyNames, 0));
    scales->addChild (choice (scale, "Scale", scaleNames, (int) Scale::chromatic));

    for (int i = 0; i < 12; ++i)
        scales->addChild (onOff (note0 + i, "Note " + keyNames[i], true));

    auto correction = group ("g_correction", "Correction");
    correction->addChild (number (retune,     "Retune Speed",    steps (0.0f, 400.0f, 10, 50.0f), 20.0f, "ms", -1));
    correction->addChild (number (transition, "Note Transition", steps (0.0f, 400.0f, 10, 50.0f), 0.0f, "ms", -1));
    correction->addChild (number (humanize,   "Humanize",        steps (0.0f, 100.0f, 10),    0.0f, "%", -1));
    correction->addChild (number (flex,       "Flex",            steps (0.0f, 100.0f, 10),    0.0f, "%", -1));
    correction->addChild (number (amount,     "Amount",          steps (0.0f, 100.0f, 10),  100.0f, "%", -1));
    correction->addChild (number (tracking,   "Tracking",        steps (0.0f, 100.0f, 10),   50.0f, "%", -1));
    correction->addChild (number (natVibrato, "Natural Vibrato", steps (-100.0f, 100.0f, 10), 0.0f, "%", -1, true));

    auto pitch = group ("g_pitch", "Pitch");
    pitch->addChild (semitones (transpose, "Transpose", -24, 24));
    pitch->addChild (number (detune,   "Detune",    steps (-100.0f, 100.0f, 10),  0.0f, "ct", -1, true));
    pitch->addChild (number (concertA, "Concert A", steps (415.0f, 466.0f, 10), 440.0f, "Hz", 1));

    auto formants = group ("g_formant", "Formant");
    formants->addChild (onOff (formant, "Formant Preserve", true));
    formants->addChild (number (throat, "Throat", steps (-12.0f, 12.0f, 100), 0.0f, "st", 2, true));

    auto vibrato = group ("g_vibrato", "Vibrato");
    vibrato->addChild (choice (vibShape, "Vibrato Shape", { "Off", "Sine", "Ramp", "Square" }, 0));
    vibrato->addChild (number (vibRate,  "Vibrato Rate",  steps (0.1f, 10.0f, 100, 4.0f),      5.5f, "Hz", 2));
    vibrato->addChild (number (vibDepth, "Vibrato Depth", steps (0.0f, 200.0f, 10),                30.0f, "ct", -1));
    vibrato->addChild (number (vibOnset, "Vibrato Onset", steps (0.0f, 2000.0f, 1, 500.0f), 300.0f, "ms", 0));

    auto midi = group ("g_midi", "MIDI");
    // Whoever inserts the MIDI variant wants to play the notes. The plain variant only carries the parameter along.
    midi->addChild (choice (midiMode, "MIDI Mode", { "Off", "MIDI Target" }, midiVariant ? 1 : 0, midiVariant));

    // A switch for the user, not for automation: it decides whether "OVT Key" may change key and scale here.
    auto link = group ("g_link", "Key Link");
    link->addChild (onOff (keyLink, "Key Link", true, false));

    auto output = group ("g_output", "Output");
    output->addChild (number (mix,  "Mix",         steps (0.0f, 100.0f, 10), 100.0f, "%", -1));
    output->addChild (number (gain, "Output Gain", steps (-24.0f, 12.0f, 10),  0.0f, "dB", 1, true));
    output->addChild (onOff (bypass, "Bypass", false));

    layout.add (std::move (input), std::move (scales), std::move (correction), std::move (pitch), std::move (formants),
                std::move (vibrato), std::move (midi), std::move (link), std::move (output));
    return layout;
}
} // namespace ovt::param
