#pragma once
// Seeded generator of beats and instrumentals in a known key: chord loop, melody, bass or gliding 808, drums, room, detuning.
// Everything is random within musical rules, so the test and the model fitting can draw as many different pieces as needed.
#include "../../dsp/correct/PitchCorrector.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace keysynth
{
struct Rng
{
    std::uint64_t s;
    explicit Rng (std::uint64_t seed) : s (seed * 0x9E3779B97F4A7C15ull + 0x1234567ull) { next(); next(); }
    std::uint32_t next()
    {
        s ^= s << 13; s ^= s >> 7; s ^= s << 17;
        return static_cast<std::uint32_t> ((s * 0x2545F4914F6CDD1Dull) >> 32);
    }
    float uni()                    { return static_cast<float> (next() >> 8) / 16777216.0f; }
    float uni (float a, float b)   { return a + (b - a) * uni(); }
    int   below (int n)            { return static_cast<int> (next() % static_cast<std::uint32_t> (n)); }
    bool  chance (float p)         { return uni() < p; }
    float bi()                     { return 2.0f * uni() - 1.0f; }
};

enum class Style { trap, drill, boombap, pop, house, edm, acoustic, lofi, count };
inline const char* styleName (Style s)
{
    constexpr const char* n[] = { "trap", "drill", "boombap", "pop", "house", "edm", "acoustic", "lofi" };
    return n[static_cast<size_t> (s)];
}

struct Spec
{
    std::uint64_t seed = 1;
    Style style = Style::trap;
    int   key = 0;
    bool  minor = true;
    float detuneCents = 0.0f;
    float seconds = 40.0f;
    float sampleRate = 44100.0f;
};
struct Piece { std::vector<float> l, r; };

namespace detail
{
constexpr float kTau = 6.28318530718f;
struct Chord { int degree; std::vector<int> pcs; int bass; };          // semitones above the tonic

// One harmonic voice with an envelope; partial amplitudes fall with `slope`, `inharm` stretches them (bells: explicit ratios).
struct Tone { float slope = 1.5f; int partials = 12; float attack = 0.005f, decay = 1.0f, sustain = 0.6f, release = 0.15f; bool bell = false, odd = false; float detune = 0.0f; float vibrato = 0.0f; };

inline void addTone (Piece& out, float fs, float start, float dur, float midi, float midiFrom, float glide, float gain, float pan, const Tone& t, Rng& rng)
{
    const int n0 = static_cast<int> (start * fs), len = static_cast<int> ((dur + t.release * 3.0f) * fs);
    static constexpr std::array<float, 6> bellRatio { 1.0f, 2.0f, 3.01f, 4.17f, 5.43f, 6.79f };
    const int voices = t.detune > 0.0f ? 3 : 1;
    const float f0 = 440.0f * std::exp2 ((midi - 69.0f) / 12.0f);
    const int partials = t.bell ? 6 : std::clamp (static_cast<int> (9000.0f / f0), 1, t.partials);
    for (int v = 0; v < voices; ++v)
    {
        const float off = t.detune * static_cast<float> (v - 1) * 0.01f;
        for (int p = 1; p <= partials; ++p)
        {
            if (t.odd && p % 2 == 0) continue;
            const float ratio = t.bell ? bellRatio[static_cast<size_t> (p - 1)] : static_cast<float> (p);
            const float amp = gain * std::pow (static_cast<float> (p), -t.slope) / static_cast<float> (voices);
            if (f0 * ratio > 0.45f * fs || amp < 1.0e-5f) continue;
            const float damp = t.sustain > 0.0f ? 1.0f : 1.0f + 0.35f * static_cast<float> (p - 1);
            float c = 1.0f, s = 0.0f;                                          // rotating phasor, frequency updated every 32 samples
            { const float a = rng.uni (0.0f, kTau); c = std::cos (a); s = std::sin (a); }
            float dc = 1.0f, ds = 0.0f, env = 0.0f, envStep = 0.0f;
            const float gl = std::sqrt (0.5f * (1.0f - pan)), gr = std::sqrt (0.5f * (1.0f + pan));
            for (int n = 0; n < len; ++n)
            {
                if ((n & 31) == 0)
                {
                    const float tm = static_cast<float> (n) / fs;
                    float m = midi + off;
                    if (glide > 0.0f && tm < glide) m = midiFrom + (midi - midiFrom) * tm / glide + off;
                    if (t.vibrato > 0.0f) m += t.vibrato * std::sin (kTau * 5.3f * tm) * std::min (1.0f, tm * 3.0f);
                    const float w = kTau * 440.0f * std::exp2 ((m - 69.0f) / 12.0f) * ratio / fs;
                    dc = std::cos (w); ds = std::sin (w);
                    const auto level = [&] (float x)
                    {
                        float e = std::min (1.0f, x / t.attack) * (t.sustain + (1.0f - t.sustain) * std::exp (-x * damp / t.decay));
                        if (x > dur) e *= std::exp (-(x - dur) / t.release);
                        return e;
                    };
                    const float next = level (tm + 32.0f / fs);
                    if (n == 0) env = 0.0f;
                    envStep = (next - env) / 32.0f;
                }
                env += envStep;
                const float c2 = c * dc - s * ds; s = c * ds + s * dc; c = c2;
                const int i = n0 + n;
                if (i >= static_cast<int> (out.l.size())) break;
                if (i < 0) continue;
                const float x = amp * env * s;
                out.l[static_cast<size_t> (i)] += x * gl;
                out.r[static_cast<size_t> (i)] += x * gr;
            }
        }
    }
}

inline void addNoise (Piece& out, float fs, float start, float decay, float gain, float hp, float lp, float pan, Rng& rng)
{
    float z1 = 0.0f, z2 = 0.0f;
    const float a = std::exp (-kTau * lp / fs), b = std::exp (-kTau * hp / fs);
    const int n0 = static_cast<int> (start * fs), len = static_cast<int> (decay * 6.0f * fs);
    for (int n = 0; n < len; ++n)
    {
        const int i = n0 + n;
        if (i < 0 || i >= static_cast<int> (out.l.size())) break;
        const float w = rng.bi();
        z1 = a * z1 + (1.0f - a) * w;
        z2 = b * z2 + (1.0f - b) * z1;
        const float x = gain * (z1 - z2) * std::exp (-static_cast<float> (n) / (fs * decay));
        out.l[static_cast<size_t> (i)] += x * (1.0f - pan);
        out.r[static_cast<size_t> (i)] += x * (1.0f + pan);
    }
}

inline void addKick (Piece& out, float fs, float start, float gain, float base, float decay)
{
    float ph = 0.0f;
    const int n0 = static_cast<int> (start * fs), len = static_cast<int> (decay * 6.0f * fs);
    for (int n = 0; n < len; ++n)
    {
        const int i = n0 + n;
        if (i < 0 || i >= static_cast<int> (out.l.size())) break;
        const float t = static_cast<float> (n) / fs;
        ph += kTau * (base + 130.0f * std::exp (-t / 0.03f)) / fs;
        const float x = gain * std::sin (ph) * std::exp (-t / decay);
        out.l[static_cast<size_t> (i)] += x; out.r[static_cast<size_t> (i)] += x;
    }
}

inline void reverb (Piece& out, float fs, float wet, float time)
{
    static constexpr std::array<float, 4> len { 0.0297f, 0.0371f, 0.0411f, 0.0437f };
    for (auto* ch : { &out.l, &out.r })
    {
        std::vector<float> sum (ch->size(), 0.0f);
        for (float d : len)
        {
            const auto n = static_cast<size_t> ((d + (ch == &out.r ? 0.0011f : 0.0f)) * fs);
            const float g = std::pow (10.0f, -3.0f * d / time);
            std::vector<float> line (n, 0.0f);
            float lp = 0.0f;
            for (size_t i = 0, p = 0; i < ch->size(); ++i, p = p + 1 == n ? 0 : p + 1)
            {
                lp = 0.6f * line[p] + 0.4f * lp;
                sum[i] += line[p];
                line[p] = (*ch)[i] + g * lp;
            }
        }
        for (size_t i = 0; i < ch->size(); ++i) (*ch)[i] += wet * 0.25f * sum[i];
    }
}
} // namespace detail

inline Piece render (const Spec& spec)
{
    using namespace detail;
    Rng rng (spec.seed);
    const float fs = spec.sampleRate;
    Piece out, tonal;
    out.l.assign (static_cast<size_t> (spec.seconds * fs), 0.0f); out.r = out.l; tonal = out;

    const Style st = spec.style;
    const float bpm = st == Style::trap ? rng.uni (125.0f, 160.0f) : st == Style::drill ? rng.uni (138.0f, 146.0f) : st == Style::boombap ? rng.uni (82.0f, 98.0f)
                    : st == Style::pop ? rng.uni (90.0f, 128.0f) : st == Style::house ? rng.uni (118.0f, 128.0f) : st == Style::edm ? rng.uni (126.0f, 150.0f)
                    : st == Style::acoustic ? rng.uni (70.0f, 120.0f) : rng.uni (68.0f, 88.0f);
    const float beat = 60.0f / bpm, bar = 4.0f * beat;

    // ---- harmony ----------------------------------------------------------------------------------------------------------
    enum : int { maj, min_, dim, sus, pow5 };
    struct C { int root; int type; };
    static const std::vector<std::vector<C>> minorLoops {
        { {0,min_},{8,maj},{3,maj},{10,maj} }, { {0,min_},{8,maj} }, { {0,min_},{5,min_} }, { {0,min_},{10,maj},{8,maj},{7,maj} }, { {0,min_},{0,min_},{8,maj},{7,maj} },
        { {0,min_},{5,min_},{7,min_},{0,min_} }, { {0,min_} }, { {0,min_},{1,maj} }, { {0,min_},{8,maj},{5,min_},{7,maj} }, { {8,maj},{10,maj},{0,min_},{0,min_} },
        { {0,min_},{5,min_},{8,maj},{7,maj} }, { {0,min_},{3,maj},{8,maj},{10,maj} }, { {8,maj},{7,min_},{0,min_},{0,min_} }, { {0,min_},{10,maj} }, { {5,min_},{0,min_},{7,maj},{0,min_} },
        { {0,min_},{7,min_},{8,maj},{5,min_} }, { {0,min_},{5,maj} }, { {0,min_},{2,dim},{7,maj},{0,min_} } };
    static const std::vector<std::vector<C>> majorLoops {
        { {0,maj},{7,maj},{9,min_},{5,maj} }, { {0,maj},{5,maj} }, { {0,maj},{9,min_},{5,maj},{7,maj} }, { {0,maj},{5,maj},{7,maj},{5,maj} }, { {2,min_},{7,maj},{0,maj},{0,maj} },
        { {0,maj},{4,min_},{5,maj},{5,min_} }, { {0,maj},{10,maj},{5,maj},{0,maj} }, { {5,maj},{7,maj},{0,maj},{0,maj} }, { {0,maj},{4,min_},{9,min_},{5,maj} }, { {0,maj} },
        { {0,maj},{2,min_},{5,maj},{0,maj} }, { {5,maj},{0,maj},{7,maj},{0,maj} }, { {0,maj},{0,maj},{5,maj},{5,min_} }, { {0,maj},{4,maj},{9,min_},{5,maj} }, { {5,maj},{4,min_},{2,min_},{0,maj} } };
    const auto& loops = spec.minor ? minorLoops : majorLoops;
    const auto& prog = loops[static_cast<size_t> (rng.below (static_cast<int> (loops.size())))];
    const float barsPerChord = prog.size() <= 2 ? (rng.chance (0.6f) ? 2.0f : 1.0f) : rng.chance (0.75f) ? 1.0f : 2.0f;
    const bool sevenths = rng.chance (st == Style::lofi || st == Style::house ? 0.7f : 0.2f);
    const bool noChords = (st == Style::trap || st == Style::drill) && rng.chance (0.35f);
    const auto inScale = [&] (int pc, bool dominant)
    {
        const int d = ((pc % 12) + 12) % 12;
        static constexpr std::array<bool, 12> mi { true,false,true,true,false,true,false,true,true,false,true,false }, ma { true,false,true,false,true,true,false,true,false,true,false,true };
        if (spec.minor && dominant) return d == 11 || (d != 10 && mi[static_cast<size_t> (d)]);
        return spec.minor ? mi[static_cast<size_t> (d)] : ma[static_cast<size_t> (d)];
    };
    const auto pcsOf = [&] (C c)
    {
        std::vector<int> v { c.root };
        if (c.type == maj)       { v.push_back (c.root + 4); v.push_back (c.root + 7); }
        else if (c.type == min_) { v.push_back (c.root + 3); v.push_back (c.root + 7); }
        else if (c.type == dim)  { v.push_back (c.root + 3); v.push_back (c.root + 6); }
        else                     { v.push_back (c.root + 5); v.push_back (c.root + 7); }
        if (sevenths) v.push_back (inScale (c.root + 11, false) ? c.root + 11 : c.root + 10);
        return v;
    };
    const float tonic = static_cast<float> (spec.key) + spec.detuneCents * 0.01f;

    // ---- sounds -----------------------------------------------------------------------------------------------------------
    const auto pickTone = [&] (bool forMelody)
    {
        Tone t;
        switch (rng.below (forMelody ? 7 : 5))
        {
            case 0: t = { 1.2f, 20, 0.004f, 0.5f, 0.0f, 0.12f }; break;                                      // pluck / piano-like
            case 1: t = { 1.0f, 24, 0.08f, 2.0f, 0.8f, 0.5f }; t.detune = 8.0f; break;                       // saw pad
            case 2: t = { 2.0f, 8, 0.005f, 1.2f, 0.15f, 0.25f }; break;                                      // electric piano
            case 3: t = { 1.6f, 14, 0.03f, 1.0f, 0.7f, 0.2f }; t.vibrato = forMelody ? 0.2f : 0.0f; break;  // strings / lead
            case 4: t = { 1.4f, 16, 0.003f, 0.9f, 0.0f, 0.2f }; break;                                       // guitar-like
            case 5: t = { 1.3f, 6, 0.002f, 0.8f, 0.0f, 0.4f }; t.bell = true; break;                         // bell
            default: t = { 1.1f, 15, 0.01f, 0.5f, 0.6f, 0.08f }; t.odd = true; break;                        // square lead
        }
        return t;
    };
    const Tone chordTone = pickTone (false), melodyTone = pickTone (true);
    const bool arpeggio = rng.chance (0.35f);
    const float chordGain = rng.uni (0.05f, 0.13f), melodyGain = rng.uni (0.06f, 0.2f), bassGain = rng.uni (0.15f, 0.5f), drumGain = st == Style::acoustic ? (rng.chance (0.6f) ? 0.0f : 0.3f) : rng.uni (0.3f, 1.0f);
    const bool gliding808 = st == Style::trap || st == Style::drill || rng.chance (0.15f);
    const int introBars = rng.chance (0.5f) ? 4 : 0;
    const int loopBars = std::max (4, static_cast<int> (barsPerChord * static_cast<float> (prog.size())));

    // ---- melody: a one- or two-bar motif, transposed into the chords --------------------------------------------------------------
    struct N { float pos, len; int step; };
    std::vector<N> motif;
    for (float p = 0.0f; p < 8.0f;)
    {
        const float len = 0.5f * static_cast<float> (1 + rng.below (4));
        if (rng.chance (0.7f)) motif.push_back ({ p, len * rng.uni (0.6f, 1.0f), rng.below (9) - 3 });
        p += len;
    }
    const int bars = static_cast<int> (spec.seconds / bar) + 1;
    const float melodyOct = static_cast<float> (60 + 12 * rng.below (2));
    const int chordOct = 48 + 12 * rng.below (2);
    std::vector<int> bassRhythm;                                              // sixteenths
    for (int s = 0; s < 16; ++s) if (s == 0 || rng.chance (0.18f)) bassRhythm.push_back (s);
    std::vector<int> kickRhythm { 0 };
    for (int s = 2; s < 16; ++s) if (rng.chance (0.2f)) kickRhythm.push_back (s);
    const float kickBase = rng.uni (42.0f, 62.0f), kickDecay = rng.uni (0.08f, 0.35f), snareTone = rng.uni (170.0f, 240.0f);
    float lastBass = -1.0f;

    for (int b = 0; b < bars; ++b)
    {
        const float t0 = static_cast<float> (b) * bar;
        const float posInLoop = static_cast<float> (b % loopBars);
        const C chord = prog[static_cast<size_t> (posInLoop / barsPerChord) % prog.size()];
        const auto pcs = pcsOf (chord);
        const bool dominant = spec.minor && chord.root == 7 && chord.type == maj;

        if (! noChords)
        {
            if (arpeggio)
                for (int e = 0; e < 8; ++e)
                    addTone (tonal, fs, t0 + 0.5f * beat * static_cast<float> (e), 0.45f * beat, static_cast<float> (chordOct + 12 * (e / 4 % 2) + pcs[static_cast<size_t> (e) % pcs.size()]) + tonic, 0.0f, 0.0f, 1.6f * chordGain, rng.uni (-0.5f, 0.5f), chordTone, rng);
            else
            {
                const int hits = chordTone.sustain > 0.5f ? 1 : 2;
                for (int h = 0; h < hits; ++h)
                    for (int pc : pcs)
                        addTone (tonal, fs, t0 + static_cast<float> (h) * 2.0f * beat, (hits == 1 ? 3.9f : 1.9f) * beat, static_cast<float> (chordOct + (chord.root + pc > 16 ? pc - 12 : pc)) + tonic, 0.0f, 0.0f, chordGain, rng.uni (-0.4f, 0.4f), chordTone, rng);
            }
        }
        if (noChords || rng.chance (0.85f))
            for (const auto& n : motif)
            {
                if ((n.pos >= 4.0f) != (b % 2 == 1)) continue;
                int pc = chord.root;                                         // walk the scale from the chord root
                for (int k = 0; k < std::abs (n.step);) { pc += n.step > 0 ? 1 : -1; if (inScale (pc, dominant)) ++k; }
                const float m = melodyOct + static_cast<float> (pc > 9 ? pc - 12 : pc) + tonic;
                addTone (tonal, fs, t0 + std::fmod (n.pos, 4.0f) * beat, n.len * beat, m, 0.0f, 0.0f, melodyGain, 0.15f, melodyTone, rng);
            }
        if (b >= introBars)
        {
            if (gliding808)
            {
                Tone t { 2.2f, 5, 0.004f, 0.9f, 0.1f, 0.05f };
                if (rng.chance (0.5f)) t.slope = 1.4f;
                for (size_t k = 0; k < bassRhythm.size(); ++k)
                {
                    const int s0 = bassRhythm[k], s1 = k + 1 < bassRhythm.size() ? bassRhythm[k + 1] : 16;
                    float m = 24.0f + static_cast<float> ((chord.root + spec.key) % 12) + tonic - static_cast<float> (spec.key);
                    if (m < 28.0f) m += 12.0f;
                    if (k > 0 && rng.chance (0.2f)) m += rng.chance (0.5f) ? 7.0f : 12.0f;
                    const bool glide = lastBass > 0.0f && rng.chance (st == Style::drill ? 0.5f : 0.2f);
                    addTone (out, fs, t0 + 0.25f * beat * static_cast<float> (s0), 0.25f * beat * static_cast<float> (s1 - s0), m, glide ? lastBass : m + 0.5f, glide ? rng.uni (0.08f, 0.25f) : 0.02f, 1.3f * bassGain, 0.0f, t, rng);
                    lastBass = m;
                }
            }
            else
            {
                const Tone t { rng.chance (0.5f) ? 1.1f : 1.8f, 14, 0.005f, 0.6f, 0.5f, 0.05f };
                for (int e = 0; e < 8; ++e)
                {
                    if (st == Style::house || st == Style::edm ? e % 2 == 0 : rng.chance (0.4f) && e != 0) continue;
                    int pc = chord.root;
                    if (e == 7 && rng.chance (0.4f)) do --pc; while (! inScale (pc, dominant));
                    float m = 36.0f + static_cast<float> ((pc + spec.key + 12) % 12) + tonic - static_cast<float> (spec.key);
                    if (e == 5 && rng.chance (0.4f)) m += 7.0f;
                    addTone (out, fs, t0 + 0.5f * beat * static_cast<float> (e), 0.45f * beat, m, 0.0f, 0.0f, bassGain, 0.0f, t, rng);
                }
            }
            if (drumGain > 0.0f)
            {
                if (st == Style::house || st == Style::edm)
                    for (int k = 0; k < 4; ++k) addKick (out, fs, t0 + static_cast<float> (k) * beat, drumGain, kickBase, kickDecay);
                else
                    for (int s : kickRhythm) addKick (out, fs, t0 + 0.25f * beat * static_cast<float> (s), drumGain, kickBase, kickDecay);
                for (int k : { 1, 3 })
                {
                    if ((st == Style::trap || st == Style::drill) && k == 1) continue;
                    const float ts = t0 + beat * (st == Style::trap || st == Style::drill ? 2.0f : static_cast<float> (k));
                    addNoise (out, fs, ts, 0.06f, 0.8f * drumGain, 900.0f, 9000.0f, 0.0f, rng);
                    addKick (out, fs, ts, 0.3f * drumGain, snareTone, 0.05f);
                }
                const int hats = st == Style::trap ? 16 : 8;
                for (int h = 0; h < hats; ++h)
                    addNoise (out, fs, t0 + bar * static_cast<float> (h) / static_cast<float> (hats), rng.chance (0.1f) ? 0.12f : 0.02f, 0.25f * drumGain, 6000.0f, 16000.0f, 0.2f, rng);
            }
        }
    }
    reverb (tonal, fs, rng.uni (0.0f, 0.9f), rng.uni (0.5f, 3.0f));
    const float hiss = st == Style::lofi || st == Style::boombap ? rng.uni (0.001f, 0.008f) : 0.0002f;
    const float drive = rng.uni (0.7f, 2.0f);
    for (size_t i = 0; i < out.l.size(); ++i)
    {
        out.l[i] = std::tanh (drive * (out.l[i] + tonal.l[i] + hiss * rng.bi()));
        out.r[i] = std::tanh (drive * (out.r[i] + tonal.r[i] + hiss * rng.bi()));
    }
    return out;
}

// A random spec: styles, keys and modes in the proportions of modern productions (minor-heavy where the style is).
inline Spec randomSpec (std::uint64_t seed, float seconds)
{
    Rng rng (seed ^ 0xABCDEF0123ull);
    Spec s;
    s.seed = seed;
    s.style = static_cast<Style> (rng.below (static_cast<int> (Style::count)));
    s.key = rng.below (12);
    s.minor = rng.chance (s.style == Style::trap || s.style == Style::drill ? 0.88f : s.style == Style::pop || s.style == Style::acoustic ? 0.4f : 0.7f);
    s.detuneCents = rng.chance (0.6f) ? 0.0f : rng.uni (-45.0f, 45.0f);
    s.seconds = seconds;
    return s;
}
} // namespace keysynth
