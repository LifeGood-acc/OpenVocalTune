#include "Processor.h"
#include "Parameters.h"
#include "Presets.h"
#include "../ui/EditorFactory.h"
#include <optional>

#ifndef JucePlugin_Name
 #define JucePlugin_Name "OVT"
#endif

namespace ovt
{
static_assert (Processor::numParameters == (int) param::count);

namespace
{
constexpr auto stateTag       = "OVTState";
constexpr auto presetTag      = "OVTPreset";
constexpr auto valuesTag      = "Parameters";
constexpr auto originalTag    = "Original";
constexpr int  stateVersion   = 1;     // layout of the saved data
constexpr int  engineVersion  = 1;     // sound: raise when the same settings start to sound different
constexpr auto keyEditName    = "Key from OVT Key";
constexpr auto autoTag        = "Auto";
constexpr auto voiceTag       = "Voice";
constexpr auto autoEditName   = "Auto";
constexpr float clearKey      = 0.5f;  // from this confidence on the voice alone may decide the key
constexpr double tailReserve  = 0.25;  // seconds, on top of the longest latency
constexpr auto presetSuffix   = ".ovtpreset";
constexpr int  maxPresetBytes = 1 << 20;

bool isProjectSetting (int i) noexcept      // belongs to the song, not to the sound
{
    return i == param::key || i == param::scale || (i >= param::note0 && i < param::note0 + 12)
        || i == param::concertA || i == param::midiMode;
}

bool isInstanceSetting (int i) noexcept     // belongs to this plug-in slot: no preset and no A/B change touches it
{
    return i == param::bypass || i == param::keyLink;
}

bool isOwnedByPreset (int factoryIndex, int i)
{
    if (isInstanceSetting (i) || i == param::midiMode)             // a preset saved in the plain variant must not switch the MIDI variant off
        return false;

    if (! juce::isPositiveAndBelow (factoryIndex, (int) factoryPresets().size()))
        return true;

    if (i == param::voice || i == param::quality)
        return factoryPresets()[(size_t) factoryIndex].find (i).has_value();

    return ! isProjectSetting (i);
}

template <typename Values>
void keepInstanceSettings (Values& values, const Values& from)
{
    for (int i = 0; i < Processor::numParameters; ++i)
        if (isInstanceSetting (i))
            values[(size_t) i] = from[(size_t) i];
}

constexpr std::array<int, 10> autoParameters { param::voice, param::tracking, param::key, param::scale, param::retune,
                                              param::transition, param::humanize, param::flex, param::amount, param::natVibrato };
constexpr size_t autoVoice = 0, autoKey = 2, autoScale = 3;        // places in autoParameters

// Missing, unreadable and non-finite entries give nothing.
std::optional<double> readNumber (const juce::XmlElement& xml, const juce::String& name)
{
    const auto text = xml.getStringAttribute (name).trim();

    if (text.isEmpty() || ! text.containsOnly ("0123456789+-.eE") || ! text.containsAnyOf ("0123456789"))
        return {};

    const auto v = text.getDoubleValue();
    return std::isfinite (v) ? std::optional<double> (v) : std::nullopt;
}

// Everything a saved measurement consists of, with the range a sane one lies in.
template <typename Result, typename Visitor>
void visitMeasurement (Result& r, Visitor&& visit)
{
    visit ("confidence",     r.confidence,           0.0f, 1.0f);
    visit ("lowMidi",        r.voice.lowMidi,        0.0f, 127.0f);
    visit ("highMidi",       r.voice.highMidi,       0.0f, 127.0f);
    visit ("vibratoRate",    r.voice.vibratoRateHz,  0.0f, 20.0f);
    visit ("vibratoCents",   r.voice.vibratoCents,   0.0f, 1200.0f);
    visit ("drift",          r.voice.driftCents,     0.0f, 1200.0f);
    visit ("notesPerSecond", r.voice.notesPerSecond, 0.0f, 100.0f);
    visit ("breathiness",    r.voice.breathiness,    0.0f, 1.0f);
    visit ("secondsVoiced",  r.voice.secondsVoiced,  0.0f, 3600.0f);
    visit ("keyConfidence",  r.keyFromVoice.confidence, 0.0f, 1.0f);
    visit ("tracking",       r.tracking,             0.0f, 1.0f);
    visit ("retune",         r.retuneMs,             0.0f, 400.0f);
    visit ("transition",     r.transitionMs,         0.0f, 400.0f);
    visit ("humanize",       r.humanize,             0.0f, 1.0f);
    visit ("flex",           r.flexTune,             0.0f, 1.0f);
    visit ("amount",         r.amount,               0.0f, 1.0f);
    visit ("natvibrato",     r.naturalVibrato,       -1.0f, 1.0f);
}

bool onMessageThread() noexcept
{
    const auto* mm = juce::MessageManager::getInstanceWithoutCreating();
    return mm != nullptr && mm->isThisTheMessageThread();
}
} // namespace

//==================================================================================================
struct ScopedEdit
{
    explicit ScopedEdit (int& d) : depth (d)   { ++depth; }
    ~ScopedEdit()                              { --depth; }
    int& depth;
};

// Undoing touches only what the step itself changed, so automation that ran in between survives.
class Processor::EditAction final : public juce::UndoableAction
{
public:
    EditAction (Processor& p, Snapshot b, Snapshot a) : owner (p), before (std::move (b)), after (std::move (a)) {}

    bool perform() override      { owner.applyStep (before, after); return true; }
    bool undo() override         { owner.applyStep (after, before); return true; }
    int getSizeInUnits() override { return 1; }

private:
    Processor& owner;
    Snapshot before, after;
};

//==================================================================================================
Processor::Processor (ShifterKind kind)
    : AudioProcessor (BusesProperties().withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      undoManager (200, 20),
      apvts (*this, nullptr, "PARAMETERS", param::createLayout (isMidiVariant)),
      dsp (kind)
{
    for (int i = 0; i < numParameters; ++i)
    {
        const auto n  = (size_t) i;
        const auto pid = param::idOf (i);
        params[n] = apvts.getParameter (pid);
        raw[n]    = apvts.getRawParameterValue (pid);
        jassert (params[n] != nullptr && raw[n] != nullptr && params[n]->getParameterIndex() == i);
        defaults[n] = params[n]->convertFrom0to1 (params[n]->getDefaultValue());

        // The value tree starts skewed parameters a rounding error off (19.9999981 ms). Settle them, so that an undone edit
        // is exactly the start value again.
        if (! juce::exactlyEqual (raw[n]->load(), defaults[n]))
            params[n]->setValueNotifyingHost (params[n]->getDefaultValue());

        params[n]->addListener (this);
    }

    for (auto& s : slots)
    {
        s.values = s.presetValues = defaults;
        s.presetName = factoryPresetName (0);
    }

    slots[0].used = true;

    keyLink.onKey = [this] (const KeyMessage& m)
    {
        if (parameter (id::keyLink) >= 0.5f)
            applyKey (m);
        else
            uiChanges.sendChangeMessage();                         // the editor may offer it
    };
    startTimerHz (20);
}

Processor::~Processor()
{
    closingLock.close();
    keyLink.onKey = nullptr;
    stopTimer();

    for (auto* p : params)
        p->removeListener (this);
}

const juce::String Processor::getName() const                     { return JucePlugin_Name; }
juce::AudioProcessorParameter* Processor::getBypassParameter() const { return params[param::bypass]; }
juce::AudioProcessorEditor* Processor::createEditor()             { return ovt::createEditor (*this); }

//==================================================================================================
bool Processor::isBusesLayoutSupported (const BusesLayout& layout) const
{
    const auto mono = juce::AudioChannelSet::mono(), stereo = juce::AudioChannelSet::stereo();
    const auto in = layout.getMainInputChannelSet(), out = layout.getMainOutputChannelSet();

    return (in == mono && (out == mono || out == stereo)) || (in == stereo && out == stereo);
}

void Processor::prepareToPlay (double sampleRate, int maximumBlock)
{
    {
        const juce::ScopedLock sl (prepareLock);
        collectRecordingWithLock();                                // what was sung up to now, before the engine starts anew
        blockRate = sampleRate;
        dsp.prepare (sampleRate, juce::jmax (1, maximumBlock), juce::jlimit (1, 2, getMainBusNumInputChannels()));
        refreshEngineParams (false);
        dsp.setParams (engineParams);
        dsp.reset();                                               // start settled on the current parameters
        resetRequested = false;

        int longest = 0;
        for (auto v : { VoiceType::soprano, VoiceType::altoTenor, VoiceType::lowMale, VoiceType::instrument, VoiceType::bassInstrument })
            for (auto q : { QualityMode::lowLatency, QualityMode::highQuality, QualityMode::live })
                longest = juce::jmax (longest, dsp.latencyFor (v, q));

        tailSeconds = longest / sampleRate + tailReserve;
        prepared.store (true, std::memory_order_release);

        if (autoPending)                                           // hears from the first block on, however busy the message thread is
            dsp.startAuto();
    }

    updateLatency();
}

// Independent of voice type and quality, because AU hosts are not told when it changes.
double Processor::getTailLengthSeconds() const                    { return tailSeconds.load(); }

void Processor::updateLatency()
{
    if (! prepared.load (std::memory_order_acquire))
        return;

    // Asked from the parameters themselves: the raw values may lag behind inside a listener callback.
    const auto plain = [this] (int i) { return juce::roundToInt (params[(size_t) i]->convertFrom0to1 (params[(size_t) i]->getValue())); };
    int samples = 0;

    {
        const juce::ScopedLock sl (prepareLock);
        samples = dsp.latencyFor ((VoiceType) plain (param::voice), (QualityMode) plain (param::quality));
    }

    if (samples != getLatencySamples())
        setLatencySamples (samples);
}

double Processor::latencyMs (VoiceType v, QualityMode q) const noexcept
{
    const auto sr = getSampleRate();

    if (sr <= 0.0 || ! prepared.load (std::memory_order_acquire))
        return 0.0;

    const juce::ScopedLock sl (prepareLock);
    return 1000.0 * dsp.latencyFor (v, q) / sr;
}

double Processor::latencyMs() const noexcept
{
    return latencyMs ((VoiceType) juce::roundToInt (raw[param::voice]->load()), (QualityMode) juce::roundToInt (raw[param::quality]->load()));
}

//==================================================================================================
void Processor::refreshEngineParams (bool forceBypass) noexcept
{
    const auto get = [this] (int i) noexcept
    {
        const auto v = raw[(size_t) i]->load (std::memory_order_relaxed);
        return std::isfinite (v) ? v : defaults[(size_t) i];
    };
    const auto percent = [&] (int i) noexcept  { return get (i) * 0.01f; };
    const auto index   = [&] (int i) noexcept  { return (int) (get (i) + 0.5f); };
    const auto isOn    = [&] (int i) noexcept  { return get (i) >= 0.5f; };

    auto& c = engineParams.corrector;
    c.key   = index (param::key);
    c.scale = (Scale) index (param::scale);

    unsigned mask = 0;
    for (int n = 0; n < 12; ++n)
        if (isOn (param::note0 + n))
            mask |= 1u << n;

    c.customMask        = (uint16_t) mask;
    c.concertA          = get (param::concertA);
    c.retuneMs          = get (param::retune);
    c.transitionMs      = get (param::transition);
    c.humanize          = percent (param::humanize);
    c.flexTune          = percent (param::flex);
    c.amount            = percent (param::amount);
    c.naturalVibrato    = percent (param::natVibrato);
    c.transposeSt       = get (param::transpose);
    c.detuneCents       = get (param::detune);
    c.vibratoShape      = (VibratoShape) index (param::vibShape);
    c.vibratoRateHz     = get (param::vibRate);
    c.vibratoDepthCents = get (param::vibDepth);
    c.vibratoOnsetMs    = get (param::vibOnset);
    c.midiMode          = isMidiVariant ? (MidiMode) index (param::midiMode) : MidiMode::off;

    engineParams.voice           = (VoiceType) index (param::voice);
    engineParams.quality         = (QualityMode) index (param::quality);
    engineParams.tracking        = percent (param::tracking);
    engineParams.formantPreserve = isOn (param::formant);
    engineParams.formantShiftSt  = get (param::throat);
    engineParams.mix             = percent (param::mix);
    engineParams.outputGainDb    = get (param::gain);
    engineParams.bypass          = forceBypass || isOn (param::bypass);
}

void Processor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)          { render (buffer, midi, false); }
void Processor::processBlockBypassed (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)  { render (buffer, midi, true); }

void Processor::render (juce::AudioBuffer<float>& buffer, const juce::MidiBuffer& midi, bool forceBypass) noexcept
{
    const juce::ScopedNoDenormals noDenormals;

    if (! prepared.load (std::memory_order_acquire))
        return;

    refreshEngineParams (forceBypass);
    dsp.setParams (engineParams);

    if (resetRequested.exchange (false, std::memory_order_acq_rel))
    {
        dsp.allNotesOff();

        // The AU wrapper asks for a reset when the host switches the bypass on. Clearing the engine then would tear a hole as long as
        // the latency into the dry signal.
        if (! engineParams.bypass)
            dsp.reset();
    }

    const int numSamples = buffer.getNumSamples();
    const int numBuffers = buffer.getNumChannels();
    const int channels   = juce::jmin (2, numBuffers, juce::jmax (1, getMainBusNumInputChannels()));

    float* data[2] { nullptr, nullptr };
    for (int ch = 0; ch < channels; ++ch)
        data[ch] = buffer.getWritePointer (ch);

    double hostTime = std::numeric_limits<double>::quiet_NaN();

    if constexpr (hasNotes)
    {
        hostTime = readPlayHead (numSamples);
        noteMaps.update ([this] (const NoteMap* map) noexcept { dsp.setNotes (map); });
        const auto* map = noteMaps.current();
        const bool apply = notesEnabled.load (std::memory_order_relaxed) && (! fitOff.load (std::memory_order_relaxed) || fitAway.load (std::memory_order_relaxed));
        dsp.setNotes (map != nullptr && ! map->empty() && apply ? map : nullptr);
        dsp.setRecording (recordingArmed.load (std::memory_order_relaxed) || (fitWanted.load (std::memory_order_relaxed) && ! isNonRealtime()));
    }

    const auto run = [&] (int from, int to) noexcept
    {
        if (to <= from || channels == 0)
            return;

        float* out[2] { data[0] + from, channels > 1 ? data[1] + from : nullptr };
        dsp.process (out, out, channels, to - from, hostTime + from / blockRate);
    };

    int position = 0;

    if constexpr (isMidiVariant)
    {
        // Raw bytes: juce::MidiMessage allocates for long messages.
        for (const auto event : midi)
        {
            if (event.numBytes < 1)
                continue;

            const auto status = event.data[0] & 0xf0;
            const auto d1 = event.numBytes > 1 ? event.data[1] & 0x7f : 0;
            const auto d2 = event.numBytes > 2 ? event.data[2] & 0x7f : 0;
            const bool noteOn    = status == 0x90 && d2 > 0;
            const bool noteOff   = status == 0x80 || (status == 0x90 && d2 == 0);
            const bool silenceAll = status == 0xb0 && (d1 == 120 || d1 >= 123);

            if (! (noteOn || noteOff || silenceAll))
                continue;

            const int at = juce::jlimit (position, juce::jmax (position, numSamples), event.samplePosition);
            run (position, at);
            position = at;

            if (noteOn)        dsp.noteOn (d1);
            else if (noteOff)  dsp.noteOff (d1);
            else               dsp.allNotesOff();
        }
    }
    else
    {
        juce::ignoreUnused (midi);
    }

    run (position, numSamples);

    // mono -> stereo, and nothing stale in channels a host may have added
    for (int ch = channels; ch < numBuffers; ++ch)
    {
        if (ch == 1 && channels == 1)
            buffer.copyFrom (1, 0, buffer, 0, 0, numSamples);
        else
            buffer.clear (ch, 0, numSamples);
    }

    // A bounce can be so fast, or keep the message thread so busy, that the engine's buffer overflows before the timer comes. This is no
    // real-time thread then: it may wait and allocate.
    if constexpr (hasNotes)
        if (isNonRealtime() && recordingArmed.load (std::memory_order_relaxed) && (hostClock.sinceCollected += numSamples / blockRate) > 10.0)
        {
            hostClock.sinceCollected = 0.0;
            collectRecording();
        }
}

//==================================================================================================
int Processor::popTrace (TracePoint* dst, int max) noexcept
{
    const juce::ScopedTryLock sl (prepareLock);
    return sl.isLocked() && prepared.load (std::memory_order_acquire) ? dsp.popTrace (dst, max) : 0;
}

KeyEstimate Processor::keyEstimate() const noexcept
{
    const juce::ScopedTryLock sl (prepareLock);
    return sl.isLocked() && prepared.load (std::memory_order_acquire) ? dsp.keyEstimate() : KeyEstimate {};
}

void Processor::requestKeyReset() noexcept
{
    const juce::ScopedLock sl (prepareLock);

    if (prepared.load (std::memory_order_acquire))
        dsp.requestKeyReset();
}

void Processor::setEditorSize (int width, int height) noexcept
{
    editorWidth  = juce::jlimit (0, 16384, width);
    editorHeight = juce::jlimit (0, 16384, height);
}

juce::Point<int> Processor::editorSize() const noexcept           { return { editorWidth.load(), editorHeight.load() }; }

//==================================================================================================
// Edits and undo

void Processor::parameterValueChanged (int index, float)          // any thread, also audio: flags only
{
    if (index == param::voice || index == param::quality)
        latencyDirty.store (true, std::memory_order_release);
}

void Processor::parameterGestureChanged (int index, bool starting)
{
    if (! juce::isPositiveAndBelow (index, numParameters) || ! onMessageThread())
        return;

    const auto n = (size_t) index;

    if (starting)
    {
        inGesture[n] = editDepth == 0;
        gestureStart[n] = raw[n]->load();
        return;
    }

    if (! std::exchange (inGesture[n], false) || editDepth > 0)
        return;

    auto after = captureSnapshot();

    if (juce::exactlyEqual (gestureStart[n], after.sound.values[n]))
        return;

    auto before = after;
    before.sound.values[n] = gestureStart[n];
    undoManager.beginNewTransaction (params[n]->getName (64));
    undoManager.perform (new EditAction (*this, std::move (before), std::move (after)));
}

void Processor::performEdit (const juce::String& name, const std::function<void()>& edit)
{
    if (editDepth > 0)
    {
        edit();                                                    // part of the enclosing step
        return;
    }

    auto before = captureSnapshot();
    {
        const ScopedEdit se (editDepth);
        edit();
    }
    auto after = captureSnapshot();

    // Auto or a received key may set a control the user is dragging. The part of the drag before that belongs to this step, the rest to
    // the drag, so that both can be undone one after the other.
    for (size_t i = 0; i < inGesture.size(); ++i)
        if (inGesture[i] && ! juce::exactlyEqual (before.sound.values[i], after.sound.values[i]))
            before.sound.values[i] = std::exchange (gestureStart[i], after.sound.values[i]);

    if (before.sound.values != after.sound.values)
    {
        undoManager.beginNewTransaction (name);
        undoManager.perform (new EditAction (*this, std::move (before), std::move (after)));
    }
}

void Processor::setParameter (const juce::String& parameterId, float plainValue)
{
    if (auto* p = apvts.getParameter (parameterId); p != nullptr && std::isfinite (plainValue))
    {
        const auto n = (size_t) p->getParameterIndex();
        const bool gesture = n >= inGesture.size() || ! inGesture[n];    // the user may be holding this very control
        if (gesture) p->beginChangeGesture();
        p->setValueNotifyingHost (p->convertTo0to1 (p->getNormalisableRange().getRange().clipValue (plainValue)));
        if (gesture) p->endChangeGesture();
        updateLatency();
    }
}

float Processor::parameter (const juce::String& parameterId) const noexcept
{
    const auto* v = apvts.getRawParameterValue (parameterId);
    jassert (v != nullptr);
    return v != nullptr ? v->load() : 0.0f;
}

Processor::Values Processor::captureValues() const noexcept
{
    Values v {};

    for (size_t i = 0; i < v.size(); ++i)
    {
        v[i] = raw[i]->load();

        if (! std::isfinite (v[i]))
            v[i] = defaults[i];
    }

    return v;
}

Processor::Snapshot Processor::captureSnapshot() const
{
    const juce::ScopedLock sl (stateLock);
    Snapshot s { slots[(size_t) slot.load()], slot.load() };
    s.sound.values = captureValues();
    return s;
}

void Processor::applyValues (const Values& target, bool withGestures)
{
    for (size_t i = 0; i < target.size(); ++i)
    {
        auto& p = *params[i];
        const auto normalised = p.convertTo0to1 (p.getNormalisableRange().getRange().clipValue (target[i]));

        if (juce::exactlyEqual (raw[i]->load(), target[i]) || juce::exactlyEqual (p.getValue(), normalised))
            continue;

        const bool gesture = withGestures && ! inGesture[i];       // the user may be holding this very control
        if (gesture) p.beginChangeGesture();
        p.setValueNotifyingHost (normalised);
        if (gesture) p.endChangeGesture();
    }
}

void Processor::applyStep (const Snapshot& from, const Snapshot& to)
{
    if (hasNotes && undoManager.isPerformingUndoRedo())
        finishPass();

    const ScopedEdit se (editDepth);
    auto values = captureValues();
    const auto live = values;

    for (size_t i = 0; i < values.size(); ++i)
        if (! juce::exactlyEqual (from.sound.values[i], to.sound.values[i]))
            values[i] = to.sound.values[i];

    const bool sameLabel = from.slot == to.slot && from.sound.presetName == to.sound.presetName && from.sound.factoryIndex == to.sound.factoryIndex;
    const bool sameMark  = same (from.sound.autoMark, to.sound.autoMark);
    {
        const juce::ScopedLock sl (stateLock);

        if (to.slot != slot)
        {
            slots[(size_t) slot.load()].values = live;
            slot = to.slot;
        }

        if (! sameMark)
            slots[(size_t) to.slot].autoMark = to.sound.autoMark;

        // Plain edits leave the preset label alone: it may have changed since through "save", which is not undoable.
        if (! sameLabel)
        {
            slots[(size_t) to.slot] = to.sound;
            slots[(size_t) to.slot].used = true;

            if (to.sound.factoryIndex >= 0)
                currentProgram = to.sound.factoryIndex;
        }
    }

    applyValues (values, ! hostChange);
    updateLatency();
    uiChanges.sendChangeMessage();

    if (! hostChange && ! (sameLabel && sameMark))
        tellHostOfState();
}

void Processor::tellHostOfState()                                 // something the session stores changed that is no parameter
{
    updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
}

void Processor::performStep (const juce::String& name, const Snapshot& target)
{
    undoManager.beginNewTransaction (name);
    undoManager.perform (new EditAction (*this, captureSnapshot(), target));
    undoManager.beginNewTransaction();
}

void Processor::timerCallback()
{
    if (const auto program = pendingProgram.exchange (-1); program >= 0)
        loadFactoryPreset (program, true);

    if (historyDirty.exchange (false))
        clearHistory();

    if (latencyDirty.exchange (false))
        updateLatency();

    pollAuto();
    pollNotes();
}

//==================================================================================================
// Key from "OVT Key"

bool Processor::agreesWith (const KeyMessage& m) const
{
    return juce::roundToInt (parameter (id::key)) == m.key && juce::roundToInt (parameter (id::scale)) == m.scale
        && (! m.setConcertA || std::abs (parameter (id::concertA) - m.concertA) < 0.051f);       // the parameter has steps of 0.1 Hz
}

void Processor::applyKey (const KeyMessage& m)
{
    const bool changes = ! agreesWith (m);
    const auto tellAuto = [&]                                      // a better key does not count as "edited by hand"
    {
        const juce::ScopedLock sl (stateLock);

        if (auto& mark = slots[(size_t) slot.load()].autoMark; mark.active)
        {
            mark.key = AutoKey::fromBeat;
            mark.applied[autoKey]   = (float) m.key;
            mark.applied[autoScale] = (float) m.scale;
        }
    };

    if (! changes)
        tellAuto();
    else
        performEdit (keyEditName, [&]
        {
            tellAuto();
            const auto set = [this] (const char* parameterId, float v)
            {
                if (! juce::exactlyEqual (parameter (parameterId), v))
                    setParameter (parameterId, v);
            };
            set (id::key, (float) m.key);
            set (id::scale, (float) m.scale);
            if (m.setConcertA)
                set (id::concertA, m.concertA);
        });

    usedKeySentAt = m.sentAtMs;
    received = { received.serial + 1, m, changes };
    uiChanges.sendChangeMessage();
}

bool Processor::canUndoReceivedKey() const
{
    return received.changedSomething && undoManager.canUndo() && undoManager.getUndoDescription() == keyEditName;
}

bool Processor::undoReceivedKey()                                 { return canUndoReceivedKey() && undoManager.undo(); }
bool Processor::sentKey (KeyMessage& m) const                     { return keyLink.latest (m); }

bool Processor::isUsingSentKey() const
{
    KeyMessage m;
    return sentKey (m) && agreesWith (m);
}

bool Processor::useSentKey()
{
    KeyMessage m;

    if (! sentKey (m))
        return false;

    applyKey (m);
    return true;
}

//==================================================================================================
// Auto

bool Processor::same (const AutoMark& a, const AutoMark& b) noexcept
{
    return a.active == b.active && a.style == b.style && a.key == b.key
        && std::equal (a.applied.begin(), a.applied.end(), b.applied.begin(), [] (float x, float y) { return juce::exactlyEqual (x, y); });
}

bool Processor::isKeyOfThisSong (const KeyMessage& m) const
{
    return m.sentAtMs == usedKeySentAt || juce::Time::currentTimeMillis() - m.sentAtMs <= autoKeyMaxAgeMs;
}

void Processor::startAuto()
{
    {
        const juce::ScopedLock sl (prepareLock);

        if (prepared.load (std::memory_order_acquire))
            dsp.startAuto();
    }

    autoPending = true;                                            // not prepared yet: the timer starts the pass
    uiChanges.sendChangeMessage();
}

void Processor::cancelAuto()                                       // any thread, never the audio thread
{
    if (! autoPending.exchange (false))
        return;

    {
        const juce::ScopedLock sl (prepareLock);

        if (prepared.load (std::memory_order_acquire))
            dsp.cancelAuto();
    }

    uiChanges.sendChangeMessage();
}

void Processor::pollAuto()
{
    if (! autoPending || isNonRealtime())                          // sound and latency must not change within a bounce
        return;

    AutoResult heard;
    {
        const juce::ScopedLock sl (prepareLock);

        if (! prepared.load (std::memory_order_acquire))
            return;

        if (dsp.autoListening())                                   // before the result, which may still be the one of the last pass
            return;

        heard = dsp.autoResult();

        if (! heard.ready)                                         // the host prepared anew, e.g. at the start of the playback
        {
            dsp.startAuto();
            return;
        }
    }

    if (! autoPending.exchange (false))                            // a session was loaded meanwhile
        return;

    AutoStyle style;
    {
        const juce::ScopedLock sl (stateLock);
        measuredVoice = heard;
        ++autoPasses;
        style = slots[(size_t) slot.load()].autoMark.style;
    }

    applyAuto (style, true);
}

AutoResult Processor::autoResult() const
{
    if (autoPending)
    {
        const juce::ScopedLock sl (prepareLock);
        auto r = prepared.load (std::memory_order_acquire) ? dsp.autoResult() : AutoResult {};
        r.ready = false;                                           // not applied yet
        return r;
    }

    const juce::ScopedLock sl (stateLock);
    return measuredVoice;
}

bool Processor::applyAuto (AutoStyle style)
{
    style = (AutoStyle) juce::jlimit (0, (int) AutoStyle::count - 1, (int) style);
    bool measured = false, changes = false;
    {
        const juce::ScopedLock sl (stateLock);
        measured = ! autoPending && measuredVoice.ready;

        if (! measured)
            changes = std::exchange (slots[(size_t) slot.load()].autoMark.style, style) != style;
    }

    if (measured)
        applyAuto (style, false);
    else
        uiChanges.sendChangeMessage();

    if (changes)
        tellHostOfState();

    return measured;
}

void Processor::applyAuto (AutoStyle style, bool chooseKey)
{
    AutoResult heard;
    AutoMark mark;
    {
        const juce::ScopedLock sl (stateLock);
        heard = measuredVoice;
        mark  = slots[(size_t) slot.load()].autoMark;
    }

    const auto now = captureValues();
    const auto corrected = [&] (size_t i) { return ! mark.active || ! juce::exactlyEqual (now[(size_t) autoParameters[i]], mark.applied[i]); };

    int key    = juce::roundToInt (now[param::key]);
    auto scale = (Scale) juce::roundToInt (now[param::scale]);
    std::optional<float> concertA;

    if (chooseKey)
    {
        KeyMessage beat;
        mark.key = AutoKey::kept;

        if (parameter (id::keyLink) >= 0.5f && sentKey (beat) && isKeyOfThisSong (beat))
        {
            usedKeySentAt = beat.sentAtMs;
            mark.key = AutoKey::fromBeat;
            key      = beat.key;
            scale    = (Scale) beat.scale;
            if (beat.setConcertA)
                concertA = beat.concertA;
        }
        else if (heard.keyFromVoice.confidence >= clearKey)
        {
            mark.key = AutoKey::fromVoice;
            key      = heard.keyFromVoice.key;
            scale    = heard.keyFromVoice.scale;
        }
    }
    else if (corrected (autoKey) || corrected (autoScale))
    {
        mark.key = AutoKey::kept;
    }

    const auto settings = AutoSetup::propose (heard, style, key, scale);
    // The style is a matter of taste, the voice type is not: what the user corrected stays when only the style changes.
    const auto voice = chooseKey || ! corrected (autoVoice)
                         ? (float) chooseVoiceType (settings, (VoiceType) juce::roundToInt (now[param::voice]))
                         : now[param::voice];

    // In the order of autoParameters
    const std::array<float, numAutoParameters> wanted { voice, settings.tracking * 100.0f, (float) key, (float) scale, settings.retuneMs,
                                                        settings.transitionMs, settings.humanize * 100.0f, settings.flexTune * 100.0f, settings.amount * 100.0f,
                                                        settings.naturalVibrato * 100.0f };

    performEdit (autoEditName, [&]
    {
        const auto set = [this] (int index, float v)
        {
            const auto& range = params[(size_t) index]->getNormalisableRange();

            if (std::isfinite (v) && ! juce::exactlyEqual (raw[(size_t) index]->load(), range.snapToLegalValue (range.getRange().clipValue (v))))
                setParameter (param::idOf (index), v);
        };

        for (size_t i = 0; i < wanted.size(); ++i)
            set (autoParameters[i], wanted[i]);

        if (concertA)
            set (param::concertA, *concertA);

        mark.active = true;
        mark.style  = style;
        for (size_t i = 0; i < wanted.size(); ++i)
            mark.applied[i] = raw[(size_t) autoParameters[i]]->load();

        const juce::ScopedLock sl (stateLock);
        slots[(size_t) slot.load()].autoMark = mark;
    });

    uiChanges.sendChangeMessage();
    tellHostOfState();
}

Processor::AutoInfo Processor::autoInfo() const
{
    const juce::ScopedLock sl (stateLock);
    const auto& mark = slots[(size_t) slot.load()].autoMark;
    AutoInfo info { mark.active, false, mark.style, mark.key, measuredVoice.ready, autoPasses };

    if (mark.active)
        for (size_t i = 0; i < autoParameters.size(); ++i)
        {
            const auto n = (size_t) autoParameters[i];
            const auto tolerance = 1.0e-4f * params[n]->getNormalisableRange().getRange().getLength();
            info.edited = info.edited || std::abs (raw[n]->load() - mark.applied[i]) > tolerance;
        }

    return info;
}

bool Processor::canUndoAuto() const                               { return undoManager.canUndo() && undoManager.getUndoDescription() == autoEditName; }
bool Processor::undoAuto()                                        { return canUndoAuto() && undoManager.undo(); }

//==================================================================================================
// A/B

int Processor::currentSlot() const noexcept                       { return slot.load(); }

void Processor::selectSlot (int newSlot)
{
    newSlot = juce::jlimit (0, 1, newSlot);
    auto target = captureSnapshot();

    if (newSlot == target.slot)
        return;

    const auto now = target.sound.values;
    {
        const juce::ScopedLock sl (stateLock);

        if (slots[(size_t) newSlot].used)
            target.sound = slots[(size_t) newSlot];
    }

    target.slot = newSlot;
    keepInstanceSettings (target.sound.values, now);
    performStep (newSlot == 0 ? "Select A" : "Select B", target);
}

void Processor::copyToOtherSlot()
{
    const auto now = captureSnapshot();
    {
        const juce::ScopedLock sl (stateLock);
        slots[(size_t) (1 - now.slot)] = now.sound;
        slots[(size_t) (1 - now.slot)].used = true;
    }
    uiChanges.sendChangeMessage();
    tellHostOfState();
}

//==================================================================================================
// Presets

int Processor::numFactoryPresets() noexcept                       { return (int) factoryPresets().size(); }

juce::String Processor::factoryPresetName (int index)
{
    return juce::isPositiveAndBelow (index, numFactoryPresets()) ? factoryPresets()[(size_t) index].name : "";
}

juce::String Processor::factoryPresetCategory (int index)
{
    return juce::isPositiveAndBelow (index, numFactoryPresets()) ? factoryPresets()[(size_t) index].category : "";
}

Processor::Values Processor::factoryValues (int index, const Values& current)
{
    const auto& preset = factoryPresets()[(size_t) index];
    auto v = defaults;

    for (int i = 0; i < numParameters; ++i)
        if (isProjectSetting (i) || isInstanceSetting (i))
            v[(size_t) i] = current[(size_t) i];

    for (auto& s : preset.settings)
        v[(size_t) s.index] = s.value;

    // "Bass Instrument" followed by "Hard Tune" should bring back the voice type the user had picked, not keep the bass or
    // fall to the default.
    const auto keepUserChoice = [&] (int i, Held& held)
    {
        const auto now = current[(size_t) i];
        const bool stillPresetChoice = held.user >= 0.0f && juce::exactlyEqual (now, held.preset);
        const auto user = stillPresetChoice ? held.user : now;

        if (const auto wanted = preset.find (i))
        {
            held = { user, *wanted };
        }
        else
        {
            held = {};
            v[(size_t) i] = user;
        }
    };

    keepUserChoice (param::voice, heldVoice);
    keepUserChoice (param::quality, heldQuality);
    return v;
}

void Processor::loadFactoryPreset (int index)                     { loadFactoryPreset (index, false); }

void Processor::loadFactoryPreset (int index, bool fromHost)
{
    if (! juce::isPositiveAndBelow (index, numFactoryPresets()))
        return;

    auto target = captureSnapshot();
    target.sound.values       = factoryValues (index, target.sound.values);
    target.sound.presetValues = target.sound.values;
    target.sound.presetName   = factoryPresetName (index);
    target.sound.factoryIndex = index;
    target.sound.autoMark.active = false;
    {
        const juce::ScopedValueSetter<bool> svs (hostChange, fromHost);
        performStep ("Preset " + target.sound.presetName, target);
    }

    if (! fromHost)
        updateHostDisplay (ChangeDetails().withProgramChanged (true).withNonParameterStateChanged (true));
}

const juce::String Processor::getProgramName (int index)          { return hasPrograms() ? factoryPresetName (index) : juce::String ("Default"); }

int Processor::getCurrentProgram()
{
    if (! hasPrograms())
        return 0;

    const auto pending = pendingProgram.load();
    return pending >= 0 ? pending : currentProgram.load();
}

void Processor::setCurrentProgram (int index)
{
    if (! hasPrograms() || ! juce::isPositiveAndBelow (index, numFactoryPresets()))
        return;

    if (onMessageThread())
    {
        pendingProgram = -1;
        loadFactoryPreset (index, true);
    }
    else
    {
        pendingProgram = index;                                    // picked up by the timer
    }
}

juce::File Processor::userPresetDirectory()
{
    const auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    return base.getChildFile ("Audio/Presets/Open Vocal Tune/OVT");
   #else
    return base.getChildFile ("Open Vocal Tune/OVT/Presets");
   #endif
}

juce::File Processor::presetFile (const juce::String& name)       { return userPresetDirectory().getChildFile (name + presetSuffix); }

bool Processor::isValidPresetName (const juce::String& name)
{
    // Stricter than any single system, so that preset folders can move between macOS and Windows. "F# Lead" is fine.
    if (name.isEmpty() || name.length() > 64 || name != name.trim() || name.startsWithChar ('.') || name.endsWithChar ('.')
        || name.containsAnyOf ("\\/:*?\"<>|"))
        return false;

    for (auto t = name.getCharPointer(); ! t.isEmpty();)
        if (const auto c = t.getAndAdvance(); c < 32 || c == 127)
            return false;

    return true;
}

juce::StringArray Processor::userPresetNames() const
{
    juce::StringArray names;

    for (const auto& f : userPresetDirectory().findChildFiles (juce::File::findFiles, false, juce::String ("*") + presetSuffix))
        names.add (f.getFileNameWithoutExtension());

    names.sortNatural();
    return names;
}

bool Processor::userPresetExists (const juce::String& name) const { return isValidPresetName (name) && presetFile (name).existsAsFile(); }

juce::Result Processor::saveUserPreset (const juce::String& name)
{
    if (! isValidPresetName (name))
        return juce::Result::fail ("This name cannot be used for a preset.");

    if (const auto made = userPresetDirectory().createDirectory(); made.failed())
        return juce::Result::fail ("The preset folder cannot be created: " + made.getErrorMessage());

    auto values = captureValues();
    keepInstanceSettings (values, defaults);

    juce::XmlElement xml (presetTag);
    xml.setAttribute ("version", stateVersion);
    xml.setAttribute ("engine", engineVersion);
    xml.setAttribute ("name", name);
    xml.addChildElement (toXml (values, valuesTag).release());

    if (! xml.writeTo (presetFile (name)))
        return juce::Result::fail ("The preset file cannot be written: " + presetFile (name).getFullPathName());

    {
        const juce::ScopedLock sl (stateLock);
        auto& s = slots[(size_t) slot.load()];
        s.presetName   = name;
        s.factoryIndex = -1;
        s.presetValues = values;
    }

    uiChanges.sendChangeMessage();
    tellHostOfState();
    return juce::Result::ok();
}

juce::Result Processor::loadUserPreset (const juce::String& name)
{
    if (! userPresetExists (name))
        return juce::Result::fail ("The preset \"" + name + "\" does not exist any more.");

    const auto file = presetFile (name);
    const auto xml = file.getSize() <= maxPresetBytes ? juce::parseXML (file) : nullptr;
    const auto* content = xml != nullptr && xml->hasTagName (presetTag) ? xml->getChildByName (valuesTag) : nullptr;

    if (content == nullptr)
        return juce::Result::fail ("The preset \"" + name + "\" is damaged.");

    auto target = captureSnapshot();
    const auto now = target.sound.values;
    target.sound.values = fromXml (*content);
    keepInstanceSettings (target.sound.values, now);
    target.sound.values[param::midiMode] = now[param::midiMode];
    target.sound.presetValues = target.sound.values;
    target.sound.presetName   = name;
    target.sound.factoryIndex = -1;
    target.sound.autoMark.active = false;
    heldVoice = heldQuality = {};
    performStep ("Preset " + name, target);
    tellHostOfState();                                             // also if only the stored values of the same preset differ
    return juce::Result::ok();
}

juce::Result Processor::deleteUserPreset (const juce::String& name)
{
    if (! userPresetExists (name))
        return juce::Result::fail ("The preset \"" + name + "\" does not exist any more.");

    if (! presetFile (name).deleteFile())
        return juce::Result::fail ("The preset file cannot be deleted: " + presetFile (name).getFullPathName());

    uiChanges.sendChangeMessage();
    return juce::Result::ok();
}

void Processor::stepPreset (int delta)
{
    const auto users = userPresetNames();
    const int factory = numFactoryPresets(), total = factory + users.size();
    const auto now = captureSnapshot().sound;

    int index = now.factoryIndex;
    if (index < 0)
        if (const auto u = users.indexOf (now.presetName); u >= 0)
            index = factory + u;

    if (index < 0)                                                 // current user preset was deleted: enter at the near end
        index = delta > 0 ? -1 : total;

    index = (((index + delta) % total) + total) % total;

    if (index < factory)
        loadFactoryPreset (index);
    else
        loadUserPreset (users[index - factory]);
}

juce::String Processor::currentPresetName() const
{
    const juce::ScopedLock sl (stateLock);
    return slots[(size_t) slot.load()].presetName;
}

bool Processor::currentPresetIsFactory() const
{
    const juce::ScopedLock sl (stateLock);
    return slots[(size_t) slot.load()].factoryIndex >= 0;
}

bool Processor::isPresetModified() const
{
    const auto now = captureSnapshot().sound;

    for (int i = 0; i < numParameters; ++i)
    {
        const auto n = (size_t) i;
        const auto tolerance = 1.0e-4f * params[n]->getNormalisableRange().getRange().getLength();

        if (isOwnedByPreset (now.factoryIndex, i) && std::abs (now.values[n] - now.presetValues[n]) > tolerance)
            return true;
    }

    return false;
}

//==================================================================================================
// Session state

std::unique_ptr<juce::XmlElement> Processor::toXml (const Values& values, const juce::String& tag) const
{
    auto xml = std::make_unique<juce::XmlElement> (tag);

    for (int i = 0; i < numParameters; ++i)
        xml->setAttribute (juce::Identifier (param::idOf (i)), (double) values[(size_t) i]);

    return xml;
}

// Missing, unreadable or non-finite entries give the default, others are clipped: any input yields a usable sound.
Processor::Values Processor::fromXml (const juce::XmlElement& xml) const
{
    auto values = defaults;

    for (int i = 0; i < numParameters; ++i)
    {
        const auto n = (size_t) i;

        if (const auto v = readNumber (xml, param::idOf (i)))
        {
            // Clipped as double: a huge number must not overflow on the way to float.
            const auto& range = params[n]->getNormalisableRange();
            values[n] = range.snapToLegalValue ((float) juce::jlimit ((double) range.start, (double) range.end, *v));
        }
    }

    return values;
}

void Processor::getStateInformation (juce::MemoryBlock& destination)
{
    juce::XmlElement xml (stateTag);
    saveSettings (xml);
    saveNotes (xml);                                               // may take a moment after a recording: not with stateLock held
    copyXmlToBinary (xml, destination);
}

void Processor::saveSettings (juce::XmlElement& xml) const
{
    const juce::ScopedLock sl (stateLock);
    const auto now = captureSnapshot();

    xml.setAttribute ("version", stateVersion);
    xml.setAttribute ("engine", engineVersion);
    xml.setAttribute ("slot", now.slot);
    xml.setAttribute ("program", currentProgram.load());
    xml.setAttribute ("editorWidth", editorWidth.load());
    xml.setAttribute ("editorHeight", editorHeight.load());

    for (int i = 0; i < 2; ++i)
    {
        const auto& s = i == now.slot ? now.sound : slots[(size_t) i];

        if (! s.used)
            continue;

        auto* e = xml.createNewChildElement ("Slot");
        e->setAttribute ("index", i);
        e->setAttribute ("preset", s.presetName);
        e->setAttribute ("factory", s.factoryIndex);
        e->addChildElement (toXml (s.values, valuesTag).release());
        e->addChildElement (toXml (s.presetValues, originalTag).release());

        auto* a = e->createNewChildElement (autoTag);
        a->setAttribute ("active", s.autoMark.active ? 1 : 0);
        a->setAttribute ("style", (int) s.autoMark.style);
        a->setAttribute ("keyFrom", (int) s.autoMark.key);

        if (s.autoMark.active)
            for (size_t k = 0; k < autoParameters.size(); ++k)
                a->setAttribute (juce::Identifier (param::idOf (autoParameters[k])), (double) s.autoMark.applied[k]);
    }

    if (measuredVoice.ready)
    {
        auto* v = xml.createNewChildElement (voiceTag);
        v->setAttribute ("type", (int) measuredVoice.voiceType);
        v->setAttribute ("key", measuredVoice.keyFromVoice.key);
        v->setAttribute ("scale", (int) measuredVoice.keyFromVoice.scale);
        visitMeasurement (measuredVoice, [&] (const char* name, float value, float, float) { v->setAttribute (name, (double) value); });
    }
}

void Processor::setStateInformation (const void* data, int size)
{
    if (data == nullptr || size <= 0)
        return;

    const auto xml = getXmlFromBinary (data, size);

    if (xml == nullptr || ! xml->hasTagName (stateTag))
        return;                                                    // not ours: keep the current sound

    std::array<Sound, 2> loaded;
    for (auto& s : loaded)
    {
        s.values = s.presetValues = defaults;
        s.presetName = factoryPresetName (0);
    }

    // "engine" is not evaluated yet: there is only one so far. Later versions may only add attributes and elements, so there is no upper version limit here.
    for (const auto* e : xml->getChildWithTagNameIterator ("Slot"))
    {
        const int i = e->getIntAttribute ("index", -1);
        const auto* values = e->getChildByName (valuesTag);

        if (! juce::isPositiveAndBelow (i, 2) || values == nullptr)
            continue;

        auto& s = loaded[(size_t) i];
        s.used   = true;
        s.values = fromXml (*values);
        s.presetName   = e->getStringAttribute ("preset", s.presetName).substring (0, 64);
        s.factoryIndex = juce::jlimit (-1, numFactoryPresets() - 1, e->getIntAttribute ("factory"));
        const auto* original = e->getChildByName (originalTag);
        s.presetValues = original != nullptr ? fromXml (*original) : s.values;

        if (const auto* a = e->getChildByName (autoTag))
        {
            auto& mark = s.autoMark;
            mark.style  = (AutoStyle) juce::jlimit (0, (int) AutoStyle::count - 1, a->getIntAttribute ("style"));
            mark.key    = (AutoKey) juce::jlimit (0, 2, a->getIntAttribute ("keyFrom"));
            mark.active = a->getIntAttribute ("active") == 1;

            const auto applied = fromXml (*a);
            for (size_t k = 0; k < autoParameters.size(); ++k)
                mark.applied[k] = applied[(size_t) autoParameters[k]];
        }
    }

    AutoResult voice;                                              // complete or not at all
    if (const auto* v = xml->getChildByName (voiceTag))
    {
        voice.ready = true;
        voice.progress = 1.0f;
        voice.voiceType = (VoiceType) juce::jlimit (0, (int) VoiceType::bassInstrument, v->getIntAttribute ("type"));
        voice.keyFromVoice.key = juce::jlimit (0, 11, v->getIntAttribute ("key"));
        voice.keyFromVoice.scale = v->getIntAttribute ("scale") == (int) Scale::naturalMinor ? Scale::naturalMinor : Scale::major;
        visitMeasurement (voice, [&] (const char* name, float& value, float lo, float hi)
        {
            if (&value == &voice.transitionMs && ! v->hasAttribute (name))
                value = 0.0f;                                      // not stored by the first versions
            else if (const auto number = readNumber (*v, name))
                value = (float) juce::jlimit ((double) lo, (double) hi, *number);
            else
                voice.ready = false;
        });
    }

    const int newSlot = juce::jlimit (0, 1, xml->getIntAttribute ("slot"));

    if (! loaded[(size_t) newSlot].used)
        return;

    cancelAuto();                                                  // the new session's settings are not to be overwritten
    const auto values = loaded[(size_t) newSlot].values;
    {
        const juce::ScopedLock sl (stateLock);
        measuredVoice = voice.ready ? voice : AutoResult {};
        slots = std::move (loaded);
        slot  = newSlot;
        currentProgram = juce::jlimit (0, numFactoryPresets() - 1, xml->getIntAttribute ("program"));
        pendingProgram = -1;
    }

    loadNotes (*xml);
    setEditorSize (xml->getIntAttribute ("editorWidth"), xml->getIntAttribute ("editorHeight"));
    applyValues (values, false);

    if (onMessageThread())
    {
        clearHistory();
        updateLatency();
    }
    else
    {
        historyDirty = true;
        latencyDirty = true;
    }

    uiChanges.sendChangeMessage();
}
} // namespace ovt

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()          { return new ovt::Processor(); }
