#pragma once
// "OVT Key": sits on the beat, passes the audio through untouched, finds the key and sends it to all OVT instances.
//
// Threads: everything below that is not marked otherwise belongs to the message thread.
#include "../ClosingLock.h"
#include "../../dsp/key/KeyAnalyzer.h"
#include "../link/KeyLink.h"
#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_audio_formats/juce_audio_formats.h>
#include <optional>

namespace ovt
{
class KeyProcessor final : public juce::AudioProcessor
{
    ClosingLock closingLock;                                  // first member, see there

public:
    KeyProcessor();
    ~KeyProcessor() override;

    //==============================================================================================
    // For the editor. `uiChanges` announces everything except the running live result and the progress: poll those with a timer.

    enum class Source { live, file };                         // where the shown result comes from

    // What to show now: the file's result, the held one, or the live one. After a session was restored, or the host changed the
    // sample rate, the earlier result stays until the new listening is at least as good. confidence == 0: nothing to show yet.
    KeyResult result() const;
    Source    source() const;
    juce::String sourceFileName() const;                      // empty for Source::live
    bool      isListening() const noexcept;                   // live, not held, and audio has arrived in the last half second

    void restart();                                           // "Listen again": forget everything incl. file and correction, go live
    void setHold (bool shouldHold);                           // freeze the live result; false = keep listening and refining
    bool isHeld() const noexcept;

    //---------------------------------------------------------------------------------------------- the user's correction
    // One of the runners-up or any other key. Valid until restart() or the next file.
    void setCorrection (int key, Scale scale);                // every scale but custom
    void clearCorrection();
    bool hasCorrection() const;
    bool hasKey() const;                                      // chosenKey() is meaningful: a correction, or a result with confidence > 0
    KeyCandidate chosenKey() const;                           // the correction, otherwise result().best. This is what send() sends

    //---------------------------------------------------------------------------------------------- dropped file
    struct FileJob
    {
        enum class State { idle, running, done, cancelled, failed };
        State        state = State::idle;
        float        progress = 0.0f;                         // 0..1 while running
        juce::String fileName;
        juce::String error;                                   // plain sentence when failed
    };

    static juce::String supportedFilePatterns();              // e.g. "*.wav;*.aiff;..." of this platform, for file choosers
    static bool canRead (const juce::File&);                  // by name only; for highlighting the drop zone
    void    analyseFile (const juce::File&);                  // returns at once; replaces a running analysis
    void    cancelFile();                                     // the earlier result stays
    FileJob fileJob() const;

    //---------------------------------------------------------------------------------------------- sending
    // Sends chosenKey() to all OVT instances of this user whose "Key Link" is on. False: nothing to send, or other processes
    // could not be reached.
    bool send (bool withConcertA);
    std::optional<KeyMessage> lastSent() const;               // what was sent last from here, kept in the session
    bool isSentUpToDate (bool withConcertA) const;            // lastSent() still says what send() would send now

    //---------------------------------------------------------------------------------------------- editor state
    void              setEditorSize (int width, int height) noexcept;   // (0, 0) = never set
    juce::Point<int>  editorSize() const noexcept;
    void              setSendConcertA (bool);                 // the "also set Concert A" option, kept in the session (default off)
    bool              sendsConcertA() const noexcept;

    juce::ChangeBroadcaster uiChanges;                        // asynchronous, message thread

    //==============================================================================================
    // juce::AudioProcessor
    const juce::String getName() const override;
    void prepareToPlay (double sampleRate, int maximumBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;
    void processBlockBypassed (juce::AudioBuffer<float>&, juce::MidiBuffer&) override {}   // in == out already
    using juce::AudioProcessor::processBlock;
    using juce::AudioProcessor::processBlockBypassed;

    bool acceptsMidi() const override                 { return false; }
    bool producesMidi() const override                { return false; }
    bool isMidiEffect() const override                { return false; }
    double getTailLengthSeconds() const override      { return 0.0; }
    int getNumPrograms() override                     { return 1; }
    int getCurrentProgram() override                  { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override  { return "Default"; }
    void changeProgramName (int, const juce::String&) override {}
    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;
    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override                   { return true; }

private:
    class FileReader;

    KeyResult liveResult() const;
    void fileFinished (const KeyResult&, const juce::String& fileName);
    void stateChanged();

    KeyAnalyzer analyzer;
    mutable juce::CriticalSection prepareLock;                // prepareToPlay() against result(); never the audio thread
    double preparedRate = 0.0;
    std::atomic<bool> prepared { false }, restartRequested { false }, held { false }, showsFile { false }, concertAOption { false };
    std::atomic<juce::uint32> lastAudioMs { 0 };
    std::atomic<int> editorWidth { 0 }, editorHeight { 0 };

    mutable juce::CriticalSection stateLock;                  // everything below; hosts save and restore on any thread
    KeyResult carried, fileResult;                            // carried: from the session or from before a re-prepare / hold
    juce::String shownFile;
    std::optional<KeyCandidate> correction;
    std::optional<KeyMessage> sent;

    KeyLink link;
    std::unique_ptr<FileReader> reader;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (KeyProcessor)
};
} // namespace ovt
