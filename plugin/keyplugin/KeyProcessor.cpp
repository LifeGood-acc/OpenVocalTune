#include "KeyProcessor.h"
#include "KeyEditorFactory.h"

#ifndef JucePlugin_Name
 #define JucePlugin_Name "OVT Key"
#endif

namespace ovt
{
namespace
{
constexpr auto   stateTag       = "OVTKeyState";
constexpr int    stateVersion   = 1;
constexpr double maxFileSeconds = 8 * 60;              // more does not make the key any clearer
constexpr int64_t maxFileFloats = 48'000'000;          // 192 MB; above that the file is folded to mono while reading

float finite (double v, double lo, double hi, double fallback) noexcept
{
    return (float) (std::isfinite (v) ? juce::jlimit (lo, hi, v) : fallback);
}

bool isKey (int key, int scale) noexcept               { return key >= 0 && key < 12 && scale >= 0 && scale < (int) Scale::custom; }

std::unique_ptr<juce::XmlElement> toXml (const KeyResult& r, const char* tag)
{
    auto xml = std::make_unique<juce::XmlElement> (tag);
    xml->setAttribute ("confidence", (double) r.confidence);
    xml->setAttribute ("tuningCents", (double) r.tuningCents);
    xml->setAttribute ("concertA", (double) r.concertA);
    xml->setAttribute ("seconds", (double) r.secondsAnalysed);

    juce::StringArray chroma;
    for (auto c : r.chroma)
        chroma.add (juce::String (c, 4));
    xml->setAttribute ("chroma", chroma.joinIntoString (" "));

    const auto add = [&xml] (const char* name, const KeyCandidate& c)
    {
        auto* e = xml->createNewChildElement (name);
        e->setAttribute ("key", c.key);
        e->setAttribute ("scale", (int) c.scale);
        e->setAttribute ("score", (double) c.score);
    };

    add ("Best", r.best);
    for (auto& c : r.ranking)
        add ("Candidate", c);
    return xml;
}

// Whatever does not make sense gives an empty result, never a wrong key.
KeyResult resultFromXml (const juce::XmlElement* xml)
{
    KeyResult r;

    if (xml == nullptr)
        return r;

    const auto candidate = [] (const juce::XmlElement& e, KeyCandidate& c)
    {
        const int key = e.getIntAttribute ("key", -1), scale = e.getIntAttribute ("scale", -1);
        if (! isKey (key, scale))
            return false;
        c = { key, (Scale) scale, finite (e.getDoubleAttribute ("score"), -1.0e6, 1.0e6, 0.0) };
        return true;
    };

    const auto* best = xml->getChildByName ("Best");
    if (best == nullptr || ! candidate (*best, r.best))
        return {};

    size_t i = 0;
    for (const auto* e : xml->getChildWithTagNameIterator ("Candidate"))
        if (i < r.ranking.size() && candidate (*e, r.ranking[i]))
            ++i;

    if (i < r.ranking.size())
        return {};

    r.confidence      = finite (xml->getDoubleAttribute ("confidence"), 0.0, 1.0, 0.0);
    r.tuningCents     = finite (xml->getDoubleAttribute ("tuningCents"), -50.0, 50.0, 0.0);
    r.concertA        = finite (xml->getDoubleAttribute ("concertA", 440.0), 415.0, 466.0, 440.0);
    r.secondsAnalysed = finite (xml->getDoubleAttribute ("seconds"), 0.0, 1.0e7, 0.0);

    const auto chroma = juce::StringArray::fromTokens (xml->getStringAttribute ("chroma"), " ", "");
    for (size_t n = 0; n < r.chroma.size() && (int) n < chroma.size(); ++n)
        r.chroma[n] = finite (chroma[(int) n].getDoubleValue(), 0.0, 1.0, 0.0);

    return r;
}
} // namespace

//==================================================================================================
// One thread per instance, started with the first file. A new job outdates the running one, which then gives up at its next progress call.
class KeyProcessor::FileReader final : private juce::Thread
{
public:
    explicit FileReader (KeyProcessor& p) : juce::Thread ("OVT Key file"), owner (p) {}

    ~FileReader() override
    {
        cancel();
        signalThreadShouldExit();
        notify();
        stopThread (-1);                               // never kill it: it may hold a lock
    }

    void start (const juce::File& file)
    {
        {
            const juce::ScopedLock sl (lock);
            ++wanted;
            pending = file;
            job = { FileJob::State::running, 0.0f, file.getFileName(), {} };
        }
        if (! isThreadRunning())
            startThread (juce::Thread::Priority::low);
        notify();
    }

    void cancel()
    {
        const juce::ScopedLock sl (lock);
        ++wanted;
        pending = juce::File();
        if (job.state == FileJob::State::running)
            job.state = FileJob::State::cancelled;
    }

    FileJob status() const
    {
        const juce::ScopedLock sl (lock);
        return job;
    }

private:
    void run() override
    {
        while (! threadShouldExit())
        {
            juce::File file;
            int id = 0;
            {
                const juce::ScopedLock sl (lock);
                std::swap (file, pending);
                id = wanted;
            }

            if (file == juce::File())
            {
                wait (-1);
                continue;
            }

            juce::String error;
            KeyResult result;

            try                                        { error = analyse (file, id, result); }
            catch (const std::exception&)              { error = "There is not enough memory to read this file."; }

            {
                const juce::ScopedLock sl (lock);
                if (id != wanted)
                    continue;

                job.state = error.isEmpty() ? FileJob::State::done : FileJob::State::failed;
                job.error = error;
                job.progress = error.isEmpty() ? 1.0f : 0.0f;
                if (error.isEmpty())
                    owner.fileFinished (result, job.fileName);
            }

            if (error.isEmpty())
                owner.stateChanged();                  // the wrappers pass it on to the message thread
            else
                owner.uiChanges.sendChangeMessage();
        }
    }

    bool report (int id, float progress)               // false = give up
    {
        const juce::ScopedLock sl (lock);
        if (id != wanted || threadShouldExit())
            return false;
        job.progress = juce::jlimit (0.0f, 1.0f, progress);
        return true;
    }

    juce::String analyse (const juce::File& file, int id, KeyResult& result)
    {
        if (! file.existsAsFile())
            return "The file was not found.";

        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        const std::unique_ptr<juce::AudioFormatReader> input (formats.createReaderFor (file));

        if (input == nullptr || input->numChannels == 0 || ! (input->sampleRate >= 8000.0 && input->sampleRate <= 400000.0))
            return "This file cannot be read as audio on this computer.";

        const auto length = juce::jmin ((juce::int64) (input->sampleRate * maxFileSeconds), input->lengthInSamples);

        if (length < (juce::int64) input->sampleRate)
            return "This file is too short.";

        const int  readChannels = (int) juce::jmin (2u, input->numChannels);
        const bool fold = readChannels == 2 && length * 2 > maxFileFloats;
        const int  channels = fold ? 1 : readChannels;
        constexpr int chunk = 1 << 16;
        constexpr float readingShare = 0.25f;
        juce::AudioBuffer<float> audio (channels, (int) length), pair (fold ? 2 : 0, fold ? chunk : 0);

        for (juce::int64 pos = 0; pos < length;)
        {
            const int n = (int) juce::jmin ((juce::int64) chunk, length - pos);
            auto& target = fold ? pair : audio;

            if (! input->read (&target, fold ? 0 : (int) pos, n, pos, true, true))
                return "The file is damaged or its disk was removed.";

            if (fold)
            {
                audio.copyFrom (0, (int) pos, pair, 0, 0, n);
                audio.addFrom (0, (int) pos, pair, 1, 0, n);
                audio.applyGain (0, (int) pos, n, 0.5f);
            }

            pos += n;
            if (! report (id, readingShare * (float) ((double) pos / (double) length)))
                return {};                             // outdated: the caller drops it
        }

        result = KeyAnalyzer::analyse (audio.getArrayOfReadPointers(), channels, (long long) length, input->sampleRate,
                                       [&] (float p) { return report (id, readingShare + (1.0f - readingShare) * p); });

        return result.confidence > 0.0f ? juce::String() : juce::String ("No key was found: too short, too quiet, or only drums.");
    }

    KeyProcessor& owner;
    juce::CriticalSection lock;                        // may be held while taking the owner's stateLock, never the other way round
    FileJob job;
    juce::File pending;
    int wanted = 0;
};

//==================================================================================================
KeyProcessor::KeyProcessor()
    : AudioProcessor (BusesProperties().withInput  ("Input",  juce::AudioChannelSet::stereo(), true)
                                       .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      reader (std::make_unique<FileReader> (*this))
{
}

KeyProcessor::~KeyProcessor()
{
    reader.reset();                                    // before the lock: its last job may still report to the message thread
    closingLock.close();
}

const juce::String KeyProcessor::getName() const                  { return JucePlugin_Name; }
juce::AudioProcessorEditor* KeyProcessor::createEditor()          { return createKeyEditor (*this); }

bool KeyProcessor::isBusesLayoutSupported (const BusesLayout& layout) const
{
    const auto in = layout.getMainInputChannelSet();
    return in == layout.getMainOutputChannelSet() && (in == juce::AudioChannelSet::mono() || in == juce::AudioChannelSet::stereo());
}

void KeyProcessor::prepareToPlay (double sampleRate, int)
{
    // Hosts prepare again at every start of the transport. What was heard so far must survive that.
    if (prepared.load() && juce::exactlyEqual (sampleRate, preparedRate))
        return;

    const auto before = liveResult();
    {
        const juce::ScopedLock sl (stateLock);
        carried = before;
    }

    const juce::ScopedLock sl (prepareLock);
    analyzer.prepare (sampleRate);
    preparedRate = sampleRate;
    prepared = true;
}

// The audio is never written to: what comes in goes out, bit for bit.
void KeyProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    const juce::ScopedNoDenormals noDenormals;

    if (! prepared.load (std::memory_order_acquire))
        return;

    if (restartRequested.load (std::memory_order_acquire))
    {
        analyzer.reset();
        restartRequested.store (false, std::memory_order_release);
    }

    const int channels = juce::jmin (2, buffer.getNumChannels(), getTotalNumInputChannels());

    if (channels == 0 || buffer.getNumSamples() == 0)
        return;

    lastAudioMs.store (juce::jmax ((juce::uint32) 1, juce::Time::getMillisecondCounter()), std::memory_order_relaxed);

    if (! held.load (std::memory_order_relaxed) && ! showsFile.load (std::memory_order_relaxed))
        analyzer.process (buffer.getArrayOfReadPointers(), channels, buffer.getNumSamples());
}

//==================================================================================================
KeyResult KeyProcessor::liveResult() const
{
    KeyResult now;
    if (prepared.load() && ! restartRequested.load())
    {
        const juce::ScopedLock sl (prepareLock);
        now = analyzer.result();
    }

    const juce::ScopedLock sl (stateLock);
    const bool worse = now.confidence < carried.confidence && now.secondsAnalysed < carried.secondsAnalysed;
    return held.load() || worse ? carried : now;
}

KeyResult KeyProcessor::result() const
{
    if (showsFile.load())
    {
        const juce::ScopedLock sl (stateLock);
        return fileResult;
    }

    return liveResult();
}

KeyProcessor::Source KeyProcessor::source() const                 { return showsFile.load() ? Source::file : Source::live; }

juce::String KeyProcessor::sourceFileName() const
{
    const juce::ScopedLock sl (stateLock);
    return showsFile.load() ? shownFile : juce::String();
}

bool KeyProcessor::isListening() const noexcept
{
    const auto last = lastAudioMs.load();
    return last != 0 && juce::Time::getMillisecondCounter() - last < 500 && ! held.load() && ! showsFile.load();
}

void KeyProcessor::restart()
{
    reader->cancel();
    {
        const juce::ScopedLock sl (stateLock);
        carried = fileResult = {};
        shownFile.clear();
        correction.reset();
        restartRequested = true;
        showsFile = false;
        held = false;
    }
    stateChanged();
}

// By the user, not by listening: only then may the host ask whether to save the session.
void KeyProcessor::stateChanged()
{
    uiChanges.sendChangeMessage();
    updateHostDisplay (ChangeDetails().withNonParameterStateChanged (true));
}

void KeyProcessor::setHold (bool shouldHold)
{
    if (held.load() == shouldHold)
        return;

    if (shouldHold)
    {
        const auto now = liveResult();
        const juce::ScopedLock sl (stateLock);
        carried = now;
        held = true;
    }
    else
    {
        held = false;
    }

    stateChanged();
}

bool KeyProcessor::isHeld() const noexcept                        { return held.load(); }

//==================================================================================================
void KeyProcessor::setCorrection (int key, Scale scale)
{
    if (! isKey (key, (int) scale))
        return;
    {
        const juce::ScopedLock sl (stateLock);
        if (correction.has_value() && correction->key == key && correction->scale == scale)
            return;
        correction = KeyCandidate { key, scale, 1.0f };
    }
    stateChanged();
}

void KeyProcessor::clearCorrection()
{
    {
        const juce::ScopedLock sl (stateLock);
        if (! correction.has_value())
            return;
        correction.reset();
    }
    stateChanged();
}

bool KeyProcessor::hasCorrection() const
{
    const juce::ScopedLock sl (stateLock);
    return correction.has_value();
}

bool KeyProcessor::hasKey() const                                 { return hasCorrection() || result().confidence > 0.0f; }

KeyCandidate KeyProcessor::chosenKey() const
{
    {
        const juce::ScopedLock sl (stateLock);
        if (correction.has_value())
            return *correction;
    }
    return result().best;
}

//==================================================================================================
juce::String KeyProcessor::supportedFilePatterns()
{
    static const auto patterns = []
    {
        juce::AudioFormatManager formats;
        formats.registerBasicFormats();
        return formats.getWildcardForAllFormats();
    }();
    return patterns;
}

bool KeyProcessor::canRead (const juce::File& file)
{
    return file.hasFileExtension (supportedFilePatterns().removeCharacters ("*"));
}

void KeyProcessor::analyseFile (const juce::File& file)
{
    reader->start (file);
    uiChanges.sendChangeMessage();
}

void KeyProcessor::cancelFile()
{
    reader->cancel();
    uiChanges.sendChangeMessage();
}

KeyProcessor::FileJob KeyProcessor::fileJob() const               { return reader->status(); }

void KeyProcessor::fileFinished (const KeyResult& r, const juce::String& fileName)    // reader thread
{
    const juce::ScopedLock sl (stateLock);
    fileResult = r;
    shownFile  = fileName;
    correction.reset();
    showsFile  = true;
}

//==================================================================================================
bool KeyProcessor::send (bool withConcertA)
{
    if (! hasKey())
        return false;

    const auto chosen = chosenKey();
    KeyMessage m;
    m.key         = chosen.key;
    m.scale       = (int) chosen.scale;
    m.concertA    = result().concertA;
    m.setConcertA = withConcertA;
    m.sentAtMs    = juce::Time::currentTimeMillis();

    if (! link.send (m))
        return false;
    {
        const juce::ScopedLock sl (stateLock);
        sent = m;
    }
    stateChanged();
    return true;
}

std::optional<KeyMessage> KeyProcessor::lastSent() const
{
    const juce::ScopedLock sl (stateLock);
    return sent;
}

bool KeyProcessor::isSentUpToDate (bool withConcertA) const
{
    const auto last = lastSent();

    if (! last.has_value() || ! hasKey())
        return false;

    const auto now = chosenKey();
    return last->key == now.key && last->scale == (int) now.scale && last->setConcertA == withConcertA
        && (! withConcertA || std::abs (last->concertA - result().concertA) <= 0.1f);
}

void KeyProcessor::setEditorSize (int width, int height) noexcept
{
    editorWidth  = juce::jlimit (0, 16384, width);
    editorHeight = juce::jlimit (0, 16384, height);
}

juce::Point<int> KeyProcessor::editorSize() const noexcept        { return { editorWidth.load(), editorHeight.load() }; }

void KeyProcessor::setSendConcertA (bool b)
{
    if (concertAOption.exchange (b) != b)
        stateChanged();
}

bool KeyProcessor::sendsConcertA() const noexcept                 { return concertAOption.load(); }

//==================================================================================================
void KeyProcessor::getStateInformation (juce::MemoryBlock& destination)
{
    const auto live = liveResult();
    juce::XmlElement xml (stateTag);
    {
        const juce::ScopedLock sl (stateLock);
        xml.setAttribute ("version", stateVersion);
        xml.setAttribute ("held", held.load() ? 1 : 0);
        xml.setAttribute ("sendConcertA", concertAOption.load() ? 1 : 0);
        xml.setAttribute ("editorWidth", editorWidth.load());
        xml.setAttribute ("editorHeight", editorHeight.load());
        xml.addChildElement (toXml (live, "Live").release());

        if (showsFile.load())
        {
            auto* e = xml.createNewChildElement ("File");
            e->setAttribute ("name", shownFile);
            e->addChildElement (toXml (fileResult, "Result").release());
        }

        if (correction.has_value())
        {
            auto* e = xml.createNewChildElement ("Correction");
            e->setAttribute ("key", correction->key);
            e->setAttribute ("scale", (int) correction->scale);
        }

        if (sent.has_value())
        {
            auto* e = xml.createNewChildElement ("Sent");
            e->setAttribute ("key", sent->key);
            e->setAttribute ("scale", sent->scale);
            e->setAttribute ("concertA", (double) sent->concertA);
            e->setAttribute ("setConcertA", sent->setConcertA ? 1 : 0);
            e->setAttribute ("at", juce::String (sent->sentAtMs));
        }
    }
    copyXmlToBinary (xml, destination);
}

// Restores what was shown. Never sends anything.
void KeyProcessor::setStateInformation (const void* data, int size)
{
    if (data == nullptr || size <= 0)
        return;

    const auto xml = getXmlFromBinary (data, size);

    if (xml == nullptr || ! xml->hasTagName (stateTag))
        return;

    const auto live = resultFromXml (xml->getChildByName ("Live"));
    const auto* file = xml->getChildByName ("File");
    const auto fromFile = resultFromXml (file != nullptr ? file->getChildByName ("Result") : nullptr);
    std::optional<KeyCandidate> corrected;
    std::optional<KeyMessage> lastSentMessage;

    if (const auto* e = xml->getChildByName ("Correction"))
        if (const int key = e->getIntAttribute ("key", -1), scale = e->getIntAttribute ("scale", -1); isKey (key, scale))
            corrected = KeyCandidate { key, (Scale) scale, 1.0f };

    if (const auto* e = xml->getChildByName ("Sent"))
        if (const int key = e->getIntAttribute ("key", -1), scale = e->getIntAttribute ("scale", -1); isKey (key, scale))
            lastSentMessage = KeyMessage { key, scale, finite (e->getDoubleAttribute ("concertA", 440.0), 415.0, 466.0, 440.0),
                                           e->getIntAttribute ("setConcertA") != 0, e->getStringAttribute ("at").getLargeIntValue() };

    reader->cancel();
    {
        const juce::ScopedLock sl (stateLock);
        carried          = live;
        fileResult       = fromFile;
        shownFile        = file != nullptr ? file->getStringAttribute ("name").substring (0, 256) : juce::String();
        correction       = corrected;
        sent             = lastSentMessage;
        restartRequested = true;
        showsFile        = fromFile.confidence > 0.0f;
        held             = xml->getIntAttribute ("held") != 0;
        concertAOption   = xml->getIntAttribute ("sendConcertA") != 0;
    }
    setEditorSize (xml->getIntAttribute ("editorWidth"), xml->getIntAttribute ("editorHeight"));
    uiChanges.sendChangeMessage();
}
} // namespace ovt

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()          { return new ovt::KeyProcessor(); }
