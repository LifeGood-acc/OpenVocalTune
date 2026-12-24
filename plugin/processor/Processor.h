#pragma once
// OVT audio processor: the shell between host, DSP engine and editor.
//
// Threads: everything below that is not marked otherwise belongs to the message thread.
#include "../ClosingLock.h"
#include "../ParamIDs.h"
#include "FitCheck.h"
#include "MapExchange.h"
#include "../link/KeyLink.h"
#include "../../dsp/auto/AutoSetup.h"
#include "../../dsp/auto/VoiceChoice.h"
#include "../../dsp/engine/Engine.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <functional>
#include <limits>
#include <optional>

#ifndef OVT_MIDI_VARIANT
 #define OVT_MIDI_VARIANT 0
#endif

namespace ovt
{
class Processor final : public juce::AudioProcessor,
                        private juce::AudioProcessorParameter::Listener,
                        private juce::Timer
{
    ClosingLock closingLock;                          // first member, see there

public:
    static constexpr bool isMidiVariant = OVT_MIDI_VARIANT != 0;
    static constexpr int  numParameters = 37;

    // `kind` exists for tests and offline comparisons; the plugin uses the default.
    explicit Processor (ShifterKind kind = ShifterKind::automatic);
    ~Processor() override;

    //==============================================================================================
    // For the editor

    // Undo of parameter edits. One entry per gesture (beginChangeGesture .. endChangeGesture) or per performEdit().
    // Automation from the host is deliberately not recorded. It is a ChangeBroadcaster: listen to refresh undo/redo buttons.
    // Do NOT pass it to attachments (leave their undo manager argument at nullptr), or edits would be recorded twice.
    juce::UndoManager undoManager;
    juce::AudioProcessorValueTreeState apvts;

    Engine& engine() noexcept                         { return dsp; }

    // Several parameter changes as one undo step, e.g. a click on the scale keyboard. Set the parameters inside `edit`,
    // with setParameter() below or through gestures.
    void performEdit (const juce::String& name, const std::function<void()>& edit);

    // Sets a parameter to a plain (denormalised) value with a complete host gesture. Choice = index, bool = 0/1.
    void  setParameter (const juce::String& id, float plainValue);
    using juce::AudioProcessor::setParameter;                  // legacy overload of the base class, unused
    float parameter (const juce::String& id) const noexcept;  // plain value, any thread

    // Pitch graph. Single consumer; safe to call at any time, returns 0 before the first prepareToPlay().
    int popTrace (TracePoint* dst, int max) noexcept;
    KeyEstimate keyEstimate() const noexcept;                 // confidence 0 before the first prepareToPlay()
    void requestKeyReset() noexcept;

    // Latency for a mode at the current sample rate in ms, 0 while the sample rate is still unknown.
    double latencyMs (VoiceType, QualityMode) const noexcept;
    double latencyMs() const noexcept;                        // for the current voice / quality

    //---------------------------------------------------------------------------------------------- presets
    // Loading a preset is one undo step and never touches bypass and Key Link. Factory presets also keep key, scale, custom notes, concert A
    // and the MIDI switch, and change voice type / quality only where the name says so (the user's choice returns with the next
    // factory preset). User presets hold everything except bypass and Key Link.
    // Everything here announces itself through `uiChanges`.
    static int            numFactoryPresets() noexcept;
    static juce::String   factoryPresetName (int index);
    static juce::String   factoryPresetCategory (int index);   // for sub-menus, e.g. "Natural"
    void                  loadFactoryPreset (int index);

    static juce::File     userPresetDirectory();
    juce::StringArray     userPresetNames() const;             // sorted; reads the directory
    static bool           isValidPresetName (const juce::String&);
    bool                  userPresetExists (const juce::String& name) const;
    juce::Result          saveUserPreset (const juce::String& name);   // overwrites silently: ask first via userPresetExists()
    juce::Result          loadUserPreset (const juce::String& name);
    juce::Result          deleteUserPreset (const juce::String& name);

    void                  stepPreset (int delta);              // previous / next through factory, then user presets, wraps around
    juce::String          currentPresetName() const;
    bool                  currentPresetIsFactory() const;
    bool                  isPresetModified() const;            // cheap enough for a UI timer

    //---------------------------------------------------------------------------------------------- A/B
    int                   currentSlot() const noexcept;        // 0 = A, 1 = B
    void                  selectSlot (int slot);               // keeps the current settings, recalls the other ones; undoable.
                                                               // The first visit to B starts from the current sound
    void                  copyToOtherSlot();

    //---------------------------------------------------------------------------------------------- key from "OVT Key"
    // With the parameter "keylink" on, an arriving key sets key + scale (and Concert A if the sender asked for it) as one undo step.
    // Nothing is ever applied on session load. Each arrival raises `serial` and fires `uiChanges`.
    struct ReceivedKey
    {
        int   serial = 0;                                      // 0 = nothing arrived since this instance exists
        KeyMessage message;
        bool  changedSomething = false;                        // false: the settings were like that already
    };
    ReceivedKey           lastReceivedKey() const              { return received; }
    bool                  canUndoReceivedKey() const;          // it is still the latest undo step
    bool                  undoReceivedKey();

    // For instances opened later or with the link off: the last key sent within 12 hours, applied on request only.
    bool                  sentKey (KeyMessage&) const;         // false = there is none
    bool                  isUsingSentKey() const;              // key + scale (and Concert A if asked) agree with it already
    bool                  useSentKey();                        // one undo step; false = there is none

    //---------------------------------------------------------------------------------------------- Auto
    // startAuto() listens to the voice until enough was heard, then sets voice type, tracking, key + scale, retune, transition, humanize, flex,
    // amount and natural vibrato as one undo step called "Auto", with or without an open editor. Everything else stays as it is.
    // Key: the one sent by "OVT Key" if Key Link is on and it belongs to this song as far as one can tell (sent within
    // autoKeyMaxAgeMs, or used in this very instance before), else the voice's own if that is clear, else unchanged.
    // Older ones stay on offer through sentKey() / useSentKey().
    // Loading a session never sets anything and ends a running pass; what was measured is kept in it, so the style can still be changed.
    juce::int64           autoKeyMaxAgeMs = 2 * 60 * 60 * 1000;   // only tests change it
    enum class AutoKey { kept, fromBeat, fromVoice };          // kept = the user's key was left alone, the voice alone did not tell
    struct AutoInfo
    {
        bool      active = false;                              // the current settings come from Auto ...
        bool      edited = false;                              // ... but one of the automatic parameters was changed since
        AutoStyle style  = AutoStyle::natural;
        AutoKey   key    = AutoKey::kept;                      // meaningful while active
        bool      canChangeStyle = false;                      // a voice was measured: applyAuto() works without listening again
        int       passes = 0;                                  // completed by this instance. Raised even if a pass changed no setting, and
                                                               // then there is no undo step; not raised by a cancel or a session load
    };
    void                  startAuto();                         // again while listening = start over
    void                  cancelAuto();                        // changes no setting
    bool                  autoListening() const noexcept       { return autoPending.load(); }   // also while waiting for the host to play
    AutoResult            autoResult() const;                  // while listening: progress. Afterwards: the measured voice
    AutoInfo              autoInfo() const;                    // cheap enough for a UI timer

    // Chooses the style. With a measured voice it is applied at once (one undo step, returns true); a key or voice type corrected by
    // hand survives that. While listening or before the first pass it is only remembered.
    bool                  applyAuto (AutoStyle);
    bool                  canUndoAuto() const;                 // it is still the latest undo step
    bool                  undoAuto();

    //---------------------------------------------------------------------------------------------- notes edited by hand
    // Not in the MIDI variant (hasNotes false: everything below does nothing and returns nothing).
    // Record -> play the song in the host -> notes appear -> move them. The recording and the notes are kept in the session, are the same
    // for A and B, and no preset touches them. `notesChanged` fires (asynchronously) after every change of take, notes or the states below.
    static constexpr bool hasNotes = ! isMidiVariant;
    // Armed: records what is sung while the host plays, in ONE pass. It switches itself off when the host stops after something was
    // recorded, when the host jumps back onto what this pass has recorded already (loop: the first round counts), and with every note edit,
    // drag, undo, redo and Clear. A pass without any voice changes nothing. A host that just ceases to call (Logic, on a silent track) has not
    // stopped: Record stays on, what was sung so far can be seen and used, and the pass goes on with the next call.
    void              setNoteRecording (bool);
    bool              noteRecording() const noexcept;
    void              setNotesOn (bool);                       // off = everything sounds as in Live; the edits stay. Kept in the session, default on
    bool              notesOn() const noexcept;
    bool              hostGivesTime() const noexcept;          // false after playing without a usable timeline position: recording cannot work
    bool              hostPlaying() const noexcept;
    double            hostSeconds() const noexcept;            // last known position of what is heard, -1 = none yet. Any thread
    const SungTake&   sungTake() const noexcept                { return take; }
    const NoteList&   notes() const noexcept                   { return noteList; }

    // One undo step. `edit` changes the list (Notes.h has the operations) and returns whether it did anything.
    bool              editNotes (const juce::String& name, const std::function<bool (NoteList&, std::uint32_t& nextId)>& edit);
    // Dragging: preview as often as you like, everything is heard at once; the end makes one undo step, or none if nothing changed.
    void              beginNoteDrag();
    void              previewNotes (const NoteList&);
    void              endNoteDrag (const juce::String& name, bool keep = true);
    void              clearNotes();                            // recording and notes; one undo step
    // Do the notes still belong to what is sung? Compared while the host plays (not offline), if there are edits and they are on. Off = the
    // voice does not match the recording: the edits are paused, as if switched off, until it fits again. Also off, but with nothing paused:
    // the recorded voice now sounds where nothing was recorded; then notesShift() is never 0.
    enum class NotesFit { fits, off };
    NotesFit          notesFit() const noexcept;
    double            notesShift() const noexcept;             // seconds by which moving all notes would fit, 0 = no clear answer
    void              shiftNotes (double seconds);             // moves take and notes; one undo step
    void              useNotesAnyway();                        // apply the edits regardless until the take changes
    bool              recordingFull() const noexcept;          // 20 minutes are used up
    // The note an automatic one would be pulled to right now: nearest allowed note of key + scale. For display and snapping.
    float             scaleNote (float sungMidi) const noexcept;
    juce::ChangeBroadcaster notesChanged;

    //---------------------------------------------------------------------------------------------- editor state
    // Kept in the session. (0, 0) = never set, use the default size.
    void                  setEditorSize (int width, int height) noexcept;
    juce::Point<int>      editorSize() const noexcept;

    // Fires (asynchronously, message thread) when preset name / list, A/B slot or the restored session changed.
    juce::ChangeBroadcaster uiChanges;

    //==============================================================================================
    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sampleRate, int maximumBlock) override;
    void releaseResources() override                  { resetRequested = true; }
    void reset() override                             { resetRequested = true; }   // any thread; done at the start of the next block
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    using juce::AudioProcessor::processBlock;
    using juce::AudioProcessor::processBlockBypassed;
    juce::AudioProcessorParameter* getBypassParameter() const override;

    bool acceptsMidi() const override                 { return isMidiVariant; }
    bool producesMidi() const override                { return false; }
    bool isMidiEffect() const override                { return false; }
    double getTailLengthSeconds() const override;

    // The factory presets, for AU hosts. A VST3 would turn them into an automatable "Program" parameter that could change the
    // latency, so there it is a single fixed program. The editor uses loadFactoryPreset() and friends in every format.
    int getNumPrograms() override                     { return hasPrograms() ? numFactoryPresets() : 1; }
    int getCurrentProgram() override;
    void setCurrentProgram (int) override;
    const juce::String getProgramName (int index) override;
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override                   { return true; }

private:
    using Values = std::array<float, (size_t) numParameters>;  // plain values in parameter order

    // What an A/B slot or an undo step holds. For the active slot `values` is stale: the parameters are the truth.
    static constexpr int numAutoParameters = 10;
    struct AutoMark                                            // "these settings come from Auto"
    {
        bool active = false;
        AutoStyle style = AutoStyle::natural;
        AutoKey key = AutoKey::kept;
        std::array<float, (size_t) numAutoParameters> applied {};
    };
    struct Sound
    {
        Values values {}, presetValues {};                     // presetValues: as loaded, to tell whether it was edited
        juce::String presetName;
        int factoryIndex = 0;                                  // -1 = user preset
        bool used = false;
        AutoMark autoMark;
    };
    struct Snapshot { Sound sound; int slot = 0; };
    class EditAction;

    void parameterValueChanged (int index, float) override;
    void parameterGestureChanged (int index, bool starting) override;
    void timerCallback() override;

    Values captureValues() const noexcept;
    Snapshot captureSnapshot() const;
    void applyValues (const Values&, bool withGestures);
    void applyStep (const Snapshot& from, const Snapshot& to);
    void performStep (const juce::String& name, const Snapshot& target);
    void tellHostOfState();
    bool hasPrograms() const noexcept                 { return wrapperType != wrapperType_VST3; }
    Values factoryValues (int index, const Values& current);
    void loadFactoryPreset (int index, bool fromHost);
    void updateLatency();
    void applyKey (const KeyMessage&);
    bool isKeyOfThisSong (const KeyMessage&) const;
    void pollAuto();
    void applyAuto (AutoStyle, bool chooseKey);
    static bool same (const AutoMark&, const AutoMark&) noexcept;
    bool agreesWith (const KeyMessage&) const;
    void refreshEngineParams (bool forceBypass) noexcept;
    void render (juce::AudioBuffer<float>&, const juce::MidiBuffer&, bool forceBypass) noexcept;
    static juce::File presetFile (const juce::String& name);
    std::unique_ptr<juce::XmlElement> toXml (const Values&, const juce::String& tag) const;
    Values fromXml (const juce::XmlElement&) const;
    void saveSettings (juce::XmlElement&) const;

    //---------------------------------------------------------------------------------------------- notes, see ProcessorNotes.cpp
    struct NotesState { std::shared_ptr<const SungTake> take; NoteList list; FitCheck::Answer fit; };
    struct NotesStep                                           // what an undo step holds
    {
        NotesState before, after;
        int session = 0;
    };
    class NotesAction;
    struct Segment                                             // a stretch of the timeline that was played in this pass
    {
        SungTake::Range range, uncut;                          // uncut: new frames that were not made into notes yet
        NoteList fresh;                                        // cut from the recording so far
    };
    // One recording, from the first frame until the host stops or jumps back, or an edit. Until somebody sings it changes nothing: `step` is
    // nullptr. Then the step is in the history already, and its `after` grows.
    struct Pass
    {
        std::shared_ptr<NotesStep> step;
        std::vector<Segment> segments;
        SungTake sung;                                         // what this pass has heard, without long silence
        std::vector<SungPoint> quiet;                          // the last moment without a voice: kept if a voice follows
        double voiceEnd = -1.0e9;
        std::uint32_t firstId = 1;
        int voicedFrames = 0;
        double lastTime = -1.0e9;                              // of the last frame
        double openUntil = -1.0e9;                             // a round of a loop may go on over the start of the pass up to here
        std::uint32_t stops = 0;                               // stopCount when it began
    };
    struct LoadedNotes { SungTake take; NoteList list; std::uint32_t nextId = 1, takeVersion = 0; FitCheck::Answer fit; bool anyway = false; };

    double readPlayHead (int numSamples) noexcept;             // audio thread. Position of the block, NaN = stopped or unknown
    void collectRecording();                                   // engine -> heardPoints
    void collectRecordingWithLock();
    void dropRecording();
    void pollNotes();
    void pollFit (const std::vector<SungPoint>&);
    void judgeFit();
    void setFit (const FitCheck::Answer&, bool anyway);
    FitCheck::Answer currentFit() const noexcept               { return { fitOff, fitShift, fitAway }; }
    bool addToPass (const SungPoint*, int count);              // one stretch without a jump. false = the pass is over
    void feedPass (const std::vector<SungPoint>&);
    bool roomFor (const std::vector<SungPoint>&);
    void storeSung (const std::vector<SungPoint>&);
    SungTake::Range rebuildTake (const Segment&, SungTake::Range);
    void keepIds (NoteList&);
    void cutPass (bool everything);                            // else one piece of limited length
    void cutSegment (Segment&) const;
    void finishPass();                                         // everything heard so far becomes notes; Record goes off
    void settlePass();                                         // the same for the notes, but the pass goes on
    void clearHistory();                                       // after loading a session
    void cancelDrag();
    void adoptLoadedNotes();
    void changeNotes (NoteList&&);
    void changeNotes (const NotesState&);
    std::shared_ptr<const SungTake> sharedTake();
    NotesState notesState()                                    { return { sharedTake(), noteList, currentFit() }; }
    std::shared_ptr<NotesStep> addNotesStep (const juce::String& name, NotesState before, bool recording = false);
    void applyNotesStep (NotesStep&, bool forward);
    void publishNotes();
    void saveNotes (juce::XmlElement& parent) const;           // any thread
    void loadNotes (const juce::XmlElement& parent);           // any thread

    // Take and list are read by the message thread freely; it holds notesLock while it changes them, others while they read them.
    SungTake take;
    NoteList noteList;
    std::uint32_t nextNoteId = 1;
    mutable juce::CriticalSection notesLock;                   // never held together with another lock, never by the audio thread
    std::uint32_t takeVersion = 0, versionCounter = 0;         // with notesLock
    std::unique_ptr<LoadedNotes> loadedNotes;                  // with notesLock: from a session, until the message thread takes it over
    mutable juce::String encodedTake;                          // with notesLock, belongs to encodedVersion
    mutable std::uint32_t encodedVersion = 0;
    MapExchange<NoteMap> noteMaps;                             // publish() with notesLock
    std::shared_ptr<const SungTake> takeCopy;                  // message thread, for undo; nullptr = the take has changed since
    std::vector<SungPoint> heardPoints;                        // with prepareLock
    std::unique_ptr<Pass> pass;
    std::optional<NoteList> beforeDrag;
    std::optional<NotesState> beforeLoad;                      // until the history is cleared and gets its step "Load"
    std::shared_ptr<NotesStep> loadStep;                       // the last one
    FitCheck fitCheck;
    int  notesSession = 0, quietTicks = 0, cutTicks = 0, sleepTicks = 0;
    std::uint32_t seenBlocks = 0, seenStops = 0;
    bool shownPlaying = false, shownTime = true, restingPass = false;

    std::atomic<bool> recordingArmed { false }, notesEnabled { true };
    std::atomic<bool> fitOff { false }, fitAway { false }, fitAnyway { false }, fitWanted { false }, takeFull { false };     // see notesFit()
    std::atomic<double> fitShift { 0.0 };
    std::atomic<bool> playingNow { false }, timeUsable { true }, audioAsleep { false };
    std::atomic<double> heardSeconds { -1.0 };
    std::atomic<std::uint32_t> blockCount { 0 }, stopCount { 0 };     // stopCount: how often the host has said that it stopped
    struct HostClock                                           // audio thread
    {
        double last = std::numeric_limits<double>::quiet_NaN(), lastLength = 0.0;
        double frozen = 0.0, running = 0.0;                    // seconds: position stands still while playing / moves while stopped
        double sinceCollected = 0.0;
        bool playing = false;
    } hostClock;
    double blockRate = 44100.0;

    Engine dsp;
    EngineParams engineParams;                                 // audio thread
    std::array<juce::RangedAudioParameter*, (size_t) numParameters> params {};
    std::array<const std::atomic<float>*, (size_t) numParameters> raw {};
    Values defaults {};

    mutable juce::CriticalSection prepareLock;                         // prepareToPlay() against the editor's engine calls; never the audio thread
    std::atomic<bool> prepared { false }, latencyDirty { false }, historyDirty { false }, resetRequested { false };
    std::atomic<double> tailSeconds { 0.5 };
    std::atomic<int>  pendingProgram { -1 }, currentProgram { 0 };
    std::atomic<int>  editorWidth { 0 }, editorHeight { 0 };

    // Edit recording
    int  editDepth = 0;
    bool hostChange = false;                                   // applying a program chosen by the host: no gestures
    Values gestureStart {};
    std::array<bool, (size_t) numParameters> inGesture {};

    // Presets and A/B. Locked because hosts save and restore on any thread.
    mutable juce::CriticalSection stateLock;
    std::array<Sound, 2> slots;
    std::atomic<int> slot { 0 };
    int autoPasses = 0;
    AutoResult measuredVoice;                                  // ready = there is one
    std::atomic<bool> autoPending { false };
    ReceivedKey received;
    long long usedKeySentAt = 0;                               // the last sent key this instance has applied, 0 = none
    KeyLink keyLink;
    struct Held { float user = -1.0f, preset = -1.0f; } heldVoice, heldQuality;   // see factoryValues()

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (Processor)
};
} // namespace ovt
