// The recording behind the "Notes" view: a sparse 5 ms grid of pitch and level on the host's timeline.
#include "Notes.h"
#include <algorithm>
#include <cmath>
#include <iterator>

namespace ovt
{
namespace
{
constexpr long long maxFrames  = static_cast<long long> (SungTake::maxSeconds / SungTake::frameSeconds + 0.5);
constexpr long long maxIndex   = 100LL * 3600LL * 200LL;     // +-100 hours; hosts report negative positions during a count-in
constexpr long long maxSkipped = 2;                          // frames that rounding can leave out between two points in a row
constexpr float     maxMidi    = 128.0f, maxLevel = 16.0f;

double timeOf (long long index) noexcept { return static_cast<double> (index) * SungTake::frameSeconds; }

bool indexOf (double time, long long& index) noexcept
{
    const double x = time / SungTake::frameSeconds;
    if (! (std::abs (x) < static_cast<double> (maxIndex))) return false;     // also NaN
    index = std::llround (x);
    return true;
}

// ---- stored form: "OVtk", version, chunks, FNV-1a of everything before it. All numbers are LEB128 or single bytes, so byte order never
//      matters. A chunk is: distance to the previous one, number of frames, runs of unvoiced / voiced frames (pitch in cents, differences
//      inside a run), then the levels in dB as nibbles (0..14 = difference + 7, 15 = the full value follows in two nibbles).
constexpr std::uint8_t magic[] = { 'O', 'V', 't', 'k', 1 };
constexpr int silentCode = 0, dbOffset = 101, maxLevelCode = 126;            // code 1 = -100 dB

int levelCode (float level) noexcept
{
    if (! (level > 0.0f)) return silentCode;
    const int code = static_cast<int> (std::lround (20.0 * std::log10 (static_cast<double> (level)))) + dbOffset;
    return code < 1 ? silentCode : std::min (code, maxLevelCode);
}

float levelFrom (int code) noexcept
{
    return code == silentCode ? 0.0f : static_cast<float> (std::pow (10.0, (code - dbOffset) / 20.0));
}

int centsOf (const SungTake::Frame& f) noexcept { return f.midi < 0.0f ? -1 : static_cast<int> (std::lround (f.midi * 100.0f)); }

std::uint32_t checksum (const std::uint8_t* d, size_t n) noexcept
{
    std::uint32_t h = 2166136261u;
    for (size_t i = 0; i < n; ++i) h = (h ^ d[i]) * 16777619u;
    return h;
}

struct Writer
{
    std::vector<std::uint8_t> out;
    bool half = false;

    void byte (unsigned v)              { out.push_back (static_cast<std::uint8_t> (v & 0xffu)); }
    void number (std::uint64_t v)       { for (; v > 127; v >>= 7) byte (static_cast<unsigned> (v & 127) | 128u); byte (static_cast<unsigned> (v)); }
    void signedNumber (long long v)     { number (v < 0 ? (static_cast<std::uint64_t> (-(v + 1)) << 1) | 1u : static_cast<std::uint64_t> (v) << 1); }
    void nibble (int v)
    {
        if (half) out.back() = static_cast<std::uint8_t> (out.back() | (v << 4));
        else      byte (static_cast<unsigned> (v));
        half = ! half;
    }
};

struct Reader
{
    const std::uint8_t* data; size_t size, pos = 0;
    bool ok = true, half = false;

    size_t left() const noexcept        { return size - pos; }
    unsigned byte() noexcept            { if (pos >= size) { ok = false; return 0; } return data[pos++]; }
    std::uint64_t number() noexcept
    {
        std::uint64_t v = 0;
        for (int shift = 0; shift < 63; shift += 7)
        {
            const unsigned b = byte();
            v |= static_cast<std::uint64_t> (b & 127u) << shift;
            if (b < 128) return v;
        }
        ok = false;
        return 0;
    }
    long long signedNumber() noexcept   { const auto v = number(); const auto h = static_cast<long long> (v >> 1); return (v & 1u) ? -h - 1 : h; }
    int nibble() noexcept
    {
        half = ! half;
        return half ? static_cast<int> (byte() & 15u) : (pos > 0 ? data[pos - 1] >> 4 : 0);
    }
};
} // namespace

void SungTake::clear() { chunks.clear(); }
bool SungTake::empty() const noexcept { return chunks.empty(); }

SungTake::Range SungTake::extent() const noexcept
{
    if (chunks.empty()) return {};
    return { timeOf (chunks.front().first), timeOf (chunks.back().first + static_cast<long long> (chunks.back().frames.size())) };
}

SungTake::Range SungTake::add (const SungPoint* points, int count)
{
    if (points == nullptr || count <= 0) return {};

    long long total = 0;
    for (const auto& c : chunks) total += static_cast<long long> (c.frames.size());

    long long lowest = maxIndex + 1, highest = -maxIndex - 1, previous = highest;
    size_t    at = 0;                                        // the chunk written last

    const auto endOf = [] (const Chunk& c) { return c.first + static_cast<long long> (c.frames.size()); };
    const auto put = [&] (long long index, Frame frame)
    {
        if (at >= chunks.size() || index < chunks[at].first || (at + 1 < chunks.size() && index >= chunks[at + 1].first))
        {
            const auto next = std::upper_bound (chunks.begin(), chunks.end(), index, [] (long long i, const Chunk& c) { return i < c.first; });
            at = next == chunks.begin() ? 0 : static_cast<size_t> (std::distance (chunks.begin(), next)) - 1;
        }

        if (at < chunks.size() && index >= chunks[at].first && index < endOf (chunks[at]))
        {
            chunks[at].frames[static_cast<size_t> (index - chunks[at].first)] = frame;
        }
        else
        {
            if (total >= maxFrames) return;                  // full: what is there can still be overwritten
            ++total;
            if (at < chunks.size() && index == endOf (chunks[at]))
            {
                chunks[at].frames.push_back (frame);
            }
            else
            {
                if (at < chunks.size() && index > chunks[at].first) ++at;
                chunks.insert (chunks.begin() + static_cast<std::ptrdiff_t> (at), Chunk { index, { frame } });
            }
            if (at + 1 < chunks.size() && chunks[at + 1].first == index + 1)
            {
                auto& mine = chunks[at].frames;
                const auto& other = chunks[at + 1].frames;
                mine.insert (mine.end(), other.begin(), other.end());
                chunks.erase (chunks.begin() + static_cast<std::ptrdiff_t> (at) + 1);
            }
        }
        lowest = std::min (lowest, index);
        highest = std::max (highest, index);
    };

    for (int i = 0; i < count; ++i)
    {
        const auto& p = points[i];
        long long index = 0;
        if (! indexOf (p.time, index) || ! std::isfinite (p.midi) || ! std::isfinite (p.level) || p.midi >= maxMidi) continue;

        const Frame frame { p.midi < 0.0f ? -1.0f : p.midi, std::clamp (p.level, 0.0f, maxLevel) };

        // A point every 5 ms can miss a slot by rounding. Nothing old and no hole may shine through there.
        long long from = index;
        if (previous < index && index - previous <= maxSkipped + 1)
        {
            from = previous + 1;
        }
        else if (i == 0 && ! chunks.empty())
        {
            const auto next = std::upper_bound (chunks.begin(), chunks.end(), index, [] (long long x, const Chunk& c) { return x < c.first; });
            if (next != chunks.begin())
                if (const auto end = endOf (*std::prev (next)); end < index && index - end <= maxSkipped) from = end;
        }
        for (; from <= index; ++from) put (from, frame);
        previous = index;
    }
    return highest < lowest ? Range {} : Range { timeOf (lowest), timeOf (highest + 1) };
}

bool SungTake::recordedAt (double time) const noexcept
{
    long long index = 0;
    if (! indexOf (time, index)) return false;
    const auto next = std::upper_bound (chunks.begin(), chunks.end(), index, [] (long long i, const Chunk& c) { return i < c.first; });
    return next != chunks.begin() && index - std::prev (next)->first < static_cast<long long> (std::prev (next)->frames.size());
}

SungTake::Frame SungTake::at (double time) const noexcept
{
    long long index = 0;
    if (! indexOf (time, index)) return { -1.0f, 0.0f };
    const auto next = std::upper_bound (chunks.begin(), chunks.end(), index, [] (long long i, const Chunk& c) { return i < c.first; });
    if (next == chunks.begin()) return { -1.0f, 0.0f };
    const auto& c = *std::prev (next);
    const auto  i = static_cast<size_t> (index - c.first);
    return i < c.frames.size() ? c.frames[i] : Frame { -1.0f, 0.0f };
}

std::vector<std::uint8_t> SungTake::save() const
{
    Writer w;
    w.out.assign (std::begin (magic), std::end (magic));
    w.number (chunks.size());

    long long end = 0;
    for (const auto& c : chunks)
    {
        w.signedNumber (c.first - end);
        end = c.first + static_cast<long long> (c.frames.size());
        w.number (c.frames.size());

        bool voiced = false;                                 // runs alternate, the first one is unvoiced (and may be empty)
        for (size_t i = 0; i < c.frames.size(); voiced = ! voiced)
        {
            size_t stop = i;
            while (stop < c.frames.size() && (centsOf (c.frames[stop]) >= 0) == voiced) ++stop;
            w.number (stop - i);
            for (int last = 0; i < stop; ++i)
                if (voiced)
                {
                    const int cents = centsOf (c.frames[i]);
                    w.signedNumber (cents - last);
                    last = cents;
                }
        }

        w.half = false;
        int last = silentCode;
        for (const auto& f : c.frames)
        {
            const int code = levelCode (f.level);
            if (std::abs (code - last) <= 7) { w.nibble (code - last + 7); }
            else                             { w.nibble (15); w.nibble (code & 15); w.nibble (code >> 4); }
            last = code;
        }
    }

    const auto sum = checksum (w.out.data(), w.out.size());
    for (unsigned shift = 0; shift < 32; shift += 8) w.byte (static_cast<unsigned> (sum >> shift));
    return std::move (w.out);
}

bool SungTake::load (const std::uint8_t* data, size_t size)
{
    clear();
    constexpr size_t head = std::size (magic), tail = 4;
    if (data == nullptr || size < head + 1 + tail || ! std::equal (std::begin (magic), std::end (magic), data)) return false;

    size -= tail;
    std::uint32_t sum = 0;
    for (size_t i = 0; i < tail; ++i) sum |= static_cast<std::uint32_t> (data[size + i]) << (8 * i);
    if (sum != checksum (data, size)) return false;

    Reader r { data, size, head };
    std::vector<Chunk> loaded;
    const auto numChunks = r.number();
    long long  end = 0, total = 0;
    const auto damaged = [&] { return ! r.ok; };
    if (damaged() || numChunks > r.left()) return false;

    for (std::uint64_t n = 0; n < numChunks; ++n)
    {
        const auto gap = r.signedNumber();
        const auto count = r.number();
        // Every frame takes at least half a byte, so a small file cannot ask for much memory.
        if (damaged() || count == 0 || count > 2 * static_cast<std::uint64_t> (r.left()) || count > static_cast<std::uint64_t> (maxFrames - total)
            || gap < -2 * maxIndex || gap > 2 * maxIndex || (n > 0 && gap < 1))
            return false;

        Chunk c;
        c.first = end + gap;
        end = c.first + static_cast<long long> (count);
        total += static_cast<long long> (count);
        if (c.first < -maxIndex || end > maxIndex + 1) return false;
        c.frames.resize (static_cast<size_t> (count));

        bool voiced = false;
        for (size_t i = 0; i < c.frames.size(); voiced = ! voiced)
        {
            const auto run = r.number();
            if (damaged() || run > c.frames.size() - i || (run == 0 && (voiced || i > 0))) return false;
            const size_t stop = i + static_cast<size_t> (run);
            if (! voiced) { i = stop; continue; }
            for (long long cents = 0; i < stop; ++i)
            {
                const auto step = r.signedNumber();
                if (damaged() || step < -20000 || step > 20000) return false;
                cents += step;
                if (cents < 0 || cents > static_cast<long long> (maxMidi) * 100) return false;
                c.frames[i].midi = static_cast<float> (static_cast<double> (cents) / 100.0);
            }
        }

        r.half = false;
        int code = silentCode;
        for (auto& f : c.frames)
        {
            const int v = r.nibble();
            if (v < 15) code += v - 7;
            else        { code = r.nibble(); code |= r.nibble() << 4; }
            if (damaged() || code < 0 || code > maxLevelCode) return false;
            f.level = levelFrom (code);
        }
        loaded.push_back (std::move (c));
    }
    if (r.pos != r.size) return false;
    chunks = std::move (loaded);
    return true;
}
} // namespace ovt
