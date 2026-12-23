// Key detection for full mixes: tuning-corrected log-frequency spectrum in segments of about two seconds, scored by a small
// transposition-equivariant model (learned key profiles, see KeyModel.h). The audio thread only runs the front end and stores
// segments; everything that depends on the global tuning happens on the reading side, in result().
#include "KeyAnalyzer.h"
#include "KeyFrontEnd.h"
#include "KeyModel.h"
#include <atomic>
#include <cstdint>

namespace ovt
{
namespace
{
using namespace keydetail;

constexpr int kSegmentHops = 10;                                                // about 1.86 s of music; silent frames are skipped
constexpr int kMaxSegments = 192;                                               // the newest six minutes count

struct Segment
{
    std::array<float, kFineBins> spectrum {};
    float tuneCos = 0.0f, tuneSin = 0.0f, hops = 0.0f;
};

// Single writer (audio thread), any number of readers, nobody waits.
class SharedSegment
{
public:
    void write (const Segment& s, std::uint32_t id) noexcept
    {
        stamp.store (0, std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_release);
        for (size_t i = 0; i < s.spectrum.size(); ++i)
            data[i].store (s.spectrum[i], std::memory_order_relaxed);
        data[kFineBins].store (s.tuneCos, std::memory_order_relaxed);
        data[kFineBins + 1].store (s.tuneSin, std::memory_order_relaxed);
        data[kFineBins + 2].store (s.hops, std::memory_order_relaxed);
        stamp.store (id, std::memory_order_release);
    }
    // False when the slot holds something else, or was rewritten meanwhile.
    bool read (Segment& s, std::uint32_t id) const noexcept
    {
        if (stamp.load (std::memory_order_acquire) != id)
            return false;
        for (size_t i = 0; i < s.spectrum.size(); ++i)
            s.spectrum[i] = data[i].load (std::memory_order_relaxed);
        s.tuneCos = data[kFineBins].load (std::memory_order_relaxed);
        s.tuneSin = data[kFineBins + 1].load (std::memory_order_relaxed);
        s.hops    = data[kFineBins + 2].load (std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_acquire);
        return stamp.load (std::memory_order_relaxed) == id;
    }
private:
    std::atomic<std::uint32_t> stamp { 0 };
    std::array<std::atomic<float>, kFineBins + 3> data {};
};

using Semitones = std::array<float, kSemitones>;

Semitones toSemitones (const std::array<float, kFineBins>& fine, float dev) noexcept
{
    Semitones out {};
    for (int i = 0; i < kFineBins; ++i)
    {
        const float pos = std::clamp (static_cast<float> (i) + dev * kBinsPerSemitone, 0.0f, static_cast<float> (kFineBins) - 1.001f);
        const auto k = static_cast<size_t> (pos);
        const float frac = pos - static_cast<float> (k);
        out[static_cast<size_t> (i / kBinsPerSemitone)] += fine[k] * (1.0f - frac) + fine[k + 1] * frac;
    }
    return out;
}

struct Evidence                                                                 // what the audio thread has collected, read back
{
    float hops = 0.0f, dev = 0.0f;                                              // dev: tuning in semitones
    Semitones semitones {};                                                     // sum over everything, for the display
};

float interpolate (const float* table, int size, float x) noexcept
{
    const float c = std::clamp (x, 0.0f, static_cast<float> (size - 1) - 1.0e-3f);
    const auto i = static_cast<size_t> (c);
    return table[i] + (table[i + 1] - table[i]) * (c - static_cast<float> (i));
}

KeyResult conclude (KeyModel::Logits logits, const Evidence& e, double hopSeconds) noexcept
{
    KeyResult r;
    r.secondsAnalysed = e.hops * static_cast<float> (hopSeconds);
    if (e.hops <= 0.0f)
        return r;
    r.tuningCents = std::clamp (100.0f * e.dev, -50.0f, 50.0f);
    r.concertA    = 440.0f * std::exp2 (r.tuningCents / 1200.0f);

    // Display: middle register plus some bass.
    std::array<float, 12> bass {}, mid {};
    for (size_t s = 0; s < e.semitones.size(); ++s)
        (s < 24 ? bass : mid)[s % 12] += e.semitones[s];
    const float bassMax = *std::max_element (bass.begin(), bass.end()) + 1.0e-12f, midMax = *std::max_element (mid.begin(), mid.end()) + 1.0e-12f;
    for (size_t i = 0; i < 12; ++i)
        r.chroma[i] = mid[i] / midMax + 0.4f * bass[i] / bassMax;
    const float top = *std::max_element (r.chroma.begin(), r.chroma.end());
    if (top <= 0.0f)
        return r;
    for (float& c : r.chroma) c /= top;

    // Probabilities. The temperature depends on how much has been heard; fitted on songs the model had not seen (bench/key/fit.py).
    const float heard = std::log2 (std::max (1.0f, e.hops / static_cast<float> (kSegmentHops)));
    const float temperature = interpolate (modeldata::kTemperature, modeldata::kTemperatureSize, heard);
    const float best = *std::max_element (logits.begin(), logits.end());
    float sum = 0.0f;
    for (float& l : logits) { l = std::exp ((l - best) / temperature); sum += l; }
    std::array<KeyCandidate, 24> all;
    for (int k = 0; k < 24; ++k)
        all[static_cast<size_t> (k)] = { k % 12, k < 12 ? Scale::major : Scale::naturalMinor, logits[static_cast<size_t> (k)] / sum };
    std::partial_sort (all.begin(), all.begin() + 3, all.end(), [] (const auto& a, const auto& b) { return a.score > b.score; });
    std::copy_n (all.begin(), 3, r.ranking.begin());
    r.best = r.ranking[0];

    // The model was also shown drum loops and noise, with "every key alike" as the answer. Below this probability there is nothing to
    // report: on the fitting material that holds for 83 % of the drum loops and 1 % of the songs (whose key is then a guess anyway).
    constexpr float noKey = 0.18f;
    r.confidence = r.secondsAnalysed < 3.0f || r.best.score < noKey ? 0.0f : std::min (r.best.score, 1.0f);
    return r;
}
} // namespace

struct KeyAnalyzer::Impl
{
    // ---- audio thread -----------------------------------------------------------------------------------------------------
    FrontEnd frontEnd;
    Segment open;
    std::uint32_t serial = 0;                                                   // ids are never reused, not even after a reset
    std::uint32_t openId = 0, first = 1;

    // ---- shared -------------------------------------------------------------------------------------------------------------
    std::vector<SharedSegment> store { static_cast<size_t> (kMaxSegments) };    // slot = id % kMaxSegments
    SharedSegment shownOpen;
    std::atomic<std::uint64_t> range { 0 };                                     // first id after the reset << 32 | id of the open segment
    std::atomic<double> hopSeconds { 0.19 };

    // ---- readers, one at a time ------------------------------------------------------------------------------------------------
    struct Cached
    {
        std::uint32_t id = 0;
        bool settled = false;                                                   // stage B has seen all neighbours it will ever get
        std::array<KeyModel::Hidden, modeldata::kModels> single, full;
        Segment raw;
        Semitones semitones {};                                               // spectrum after tuning
    };
    mutable std::atomic_flag busy = ATOMIC_FLAG_INIT;
    mutable std::vector<Cached> cache { static_cast<size_t> (kMaxSegments) };
    mutable Cached openCache;
    mutable float cachedDev = 10.0f;

    // The last answer, for a reader that finds the cache in use.
    static constexpr size_t kWords = 25;
    mutable std::atomic<std::uint32_t> resultStamp { 0 };
    mutable std::array<std::atomic<float>, kWords> shownResult {};

    Impl() { for (int m = 0; m < modeldata::kModels; ++m) (void) KeyModel::instance (m); startRange(); }

    void startRange() noexcept
    {
        first = openId = ++serial;
        open = {};
        shownOpen.write (open, openId);
        publishRange();
    }
    void publishRange() noexcept { range.store ((static_cast<std::uint64_t> (first) << 32) | openId, std::memory_order_release); }

    void add (const Frame& f) noexcept
    {
        if (! f.musical)
            return;
        for (size_t i = 0; i < f.spectrum.size(); ++i)
            open.spectrum[i] += f.spectrum[i];
        open.tuneCos += f.tuneCos;
        open.tuneSin += f.tuneSin;
        open.hops += 1.0f;
        if (open.hops >= static_cast<float> (kSegmentHops))
        {
            store[openId % kMaxSegments].write (open, openId);
            openId = ++serial;
            open = {};
        }
        shownOpen.write (open, openId);
        publishRange();
    }

    // ---- reading side ---------------------------------------------------------------------------------------------------------
    bool compute (KeyResult& out) const noexcept
    {
        const std::uint64_t r = range.load (std::memory_order_acquire);
        const auto begin = static_cast<std::uint32_t> (r >> 32), end = static_cast<std::uint32_t> (r);
        const std::uint32_t oldest = end - begin > kMaxSegments - 1u ? end - (kMaxSegments - 1u) : begin;   // one slot of slack for the writer
        Evidence e;
        float c = 0.0f, s = 0.0f;
        for (std::uint32_t id = oldest; id != end; ++id)
        {
            Cached& slot = cache[id % kMaxSegments];
            if (slot.id != id)
            {
                slot.id = 0;
                slot.settled = false;
                if (! store[id % kMaxSegments].read (slot.raw, id))
                    return false;                                               // reset or overtaken in this very moment
                slot.id = id;
                slot.raw.hops = -slot.raw.hops;                                 // negative: stage A still to do
            }
            c += slot.raw.tuneCos; s += slot.raw.tuneSin;
            e.hops += std::abs (slot.raw.hops);
        }
        Cached& now = openCache;
        if (! shownOpen.read (now.raw, end)) now.raw = {};
        c += now.raw.tuneCos; s += now.raw.tuneSin;
        e.hops += now.raw.hops;
        if (e.hops <= 0.0f)
        {
            out = {};
            return true;
        }
        e.dev = std::atan2 (s, c) / (2.0f * kPi);
        if (std::abs (e.dev - cachedDev) > 0.03f)                               // re-tune everything only when it matters
        {
            cachedDev = e.dev;
            for (auto& slot : cache) { slot.raw.hops = -std::abs (slot.raw.hops); slot.settled = false; }
        }

        const auto stageA = [&] (Cached& slot, float hops)
        {
            slot.semitones = toSemitones (slot.raw.spectrum, cachedDev);
            auto x = slot.semitones;
            for (float& v : x) v *= 5.0f / hops;                                // scale of the training data: sums over five frames
            for (int m = 0; m < modeldata::kModels; ++m)
                KeyModel::instance (m).segment (x, slot.single[static_cast<size_t> (m)]);
        };
        for (std::uint32_t id = oldest; id != end; ++id)
        {
            Cached& slot = cache[id % kMaxSegments];
            if (slot.raw.hops < 0.0f)
            {
                slot.raw.hops = -slot.raw.hops;
                stageA (slot, slot.raw.hops);
            }
        }
        const bool useOpen = now.raw.hops > 0.0f;
        if (useOpen) stageA (now, now.raw.hops);

        std::array<KeyModel::Hidden, modeldata::kModels> mean {};
        float weight = 0.0f;
        const auto count = static_cast<int> (end - oldest) + (useOpen ? 1 : 0);
        const auto slotAt = [&] (int i) -> Cached& { return i == static_cast<int> (end - oldest) ? now : cache[(oldest + static_cast<std::uint32_t> (i)) % kMaxSegments]; };
        for (int i = 0; i < count; ++i)
        {
            Cached& slot = slotAt (i);
            const bool isOpen = &slot == &now;
            if (isOpen || ! slot.settled)
            {
                for (int m = 0; m < modeldata::kModels; ++m)
                {
                    std::array<const KeyModel::Hidden*, KeyModel::W> around {};
                    for (int w = 0; w < KeyModel::W; ++w)
                    {
                        const int j = i + w - KeyModel::kReach;
                        if (j >= 0 && j < count) around[static_cast<size_t> (w)] = &slotAt (j).single[static_cast<size_t> (m)];
                    }
                    KeyModel::instance (m).context (around, slot.full[static_cast<size_t> (m)]);
                }
                slot.settled = ! isOpen && i + KeyModel::kReach < static_cast<int> (end - oldest);
            }
            const float w = slot.raw.hops / static_cast<float> (kSegmentHops);
            weight += w;
            for (size_t m = 0; m < mean.size(); ++m)
                for (size_t k = 0; k < mean[m].size(); ++k)
                    mean[m][k] += w * slot.full[m][k];
            for (size_t k = 0; k < slot.semitones.size(); ++k) e.semitones[k] += slot.semitones[k];
        }
        KeyModel::Logits total {};
        for (size_t m = 0; m < mean.size(); ++m)
        {
            for (float& v : mean[m]) v /= weight;
            KeyModel::Logits l;
            KeyModel::instance (static_cast<int> (m)).decide (mean[m], l);
            for (size_t k = 0; k < l.size(); ++k) total[k] += l[k] / static_cast<float> (modeldata::kModels);
        }
        out = conclude (total, e, hopSeconds.load (std::memory_order_relaxed));
        return true;
    }

    KeyResult result() const noexcept
    {
        if (busy.test_and_set (std::memory_order_acquire))
            return lastResult();
        KeyResult r;
        if (compute (r)) remember (r);
        else             r = lastResult();
        busy.clear (std::memory_order_release);
        return r;
    }

    void remember (const KeyResult& r) const noexcept
    {
        const std::uint32_t s = resultStamp.load (std::memory_order_relaxed);
        resultStamp.store (s + 1, std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_release);
        size_t w = 0;
        const auto put = [&] (float v) { shownResult[w++].store (v, std::memory_order_relaxed); };
        for (const auto& c : r.ranking) { put (static_cast<float> (c.key)); put (c.scale == Scale::naturalMinor ? 1.0f : 0.0f); put (c.score); }
        put (r.confidence); put (r.tuningCents); put (r.concertA); put (r.secondsAnalysed);
        for (float c : r.chroma) put (c);
        resultStamp.store (s + 2, std::memory_order_release);
    }
    KeyResult lastResult() const noexcept
    {
        KeyResult r;
        for (int attempt = 0; attempt < 16; ++attempt)
        {
            const std::uint32_t s = resultStamp.load (std::memory_order_acquire);
            if (s == 0) return {};
            if (s & 1u) continue;
            size_t w = 0;
            const auto get = [&] { return shownResult[w++].load (std::memory_order_relaxed); };
            for (auto& c : r.ranking) { c.key = static_cast<int> (get()); c.scale = get() > 0.5f ? Scale::naturalMinor : Scale::major; c.score = get(); }
            r.confidence = get(); r.tuningCents = get(); r.concertA = get(); r.secondsAnalysed = get();
            for (float& c : r.chroma) c = get();
            r.best = r.ranking[0];
            std::atomic_thread_fence (std::memory_order_acquire);
            if (resultStamp.load (std::memory_order_relaxed) == s) return r;
        }
        return {};
    }
};

KeyAnalyzer::KeyAnalyzer() : impl (std::make_unique<Impl>()) { prepare (44100.0); }
KeyAnalyzer::~KeyAnalyzer() = default;

void KeyAnalyzer::prepare (double sampleRate)
{
    impl->frontEnd.prepare (sampleRate);
    impl->hopSeconds.store (impl->frontEnd.hopSeconds(), std::memory_order_relaxed);
    impl->startRange();
}

void KeyAnalyzer::reset() noexcept
{
    impl->frontEnd.reset();
    impl->startRange();
}

void KeyAnalyzer::process (const float* const* in, int numChannels, int numSamples) noexcept
{
    if (in == nullptr || numChannels < 1 || numSamples < 1 || in[0] == nullptr)
        return;
    const float* right = numChannels > 1 && in[1] != nullptr ? in[1] : in[0];
    impl->frontEnd.process (in[0], right, numSamples, [this] (const Frame& f) noexcept { impl->add (f); });
}

KeyResult KeyAnalyzer::result() const noexcept { return impl->result(); }

KeyResult KeyAnalyzer::analyse (const float* const* in, int numChannels, long long numSamples, double sampleRate,
                                const std::function<bool (float)>& progress)
{
    if (in == nullptr || numChannels < 1 || in[0] == nullptr)
        return {};
    KeyAnalyzer a;
    a.prepare (sampleRate);
    const float* right = numChannels > 1 && in[1] != nullptr ? in[1] : in[0];
    constexpr long long chunk = 65536;
    for (long long pos = 0; pos < numSamples; pos += chunk)
    {
        const int n = static_cast<int> (std::min (chunk, numSamples - pos));
        const float* ch[2] = { in[0] + pos, right + pos };
        a.process (ch, 2, n);
        if (progress && ! progress (static_cast<float> (static_cast<double> (pos + n) / static_cast<double> (numSamples))))
            return {};
    }
    return a.result();
}
} // namespace ovt
