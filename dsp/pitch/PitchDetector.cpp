// Real-time pitch detector.
//
// Signal path: input -> FIR decimation to ~24 kHz (~12 kHz for the bass range) -> 2nd-order high-pass -> FIR low-pass (~4 kHz)
//   -> per-hop (1 ms) blocks of lag products  B_h[lag] = sum x[n] x[n-lag]  and block energies
//   -> tapered normalised cross-correlation (NCC) whose window is adapted to each lag, evaluated twice:
//        "centre" view: symmetric around a fixed point `lag` samples back; the reported pitch belongs to exactly this instant
//        "edge" view  : as recent as possible; used to catch onsets early and as look-ahead for the tracker
//   -> band-limited interpolation of the peaks -> cost tracker over the best candidates -> voicing with hysteresis.
//
// Candidate cost is the log of the aperiodic share (1 - NCC): a wrong octave-up candidate leaves all odd harmonics in the
// residual, which is many times the noise floor even if H2 dominates the level; a mild per-octave bias rejects sub-harmonics.
//
// All window sums use whole blocks, so there is no recursive accumulation, no drift, and the result is a deterministic function
// of the recent input. Work is spread over the hop: only the newest block, peak picking and the tracker run on the hop sample.
#include "PitchDetector.h"
#include <cmath>
#include <cstring>
#include <vector>

namespace ovt
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kGroup      = 8;    // lags handled with one window
constexpr int kInterpTaps = 8;
constexpr int kInterpPhases = 17; // offsets -1 .. 1 in 1/8 steps
constexpr int kMidPhase   = 8;
constexpr int kMargin     = 8;    // extra lags each side for interpolation
constexpr int kMaxCand    = 10;
constexpr int kNumVoices  = 5;
constexpr int kLpTaps     = 11;
constexpr int kRefine     = 10;   // lags recomputed around a peak
constexpr int kMaxCycles  = 6;    // the final period is averaged over up to this many cycles ...
constexpr double kMultiSpanSec = 0.008;   // ... as long as they fit into this time
constexpr int kTrail      = 64;   // hops kept for the slope of the pitch track
constexpr float kSlopePeriods = 1.2f;     // periods used for it

// Analysis band and windows
constexpr double kLowpassHz      = 5000.0;
constexpr double kLowpassLowHz   = 2500.0;  // bass range
constexpr double kShortestSec    = 0.006;   // shortest window of the centre view
constexpr double kEdgeMinSec     = 0.0035;  // shortest window of the edge view, absolute ...
constexpr double kEdgeMinPeriods = 0.5;     // ... and relative to the centre lag
constexpr std::array<double, kNumVoices> kCentrePeriods { 0.75, 0.75, 0.85, 0.78, 0.70 };   // reported instant, in periods of the lowest note

// Candidate costs (natural log of the aperiodic share)
constexpr float kLagTilt      = 0.15f;    // cost per octave of lag
constexpr float kCostFloor    = 0.004f;   // aperiodic share below which candidates count as equally good ...
constexpr float kFloorPerMs   = 0.0006f;  // ... and its growth with the lag in ms (jitter hurts long periods more)
constexpr float kMultipleTol  = 0.45f;    // a multiple of a shorter candidate must be better than that by this much ...
constexpr float kNoiseTol     = 8.0f;     // ... plus this times its aperiodic share
constexpr float kMultipleGain = 2.0f;     // how decisive the difference to that threshold is, per hop ...
constexpr float kMultipleCost = 1.5f;     // ... and its upper limit
constexpr float kSwitchCost   = 18.0f;    // tracker: price of a jump, i.e. evidence has to add up over many hops
constexpr float kExpectedCost = 1.5f;     // ... unless the edge view has seen the shorter period for kExpectHops hops already
constexpr int   kExpectHops   = 8;
constexpr float kJumpSlope    = 12.0f;    // tracker: price per octave of movement between two hops

// What is published once the tracker has chosen
constexpr float kJumpTol      = 0.045f;   // a larger relative step between two hops is a jump and has to be confirmed ...
constexpr float kSureQuality  = 0.93f;    // ... by one more hop above this quality,
constexpr int   kSureHops     = 2;
constexpr int   kDoubtHops    = 5;        // ... by this many hops below it. Until then the last pitch is held,
constexpr int   kMaxHold      = 8;        // but if nothing stable follows for so long, voicing ends
constexpr float kQuietStart   = 6.0f;     // dB below the running level from where on more periodicity is asked for ...
constexpr float kQuietSpan    = 25.0f;    // ... rising over so many dB ...
constexpr float kQuietOn      = 0.12f;    // ... by this much to start
constexpr float kQuietOff     = 0.35f;    // ... and to go on

// Start of a voiced segment
constexpr int   kStartHops    = 3;        // consecutive hops with the same period needed to start ...
constexpr float kStartSure    = 0.92f;    // ... one less above this quality
constexpr float kDecayPenalty = 1.5f;     // no start on a decaying formant ...
constexpr float kRingLevel    = 0.15f;    // ... nor where the level is that far (power ratio) below a pulse nearby

inline float clamp01 (float v) noexcept { return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v); }
inline float lerp3 (float a, float b, float c, float t) noexcept   // piecewise linear through t = 0, 0.5, 1
{
    return t < 0.5f ? a + (b - a) * 2.0f * t : b + (c - b) * (2.0f * t - 1.0f);
}

double besselI0 (double x) { double s = 1, t = 1; for (int k = 1; k < 40; ++k) { t *= (x / (2 * k)) * (x / (2 * k)); s += t; } return s; }

// Kaiser-windowed sinc, unit DC gain, cutoff relative to the sample rate.
std::vector<float> designLowpass (int taps, double cutoff, double beta)
{
    std::vector<double> h (static_cast<size_t> (taps));
    const double mid = 0.5 * (taps - 1);
    double sum = 0;
    for (int i = 0; i < taps; ++i)
    {
        const double t = i - mid, r = t / (mid + 0.5);
        const double s = std::abs (t) < 1e-9 ? 2 * cutoff : std::sin (2 * kPi * cutoff * t) / (kPi * t);
        h[static_cast<size_t> (i)] = s * besselI0 (beta * std::sqrt (std::max (0.0, 1 - r * r))) / besselI0 (beta);
        sum += h[static_cast<size_t> (i)];
    }
    std::vector<float> f;
    for (double v : h) f.push_back (static_cast<float> (v / sum));
    return f;
}

// History that is always readable as p[k] = value k steps ago, contiguous.
struct BackHistory
{
    std::vector<float> buf; int size = 0, pos = 0;
    void prepare (int n) { size = n; buf.assign (static_cast<size_t> (2 * n), 0.0f); pos = 0; }
    void clear() noexcept { std::fill (buf.begin(), buf.end(), 0.0f); pos = 0; }
    void push (float v) noexcept
    {
        pos = pos == 0 ? size - 1 : pos - 1;
        buf[static_cast<size_t> (pos)] = v;
        buf[static_cast<size_t> (pos + size)] = v;
    }
    const float* data() const noexcept { return buf.data() + pos; }
};

// Window of one view for one group of lags: weights[first .. first+count) apply to the blocks `j` hops ago.
struct GroupWindow { int first = 0, count = 0, offset = 0; };

struct View
{
    std::vector<GroupWindow> win;
    std::vector<float> weights;
};

struct Layout                    // everything that depends on the voice type
{
    int decim = 2, hop = 24;     // hop in decimated samples
    int lagLo = 0, numLags = 0;  // lag of index 0, number of lags (multiple of kGroup)
    int searchLo = 0, searchHi = 0;
    int numBlocks = 0;           // block history needed
    int centre = 0;              // decimated samples between newest sample and the reported instant
    int lagInput = 0;            // the same at the input rate, incl. filter delays
    double rate = 24000;
    std::vector<float> fir;      // decimation filter
    std::vector<float> lp;
    float hpB0 = 1, hpB1 = -2, hpB2 = 1, hpA1 = 0, hpA2 = 0;
    View centreView, edgeView, spanView;
};

struct Candidate { float lag = 0, ncc = 0, balance = 1, decay = 0, aper = 0, cost = 0, total = 0; int group = 0; };
} // namespace

struct PitchDetector::Impl
{
    double fs = 48000;
    std::array<Layout, kNumVoices> layouts;
    const Layout* lay = nullptr;
    int voice = 1;
    float tracking = 0.5f;
    std::array<std::array<float, kInterpTaps>, kInterpPhases> interp {};

    // streaming state
    std::vector<float> inBuf; int inPos = 0, inSize = 0, decimCount = 0;
    float hp1 = 0, hp2 = 0;
    BackHistory raw, sig, sq;                 // decimated, filtered, moving block energy of `sig`
    BackHistory slope, slopeAge;              // moving block energy of its first difference, and the same weighted with the age in the block
    std::vector<float> blocks;                // ring [numBlocks][numLags]
    int blockPos = 0, hopFill = 0, groupsDone = 0;
    std::array<std::vector<float>, 2> num, den, ncc;   // [0] centre, [1] edge
    std::array<std::vector<float>, 2> den0;            // per group
    std::vector<float> levelRing, hfRing;     // per hop: LF energy, HF energy (mean squares)
    int ringPos = 0;

    // tracker state
    std::array<Candidate, kMaxCand> prev {}; int numPrev = 0;
    enum class State { unvoiced, onset, tracking } state = State::unvoiced;
    int edgeHits = 0, centreHits = 0;  int misses = 0, onsetAge = 0; float edgeLag = 0, lastCentreLag = 0, heldLag = 100, pendingLag = 0; int pendingHits = 0, holdAge = 0;
    float refLevel = 0;
    struct TrailPoint { float time = 0, pitch = 0; };       // time in decimated samples before now, pitch in octaves
    std::array<TrailPoint, kTrail> trail {}; int trailLen = 0;
    PitchEstimate est, earlyEst;
    float earlySmooth = 0;
    bool  earlyHave = false;
    int   earlyLag = 0, earlyHold = 0;

    void prepare (double sampleRate);
    void buildLayout (Layout&, VoiceType) const;
    enum class Kind { centre, edge, span };
    void buildView (View&, const Layout&, Kind) const;
    void clearSignal() noexcept;
    bool push (float) noexcept;
    void decimated (float) noexcept;
    void processGroups (int from, int to, int samplesToHopEnd) noexcept;
    void finishHop() noexcept;
    int  findCandidates (int view, std::array<Candidate, kMaxCand>&) const noexcept;
    struct Levels { float now, before; };
    Levels correlate (const View&, int group, int first, float* c) const noexcept;
    float interpolated (const float* c, int phase) const noexcept;
    void refine (int view, int index, Candidate&) const noexcept;
    int  measurePeak (int view, int index, Candidate&) const noexcept;
    float measuredAge (const Candidate&) const noexcept;
    float finalLag (const Candidate&) noexcept;
    void track (std::array<Candidate, kMaxCand>&, int n) noexcept;
    float hfShare (int centreHop, int radius) const noexcept;
    float meanLevel (int centreHop, int radius) const noexcept;
    float peakLevel (int fromHop, int toHop) const noexcept;
};

//======================================================================================================================
void PitchDetector::Impl::buildView (View& v, const Layout& l, Kind kind) const
{
    const int groups = l.numLags / kGroup;
    v.win.assign (static_cast<size_t> (groups), {});
    v.weights.clear();
    for (int g = 0; g < groups; ++g)
    {
        const double lag = l.lagLo + g * kGroup + 0.5 * (kGroup - 1);
        double width, mid, ramp;                                  // window over n; the pair (n, n-lag) is centred lag/2 earlier
        if (kind == Kind::edge)
        {
            width = std::max<double> ({ lag, kEdgeMinSec * l.rate, kEdgeMinPeriods * l.centre });
            ramp  = 0.0008 * l.rate;
            mid   = 0.5 * width;
        }
        else if (kind == Kind::span)                              // everything that lies symmetric around the centre
        {
            width = std::max (lag, 2.0 * l.centre - lag);
            ramp  = 0.3 * width;
            mid   = 0.5 * width;
        }
        else
        {
            // Lags longer than `centre` cannot be centred there without waiting for more input: they use the newest
            // data and the remaining time offset is removed by extrapolation (see finalLag).
            const double shortest = std::max (kShortestSec * l.rate, 0.5 * l.centre);
            width = std::max (lag, std::min (std::max (2.0 * lag, shortest), 2.0 * l.centre - lag));
            ramp  = std::min (0.5 * width, std::max (width - lag, 0.0008 * l.rate));
            mid   = std::max (l.centre - 0.5 * lag, 0.5 * width);
        }
        GroupWindow w; w.offset = static_cast<int> (v.weights.size());
        double sum = 0; bool started = false;
        for (int j = 0; j < l.numBlocks; ++j)
        {
            double acc = 0;                                       // window averaged over the block
            for (int i = 0; i < l.hop; ++i)
            {
                const double d = 0.5 * width + 0.5 - std::abs (j * l.hop + i + 0.5 - mid);
                acc += d <= 0 ? 0 : (d >= ramp ? 1 : 0.5 - 0.5 * std::cos (kPi * d / ramp));
            }
            acc /= l.hop;
            if (acc > 1e-6) { if (! started) { w.first = j; started = true; } v.weights.push_back (static_cast<float> (acc)); ++w.count; sum += acc; }
            else if (started) break;
        }
        for (int j = 0; j < w.count; ++j) v.weights[static_cast<size_t> (w.offset + j)] /= static_cast<float> (sum * l.hop);
        v.win[static_cast<size_t> (g)] = w;
    }
}

void PitchDetector::Impl::buildLayout (Layout& l, VoiceType v) const
{
    const auto range = rangeFor (v);
    const int baseDecim = std::max (1, static_cast<int> (std::lround (fs / 24000.0)));
    const bool low = v == VoiceType::bassInstrument;
    l.decim = low ? 2 * baseDecim : baseDecim;
    const int baseHop = 2 * std::max (2, static_cast<int> (std::lround (fs / baseDecim * 0.0005)));
    l.hop  = low ? baseHop / 2 : baseHop;
    l.rate = fs / l.decim;

    const double lagMin = l.rate / (range.maxHz * 1.03), lagMax = l.rate / (range.minHz * 0.97);
    l.searchLo = std::max (3, static_cast<int> (std::floor (lagMin)));
    l.searchHi = static_cast<int> (std::ceil (lagMax));
    l.lagLo    = std::max (0, l.searchLo - kMargin);
    l.numLags  = (l.searchHi + kMargin - l.lagLo + 1 + kGroup - 1) / kGroup * kGroup;
    l.centre   = static_cast<int> (std::ceil (kCentrePeriods[static_cast<size_t> (v)] * l.rate / range.minHz));
    l.numBlocks = std::max (2 * l.centre, l.searchHi + kMargin + kGroup) / l.hop + 3;

    l.fir = l.decim > 1 ? designLowpass (8 * l.decim + 1, 0.40 / l.decim, 5.0) : std::vector<float> { 1.0f };
    l.lp  = designLowpass (kLpTaps, std::min (0.45, (low ? kLowpassLowHz : kLowpassHz) / l.rate), 3.0);

    const double w = std::tan (kPi * 0.6 * range.minHz / l.rate), k = 1.0 / (1.0 + std::sqrt (2.0) * w + w * w);
    l.hpB0 = static_cast<float> (k); l.hpB1 = -2 * l.hpB0; l.hpB2 = l.hpB0;
    l.hpA1 = static_cast<float> (2 * (w * w - 1) * k); l.hpA2 = static_cast<float> ((1 - std::sqrt (2.0) * w + w * w) * k);

    buildView (l.centreView, l, Kind::centre);
    buildView (l.edgeView, l, Kind::edge);
    buildView (l.spanView, l, Kind::span);
    l.lagInput = l.centre * l.decim + (static_cast<int> (l.fir.size()) - 1) / 2 + (kLpTaps - 1) / 2 * l.decim;
}

void PitchDetector::Impl::prepare (double sampleRate)
{
    fs = sampleRate > 1000.0 && sampleRate < 1.0e6 ? sampleRate : 48000.0;
    size_t maxLags = 0, maxBlocks = 0, maxFir = 0; int maxHist = 0;
    for (int v = 0; v < kNumVoices; ++v)
    {
        auto& l = layouts[static_cast<size_t> (v)];
        buildLayout (l, static_cast<VoiceType> (v));
        maxLags   = std::max (maxLags, static_cast<size_t> (l.numLags));
        maxBlocks = std::max (maxBlocks, static_cast<size_t> (l.numBlocks));
        maxFir    = std::max (maxFir, l.fir.size());
        maxHist   = std::max (maxHist, l.lagLo + l.numLags + (l.numBlocks + 1) * l.hop);
    }
    for (int p = 0; p < kInterpPhases; ++p)
    {
        const double off = (p - (kInterpPhases - 1) / 2) / 8.0;
        // Lagrange kernel: the peaks can be very flat, so exactness at low frequencies matters more than bandwidth.
        const int first = off > 0 ? 1 - kInterpTaps / 2 : -kInterpTaps / 2;
        for (int i = 0; i < kInterpTaps; ++i)
        {
            double h = 1;
            for (int q = 0; q < kInterpTaps; ++q) if (q != i) h *= (off - first - q) / (i - q);
            interp[static_cast<size_t> (p)][static_cast<size_t> (i)] = static_cast<float> (h);
        }
    }
    inBuf.assign (2 * maxFir, 0.0f);
    raw.prepare (64); sig.prepare (maxHist); sq.prepare (maxHist); slope.prepare (maxHist); slopeAge.prepare (maxHist);
    blocks.assign (maxBlocks * maxLags, 0.0f);
    for (size_t i = 0; i < 2; ++i)
    {
        num[i].assign (maxLags, 0.0f); den[i].assign (maxLags, 0.0f); ncc[i].assign (maxLags, 0.0f);
        den0[i].assign (maxLags / kGroup, 0.0f);
    }
    levelRing.assign (maxBlocks, 0.0f); hfRing.assign (maxBlocks, 0.0f);
    lay = &layouts[static_cast<size_t> (voice)];
    clearSignal();
}

void PitchDetector::Impl::clearSignal() noexcept
{
    std::fill (inBuf.begin(), inBuf.end(), 0.0f);
    raw.clear(); sig.clear(); sq.clear(); slope.clear(); slopeAge.clear();
    std::fill (blocks.begin(), blocks.end(), 0.0f);
    for (size_t i = 0; i < 2; ++i)
    {
        std::fill (num[i].begin(), num[i].end(), 0.0f); std::fill (den[i].begin(), den[i].end(), 0.0f);
        std::fill (ncc[i].begin(), ncc[i].end(), 0.0f); std::fill (den0[i].begin(), den0[i].end(), 0.0f);
    }
    std::fill (levelRing.begin(), levelRing.end(), 0.0f); std::fill (hfRing.begin(), hfRing.end(), 0.0f);
    inPos = 0; decimCount = 0; hp1 = hp2 = 0; blockPos = 0; hopFill = 0; groupsDone = 0; ringPos = 0;
    numPrev = 0; state = State::unvoiced; edgeHits = centreHits = misses = onsetAge = 0; edgeLag = lastCentreLag = 0; heldLag = 100; pendingLag = 0; pendingHits = holdAge = 0; refLevel = 0; trailLen = 0;
    est = earlyEst = {}; earlySmooth = 0; earlyHave = false; earlyLag = 0; earlyHold = 0;
}

//======================================================================================================================
bool PitchDetector::Impl::push (float x) noexcept
{
    if (! (x > -16.0f && x < 16.0f)) x = x >= 16.0f ? 16.0f : (x <= -16.0f ? -16.0f : 0.0f);   // NaN -> 0
    const auto& l = *lay;
    const int taps = static_cast<int> (l.fir.size());
    inPos = inPos == 0 ? taps - 1 : inPos - 1;
    inBuf[static_cast<size_t> (inPos)] = x;
    inBuf[static_cast<size_t> (inPos + taps)] = x;
    if (++decimCount < l.decim) return false;
    decimCount = 0;

    const float* p = inBuf.data() + inPos;
    const float* h = l.fir.data();
    float acc = 0;
    for (int i = 0, k = taps - 1; i < k; ++i, --k) acc += h[i] * (p[i] + p[k]);
    acc += h[taps / 2] * p[taps / 2];
    decimated (acc);

    if (hopFill < l.hop) return false;
    finishHop();
    return true;
}

void PitchDetector::Impl::decimated (float x) noexcept
{
    const auto& l = *lay;
    // high-pass (transposed form II) with explicit flush of tiny values
    float y = l.hpB0 * x + hp1;
    hp1 = l.hpB1 * x - l.hpA1 * y + hp2;
    hp2 = l.hpB2 * x - l.hpA2 * y;
    if (std::abs (hp1) < 1.0e-12f) hp1 = 0;
    if (std::abs (hp2) < 1.0e-12f) hp2 = 0;
    if (std::abs (y)   < 1.0e-9f)  y = 0;
    raw.push (y);
    const float* r = raw.data();
    float s = l.lp[kLpTaps / 2] * r[kLpTaps / 2];
    for (int i = 0; i < kLpTaps / 2; ++i) s += l.lp[static_cast<size_t> (i)] * (r[i] + r[kLpTaps - 1 - i]);
    if (std::abs (s) < 1.0e-9f) s = 0;
    const float hf = r[kLpTaps / 2] - s;
    sig.push (s);

    const float* q = sig.data();
    float e = 0;
    for (int i = 0; i < l.hop; ++i) e += q[i] * q[i];
    sq.push (e);
    float se = 0, sa = 0;
    for (int i = 0; i < l.hop; ++i) { const float d = q[i] - q[i + 1]; se += d * d; sa += d * d * static_cast<float> (i); }
    slope.push (se); slopeAge.push (sa);

    // newest block
    float* b = blocks.data() + static_cast<size_t> (blockPos * l.numLags);
    if (hopFill == 0) { std::fill (b, b + l.numLags, 0.0f); hfRing[static_cast<size_t> (ringPos)] = 0; }
    const float* q0 = q + l.lagLo;
    if (s != 0.0f)
        for (int i = 0; i < l.numLags; i += kGroup)
            for (int k = 0; k < kGroup; ++k) b[i + k] += s * q0[i + k];
    hfRing[static_cast<size_t> (ringPos)] += hf * hf;
    ++hopFill;

    const int groups = l.numLags / kGroup;
    const int to = groups * hopFill / l.hop;
    processGroups (groupsDone, to, l.hop - hopFill);
    groupsDone = to;
}

// Weighted sums over all blocks but the newest one (which is still filling).
void PitchDetector::Impl::processGroups (int from, int to, int samplesToHopEnd) noexcept
{
    const auto& l = *lay;
    const float* e = sq.data();
    for (size_t v = 0; v < 2; ++v)
    {
        const View& view = v == 0 ? l.centreView : l.edgeView;
        for (int g = from; g < to; ++g)
        {
            const auto& w = view.win[static_cast<size_t> (g)];
            const float* wt = view.weights.data() + w.offset;
            float n[kGroup] = {}, d[kGroup] = {}, d0 = 0;
            const int base = g * kGroup, lag = l.lagLo + base;
            for (int j = std::max (0, 1 - w.first); j < w.count; ++j)
            {
                const int block = w.first + j;
                int idx = blockPos - block; if (idx < 0) idx += l.numBlocks;
                const float* b = blocks.data() + static_cast<size_t> (idx * l.numLags + base);
                const int at = block * l.hop - samplesToHopEnd;
                const float* en = e + at + lag;
                const float a = wt[j];
                for (int k = 0; k < kGroup; ++k) n[k] += a * b[k];
                for (int k = 0; k < kGroup; ++k) d[k] += a * en[k];
                d0 += a * e[at];
            }
            std::memcpy (num[v].data() + base, n, sizeof n);
            std::memcpy (den[v].data() + base, d, sizeof d);
            den0[v][static_cast<size_t> (g)] = d0;
        }
    }
}

float PitchDetector::Impl::hfShare (int centreHop, int radius) const noexcept
{
    float hf = 0, lf = 0;
    for (int j = std::max (0, centreHop - radius); j <= centreHop + radius; ++j)
    {
        int i = ringPos - j; if (i < 0) i += lay->numBlocks;
        hf += hfRing[static_cast<size_t> (i)]; lf += levelRing[static_cast<size_t> (i)];
    }
    return hf / (hf + lf + 1.0e-12f);
}

float PitchDetector::Impl::meanLevel (int centreHop, int radius) const noexcept
{
    float lf = 0; int n = 0;
    for (int j = std::max (0, centreHop - radius); j <= centreHop + radius; ++j, ++n)
    {
        int i = ringPos - j; if (i < 0) i += lay->numBlocks;
        lf += levelRing[static_cast<size_t> (i)];
    }
    return lf / static_cast<float> (n * lay->hop);
}

// Highest level of any 5-hop stretch between two ages.
float PitchDetector::Impl::peakLevel (int fromHop, int toHop) const noexcept
{
    const int last = std::min (toHop, lay->numBlocks - 1);
    const auto at = [&] (int j) noexcept { int i = ringPos - j; if (i < 0) i += lay->numBlocks; return levelRing[static_cast<size_t> (i)]; };
    float sum = 0, best = 0;
    for (int j = fromHop; j <= last; ++j)
    {
        sum += at (j);
        if (j - fromHop >= 5) sum -= at (j - 5);
        best = std::max (best, sum);
    }
    return best / static_cast<float> (5 * lay->hop);
}

// Correlation for kRefine lags around one peak with a single common window. Returns the mean level at both ends of the lag.
PitchDetector::Impl::Levels PitchDetector::Impl::correlate (const View& view, int group, int first, float* c) const noexcept
{
    const auto& l = *lay;
    const auto& w = view.win[static_cast<size_t> (group)];
    const float* wt = view.weights.data() + w.offset;
    const float* e = sq.data();
    float n[kRefine] = {}, d[kRefine] = {}, d0 = 0;
    for (int j = 0; j < w.count; ++j)
    {
        const int block = w.first + j, at = block * l.hop;
        int idx = blockPos - block; if (idx < 0) idx += l.numBlocks;
        const float* b = blocks.data() + static_cast<size_t> (idx * l.numLags + first);
        const float* en = e + at + l.lagLo + first;
        const float a = wt[j];
        for (int q = 0; q < kRefine; ++q) { n[q] += a * b[q]; d[q] += a * en[q]; }
        d0 += a * e[at];
    }
    for (int q = 0; q < kRefine; ++q) c[q] = n[q] / std::sqrt (d0 * d[q] + 1.0e-20f);
    return { d0, d[kInterpTaps / 2] };
}

inline float PitchDetector::Impl::interpolated (const float* c, int phase) const noexcept
{
    const float* h = interp[static_cast<size_t> (phase)].data();
    const float* s = c + (phase > kMidPhase ? 1 : 0);
    float a = 0; for (int q = 0; q < kInterpTaps; ++q) a += h[q] * s[q];
    return a;
}

// Exact position and height of the peak around lag index `index`. Returns the interpolation phase next to the peak.
int PitchDetector::Impl::measurePeak (int view, int index, Candidate& k) const noexcept
{
    const auto& l = *lay;
    index = std::max (kInterpTaps / 2, std::min (l.numLags - kRefine, index));
    k.group = index / kGroup;
    float c[kRefine], v[kInterpPhases]; int best = 1;             // 1/8 grid, then a parabola through the best three points
    const Levels lv = correlate (view == 0 ? l.centreView : l.edgeView, k.group, index - kInterpTaps / 2, c);
    for (int p = 0; p < kInterpPhases; ++p) v[p] = interpolated (c, p);
    for (int p = 2; p < kInterpPhases - 1; ++p) if (v[p] > v[best]) best = p;
    const float a = v[best - 1], b = v[best], g = v[best + 1], curv = a - 2 * b + g;
    const float off = curv < -1.0e-9f ? std::min (1.0f, std::max (-1.0f, 0.5f * (a - g) / curv)) : 0.0f;
    k.lag = static_cast<float> (index + l.lagLo) + (static_cast<float> (best - kMidPhase) + off) * 0.125f;
    k.ncc = std::min (1.0f, b - 0.25f * (a - g) * off);
    k.balance = 2 * std::sqrt (lv.now * lv.before) / (lv.now + lv.before + 1.0e-20f);
    k.decay = lv.now < lv.before ? 1.0f - k.balance : 0.0f;       // attacks grow, only ringing dies away
    return best;
}

// Peak plus its cost for the tracker.
void PitchDetector::Impl::refine (int view, int index, Candidate& k) const noexcept
{
    const auto& l = *lay;
    const int phase = measurePeak (view, index, k);
    float aper = 1.0f - k.ncc * k.balance;                        // edge view: a decaying formant between two pulses is no period
    if (view == 0)
    {
        // The choice between candidates uses the same long span for all of them, so that no candidate can win by looking
        // only at the ringing between two glottal pulses, and noise is averaged longer.
        float c[kRefine];
        const int first = std::max (kInterpTaps / 2, std::min (l.numLags - kRefine, index));   // same clamp as measurePeak
        correlate (l.spanView, k.group, first - kInterpTaps / 2, c);
        aper = 1.0f - std::min (1.0f, std::max (interpolated (c, phase), std::max (interpolated (c, phase - 1), interpolated (c, phase + 1))));
    }
    k.aper = std::max (0.0f, aper);
    k.cost = std::log (k.aper + kCostFloor + kFloorPerMs * k.lag * static_cast<float> (1000.0 / l.rate)) + kLagTilt * std::log2 (k.lag);
}

int PitchDetector::Impl::findCandidates (int view, std::array<Candidate, kMaxCand>& out) const noexcept
{
    const auto& l = *lay;
    const float* c = ncc[static_cast<size_t> (view)].data();
    const int lo = l.searchLo - l.lagLo, hi = l.searchHi - l.lagLo;
    std::array<int, kMaxCand> at {}; std::array<float, kMaxCand> rough {}; int n = 0;
    for (int i = lo; i <= hi; ++i)
    {
        if (! (c[i] > 0.25f && c[i] >= c[i - 1] && c[i] > c[i + 1])) continue;
        const float curv = c[i - 1] - 2 * c[i] + c[i + 1], peak = c[i] - 0.125f * (c[i - 1] - c[i + 1]) * (c[i - 1] - c[i + 1]) / std::min (-1.0e-9f, curv);
        const float r = std::log (0.02f + std::max (0.0f, 1.0f - peak)) + 0.3f * std::log2 (static_cast<float> (i + l.lagLo));
        int slot = n;
        if (n < kMaxCand) ++n;
        else
        {
            slot = 0; for (int q = 1; q < n; ++q) if (rough[static_cast<size_t> (q)] > rough[static_cast<size_t> (slot)]) slot = q;
            if (r >= rough[static_cast<size_t> (slot)]) continue;
        }
        at[static_cast<size_t> (slot)] = i; rough[static_cast<size_t> (slot)] = r;
    }
    for (int i = 0; i < n; ++i) refine (view, at[static_cast<size_t> (i)], out[static_cast<size_t> (i)]);
    std::sort (out.begin(), out.begin() + n, [] (const Candidate& a, const Candidate& b) { return a.lag < b.lag; });

    // Every multiple of the period fits as well as the period itself; noise must not decide between them.
    for (int j = 1; j < n; ++j)
        for (int i = 0; i < j; ++i)
        {
            auto& longer = out[static_cast<size_t> (j)]; const auto& shorter = out[static_cast<size_t> (i)];
            const float ratio = longer.lag / shorter.lag, whole = std::floor (ratio + 0.5f);
            if (whole >= 2.0f && std::abs (ratio - whole) < 0.03f * whole)
            {
                const float margin = kMultipleGain * (longer.cost - shorter.cost + kMultipleTol + kNoiseTol * std::min (0.2f, longer.aper));
                if (margin > -kMultipleCost) longer.cost = std::max (longer.cost, shorter.cost + std::min (kMultipleCost, margin));
            }
        }
    return n;
}

// Age of the instant a centre-view measurement belongs to. The energy inside the window is not symmetric (few glottal
// pulses), and long lags are measured closer to the newest input.
float PitchDetector::Impl::measuredAge (const Candidate& k) const noexcept
{
    const auto& l = *lay;
    const auto& w = l.centreView.win[static_cast<size_t> (k.group)];
    const float* wt = l.centreView.weights.data() + w.offset;
    const float* e = slope.data();                                // steep parts carry the timing, hence the energy of the difference
    const float* ea = slopeAge.data();
    const int lag = static_cast<int> (k.lag + 0.5f);
    float m = 0, s = 1.0e-20f;
    for (int j = 0; j < w.count; ++j)
    {
        const int at = (w.first + j) * l.hop;
        const float a = wt[j] * (e[at] + e[at + lag]);
        m += a * static_cast<float> (at) + wt[j] * (ea[at] + ea[at + lag]); s += a;
    }
    return m / s + 0.5f * k.lag;
}

// Final period: averages over several cycles where the lag range allows it, then moves the result to the nominal instant
// along the slope of the recent track.
float PitchDetector::Impl::finalLag (const Candidate& k) noexcept
{
    const auto& l = *lay;
    float weight = 1.0f / (0.002f + 1.0f - k.ncc), lagSum = weight * k.lag, ageSum = weight * measuredAge (k), total = weight, period = k.lag;
    const float reachable = std::min (static_cast<float> (l.searchHi - 1), static_cast<float> (kMultiSpanSec * l.rate));
    for (int m = 2; m <= kMaxCycles && static_cast<float> (m) * period <= reachable; ++m)
    {
        const float mf = static_cast<float> (m);
        Candidate q; measurePeak (0, static_cast<int> (mf * period + 0.5f) - l.lagLo, q);
        if (q.ncc < k.ncc - 0.15f || std::abs (q.lag - mf * period) > 0.9f) break;       // no longer the same steady tone
        weight = mf * mf / (0.002f + 1.0f - q.ncc);
        lagSum += weight * q.lag / mf; ageSum += weight * measuredAge (q); total += weight;
        period = lagSum / total;
    }
    const float when = ageSum / total, pitch = -std::log2 (period);

    for (int i = 0; i < trailLen; ++i) trail[static_cast<size_t> (i)].time += static_cast<float> (l.hop);
    if (trailLen > 0 && std::abs (pitch - trail[0].pitch) > 0.04f) trailLen = 0;
    trailLen = std::min (trailLen + 1, kTrail);
    for (int i = trailLen - 1; i > 0; --i) trail[static_cast<size_t> (i)] = trail[static_cast<size_t> (i - 1)];
    trail[0] = { when, pitch };
    // Slope over the last few periods. With few pulses per window consecutive hops often measure the same instant, hence the
    // minimum spread in the denominator.
    const float reach = when + std::max (0.006f * static_cast<float> (l.rate), kSlopePeriods * k.lag);
    float mt = 0, mp = 0, tt = 0, tp = 0; int n = 0;
    while (n < trailLen && trail[static_cast<size_t> (n)].time <= reach) { mt += trail[static_cast<size_t> (n)].time; mp += trail[static_cast<size_t> (n)].pitch; ++n; }
    if (n < 4) return period;
    mt /= static_cast<float> (n); mp /= static_cast<float> (n);
    for (int i = 0; i < n; ++i)
    {
        const float dt = trail[static_cast<size_t> (i)].time - mt;
        tt += dt * dt; tp += dt * (trail[static_cast<size_t> (i)].pitch - mp);
    }
    const float limit = 8.0f / static_cast<float> (l.rate);       // octaves per sample
    const float drift = std::max (-limit, std::min (limit, -tp / (tt + static_cast<float> (n * l.hop * l.hop))));   // forward in time
    return std::exp2 (-(pitch + drift * (when - static_cast<float> (l.centre))));
}

void PitchDetector::Impl::track (std::array<Candidate, kMaxCand>& c, int n) noexcept
{
    float bestPrev = 0, bestLag = 0;
    for (int i = 0; i < numPrev; ++i)
        if (const auto& q = prev[static_cast<size_t> (i)]; i == 0 || q.total < bestPrev) { bestPrev = q.total; bestLag = q.lag; }
    for (int j = 0; j < n; ++j)
    {
        auto& k = c[static_cast<size_t> (j)];
        // An octave up leaves the old period intact, so only the edge view can tell early that it is outdated.
        const bool expected = k.lag < 0.7f * bestLag && edgeHits >= kExpectHops && std::abs (k.lag / edgeLag - 1.0f) < 0.03f;
        const float jumpCost = expected ? kExpectedCost : kSwitchCost;
        float t = numPrev > 0 ? jumpCost : 0.0f;
        for (int i = 0; i < numPrev; ++i)
        {
            const auto& q = prev[static_cast<size_t> (i)];
            const float jump = std::abs (std::log2 (k.lag / q.lag));
            t = std::min (t, q.total - bestPrev + std::min (jumpCost, kJumpSlope * jump));
        }
        k.total = k.cost + t;
    }
    prev = c; numPrev = n;
}

void PitchDetector::Impl::finishHop() noexcept
{
    const auto& l = *lay;
    const int groups = l.numLags / kGroup;
    const float* e = sq.data();
    const float* b = blocks.data() + static_cast<size_t> (blockPos * l.numLags);
    levelRing[static_cast<size_t> (ringPos)] = e[0];

    for (size_t v = 0; v < 2; ++v)
    {
        const View& view = v == 0 ? l.centreView : l.edgeView;
        for (int g = 0; g < groups; ++g)
        {
            const auto& w = view.win[static_cast<size_t> (g)];
            const int base = g * kGroup;
            float* n = num[v].data() + base; float* d = den[v].data() + base; float* o = ncc[v].data() + base;
            float d0 = den0[v][static_cast<size_t> (g)];
            if (w.first == 0 && w.count > 0)
            {
                const float a = view.weights[static_cast<size_t> (w.offset)];
                const float* en = e + l.lagLo + base;
                for (int k = 0; k < kGroup; ++k) n[k] += a * b[base + k];
                for (int k = 0; k < kGroup; ++k) d[k] += a * en[k];
                d0 += a * e[0];
                den0[v][static_cast<size_t> (g)] = d0;
            }
            for (int k = 0; k < kGroup; ++k) o[k] = n[k] / std::sqrt (d0 * d[k] + 1.0e-20f);
        }
    }

    std::array<Candidate, kMaxCand> cand {};
    const int centreHop = l.centre / l.hop;
    const float onThr  = lerp3 (0.93f, 0.80f, 0.68f, tracking);
    const float offThr = lerp3 (0.86f, 0.64f, 0.42f, tracking);
    const float gateDb = lerp3 (-34.0f, -44.0f, -54.0f, tracking), floorDb = lerp3 (-60.0f, -70.0f, -78.0f, tracking);
    const float gate = std::max (refLevel * std::pow (10.0f, gateDb * 0.1f), std::pow (10.0f, floorDb * 0.1f));
    const auto hfPenalty = [] (float share) noexcept { return 0.35f * clamp01 ((share - 0.35f) / 0.35f); };
    const auto publish = [&] (float lag, float quality) noexcept
    {
        est.voiced = true; est.hz = static_cast<float> (l.rate) / lag; est.confidence = clamp01 ((quality - 0.4f) / 0.58f);
    };

    // Room noise, breath and reverb tails: the quieter against the running level, the more periodic it has to be.
    const auto quietness = [&] (float level) noexcept
    {
        if (refLevel <= 0.0f) return 0.0f;
        return clamp01 ((-10.0f * std::log10 (level / refLevel + 1.0e-9f) - kQuietStart) / kQuietSpan);
    };

    // Edge view: is a voiced segment starting right now?
    float edgeQuality = 0, newEdgeLag = 0;
    {
        std::array<Candidate, kMaxCand> ec {};
        const int n = findCandidates (1, ec);
        int best = -1;
        for (int i = 0; i < n; ++i) if (best < 0 || ec[static_cast<size_t> (i)].cost < ec[static_cast<size_t> (best)].cost) best = i;
        if (best >= 0)
        {
            const auto& k = ec[static_cast<size_t> (best)];
            newEdgeLag = k.lag;
            const float lv = den0[1][static_cast<size_t> (k.group)];
            if (lv > gate && lv > kRingLevel * peakLevel (0, l.searchHi / l.hop)) edgeQuality = k.ncc - kDecayPenalty * k.decay - hfPenalty (hfShare (1, 1)) - kQuietOn * quietness (lv);
        }
        const bool same = edgeLag > 0 && newEdgeLag > 0 && std::abs (newEdgeLag / edgeLag - 1.0f) < 0.06f;
        if (edgeQuality >= onThr) edgeHits = same ? edgeHits + 1 : 1; else edgeHits = 0;
        edgeLag = newEdgeLag;
    }

    // Centre view: the pitch at the reported instant. Before a segment is established its history is just the edge estimate.
    if (state != State::tracking)
    {
        numPrev = state == State::onset ? 1 : 0;
        prev[0] = {}; prev[0].lag = edgeLag > 0 ? edgeLag : 1.0f;
    }
    const int n = findCandidates (0, cand);
    track (cand, n);
    float centreQuality = 0, centreLag = 0, quiet = 0; Candidate chosen;
    const auto quality = [&] (const Candidate& k) noexcept
    {
        return den0[0][static_cast<size_t> (k.group)] > gate ? k.ncc - hfPenalty (hfShare (centreHop, 2)) : 0.0f;
    };
    {
        int best = -1;
        for (int i = 0; i < n; ++i) if (best < 0 || cand[static_cast<size_t> (i)].total < cand[static_cast<size_t> (best)].total) best = i;
        if (best >= 0)
        {
            chosen = cand[static_cast<size_t> (best)];
            if (state == State::tracking && quality (chosen) < offThr)                       // lost: restart from what is there now
            {
                int local = 0; for (int i = 1; i < n; ++i) if (cand[static_cast<size_t> (i)].cost < cand[static_cast<size_t> (local)].cost) local = i;
                if (local != best && quality (cand[static_cast<size_t> (local)]) >= onThr)
                {
                    chosen = cand[static_cast<size_t> (local)];
                    for (int i = 0; i < n; ++i) prev[static_cast<size_t> (i)].total = prev[static_cast<size_t> (i)].cost;
                }
            }
            centreLag = chosen.lag;
            centreQuality = quality (chosen);
            quiet = quietness (den0[0][static_cast<size_t> (chosen.group)]);
        }
        const bool same = lastCentreLag > 0 && centreLag > 0 && std::abs (centreLag / lastCentreLag - 1.0f) < 0.06f;
        const int reach = l.searchHi / l.hop / 2;
        const bool mayStart = centreQuality - kDecayPenalty * chosen.decay - kQuietOn * quiet >= onThr
                              && den0[0][static_cast<size_t> (chosen.group)] > kRingLevel * peakLevel (std::max (0, centreHop - reach), centreHop + reach);
        centreHits = ! mayStart ? 0 : (same ? centreHits + 1 : 1);
        lastCentreLag = centreLag;
    }

    const bool edgeOn = edgeHits >= (edgeQuality >= kStartSure ? kStartHops - 1 : kStartHops);
    if (state == State::tracking)
    {
        misses = centreQuality < offThr + kQuietOff * quiet ? misses + 1 : 0;
        if (misses == 0)
        {
            if (std::abs (chosen.lag / heldLag - 1.0f) <= kJumpTol) pendingHits = holdAge = 0;
            else
            {
                const bool same = pendingHits > 0 && std::abs (chosen.lag / pendingLag - 1.0f) <= kJumpTol;
                pendingHits = same ? pendingHits + 1 : 1;
                pendingLag = chosen.lag; ++holdAge;
                const bool ahead = edgeHits >= kDoubtHops && std::abs (chosen.lag / edgeLag - 1.0f) <= kJumpTol;   // the newest input agrees
                if (ahead || pendingHits >= (centreQuality >= kSureQuality ? kSureHops : kDoubtHops)) pendingHits = holdAge = 0;
                else if (holdAge > kMaxHold) misses = 2;
            }
        }
        if (misses >= 2) state = State::unvoiced;
    }
    if (state != State::tracking)
    {
        const bool agrees = state == State::unvoiced || std::abs (centreLag / edgeLag - 1.0f) < 0.06f || onsetAge > centreHop;
        if (centreHits >= kStartHops && agrees) { state = State::tracking; misses = 0; trailLen = 0; pendingHits = holdAge = 0; }
        else if (state == State::unvoiced && edgeOn) { state = State::onset; onsetAge = 0; }
        else if (state == State::onset && (edgeQuality < offThr || ++onsetAge > 2 * centreHop + 2)) state = State::unvoiced;
    }

    if (state == State::tracking)
    {
        if (misses == 0 && pendingHits == 0) heldLag = finalLag (chosen);        // a single bad hop keeps the last value
        publish (heldLag, centreQuality);
        const float lv = meanLevel (centreHop, 2);
        refLevel = std::max (refLevel, lv);
    }
    else if (state == State::onset)
    {
        if (edgeHits != 1) heldLag = edgeLag;
        publish (heldLag, edgeQuality);
    }
    else est = {};

    // Live monitoring plays audio from a few milliseconds ago. The centre pitch belongs further back, so vibrato and
    // drift are corrected a little late. The edge view is recent enough to close that gap, but only while it still
    // agrees with the tracked note: through a real leap it parks on a compromise period (confidence 1) for several
    // hops, and following that smears the jump. A short hold bridges one bad hop; a short smoother takes off a spike.
    {
        constexpr float kSame = 0.06f;
        const bool agree = state == State::tracking && heldLag > 0.0f && edgeLag > 0.0f && edgeHits > 0
                           && edgeQuality >= onThr && std::abs (heldLag / edgeLag - 1.0f) <= kSame;
        if (agree)
        {
            const float fresh = static_cast<float> (l.rate) / edgeLag;
            const float hopSec = static_cast<float> (l.hop) / static_cast<float> (l.rate);
            const float a = 1.0f - std::exp (-hopSec / 0.0015f);
            if (! earlyHave || std::abs (fresh / earlySmooth - 1.0f) > kSame) earlySmooth = fresh;
            else earlySmooth += a * (fresh - earlySmooth);
            earlyHave = true;
            earlyHold = 4;
            const double width = std::max ({ static_cast<double> (edgeLag), kEdgeMinSec * l.rate, kEdgeMinPeriods * l.centre });
            const int filter = (static_cast<int> (l.fir.size()) - 1) / 2 + (kLpTaps - 1) / 2 * l.decim;
            earlyLag = std::max (0, static_cast<int> (std::lround (0.5 * width * l.decim)) + filter);
            earlyEst.voiced = true;
            earlyEst.hz = earlySmooth;
            earlyEst.confidence = clamp01 ((edgeQuality - 0.4f) / 0.58f);
        }
        else if (earlyHold > 0 && earlyEst.voiced && heldLag > 0.0f
                 && std::abs (static_cast<float> (l.rate) / heldLag / earlyEst.hz - 1.0f) <= kSame)
            --earlyHold;
        else
        {
            earlyEst = {}; earlyLag = 0; earlyHave = false; earlyHold = 0;
        }
    }

    refLevel *= 0.9985f;   // ~ -6.5 dB per second at a 1 ms hop
    if (refLevel < 1.0e-12f) refLevel = 0;

    if (++blockPos >= l.numBlocks) blockPos = 0;
    if (++ringPos >= l.numBlocks) ringPos = 0;
    hopFill = 0; groupsDone = 0;
}

//======================================================================================================================
PitchDetector::PitchDetector() : impl (std::make_unique<Impl>()) { impl->prepare (48000.0); }
PitchDetector::~PitchDetector() = default;
void PitchDetector::prepare (double sampleRate) { impl->prepare (sampleRate); }
void PitchDetector::reset() noexcept { impl->clearSignal(); }
void PitchDetector::setVoiceType (VoiceType v) noexcept
{
    const int i = static_cast<int> (v);
    if (i < 0 || i >= kNumVoices || i == impl->voice) return;
    impl->voice = i;
    impl->lay = &impl->layouts[static_cast<size_t> (i)];
    impl->clearSignal();
}
void PitchDetector::setTracking (float a) noexcept { impl->tracking = a >= 0.0f ? (a <= 1.0f ? a : 1.0f) : 0.0f; }
bool PitchDetector::pushSample (float mono) noexcept { return impl->push (mono); }
const PitchEstimate& PitchDetector::latest() const noexcept { return impl->est; }
const PitchEstimate& PitchDetector::early() const noexcept  { return impl->earlyEst; }
int  PitchDetector::lagSamples() const noexcept { return impl->lay->lagInput; }
int  PitchDetector::earlyLagSamples() const noexcept { return impl->earlyEst.voiced ? impl->earlyLag : 0; }
int  PitchDetector::hopSamples() const noexcept { return impl->lay->hop * impl->lay->decim; }
} // namespace ovt
