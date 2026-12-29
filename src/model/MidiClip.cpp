#include "MidiClip.h"
#include "../instruments/ConcertGrand.h"

#include <algorithm>
#include <cmath>

namespace lm
{
//==============================================================================
MidiNote* MidiClip::find (uint32_t id) noexcept
{
    for (auto& n : notes)
        if (n.id == id)
            return &n;
    return nullptr;
}

const MidiNote* MidiClip::find (uint32_t id) const noexcept
{
    for (const auto& n : notes)
        if (n.id == id)
            return &n;
    return nullptr;
}

uint32_t MidiClip::add (MidiNote n)
{
    n.id = nextId++;
    if (nextId == 0)
        nextId = 1;
    notes.push_back (n);
    sort();
    return n.id;
}

void MidiClip::sort()
{
    std::stable_sort (notes.begin(), notes.end(), [] (const MidiNote& a, const MidiNote& b)
    {
        return a.start != b.start ? a.start < b.start : a.pitch < b.pitch;
    });
    std::stable_sort (controls.begin(), controls.end(), [] (const MidiControl& a, const MidiControl& b) { return a.at < b.at; });
}

MidiClip MidiClip::visible (int layers) const
{
    MidiClip c = *this;
    std::erase_if (c.notes, [layers] (const MidiNote& n) { return n.layer > layers; });
    std::erase_if (c.controls, [layers] (const MidiControl& m) { return m.layer > layers; });
    return c;
}

void MidiClip::flatten()
{
    for (auto& n : notes) n.layer = 1;
    for (auto& m : controls) m.layer = 1;
}

void MidiClip::rescale (double ratio)
{
    if (! (ratio > 0.0) || ratio == 1.0)
        return;
    const auto scale = [ratio] (int64_t t) { return (int64_t) std::llround ((double) t * ratio); };
    const auto newLength = scale (length);
    for (auto& n : notes)
    {
        n.start = scale (n.start);
        n.length = n.length > 0 ? std::max<int64_t> (1, scale (n.length)) : 0;
        if (cyclic && newLength > 0)
            n.start = std::clamp<int64_t> (n.start, 0, newLength - 1);
    }
    for (auto& m : controls)
        m.at = scale (m.at);
    length = newLength;
    if (exactLength > 0.0)
        exactLength *= ratio;
    sort();
}

void MidiClip::shift (int64_t by)
{
    if (by == 0)
        return;
    for (auto& n : notes)
        n.start = cyclic ? foldLoopTime (n.start + by, period()) : n.start + by;
    if (cyclic && length > 0)   // (a fractional period may reach a sample past the clip)
        for (auto& n : notes)
            n.start = std::min (n.start, length - 1);
    for (auto& m : controls)
        m.at += by;
    sort();
}

void MidiClip::closeHeld (int64_t at)
{
    for (auto& n : notes)
        if (n.length <= 0)
            n.length = std::max<int64_t> (MidiEdit::kMinLength, at - n.start);
}

int64_t foldLoopTime (int64_t at, double period) noexcept
{
    if (! (period > 0.0))
        return at;
    auto f = std::fmod ((double) at, period);
    if (f < 0.0)
        f += period;
    const auto i = (int64_t) std::floor (f);
    const auto limit = (int64_t) std::ceil (period) - 1;
    return std::clamp<int64_t> (i, 0, std::max<int64_t> (0, limit));
}

int64_t MidiGrid::snap (double t) const noexcept
{
    const auto s = step();
    if (! (s > 0.0))
        return (int64_t) std::llround (t);
    return (int64_t) std::llround (origin + std::round ((t - origin) / s) * s);
}

//==============================================================================
namespace MidiEdit
{
namespace
{
    bool selected (const std::vector<uint32_t>& ids, uint32_t id)
    {
        return std::find (ids.begin(), ids.end(), id) != ids.end();
    }

    /** A start put back on the clip: wrapped on a loop, clamped on a take. */
    int64_t place (const MidiClip& c, int64_t start)
    {
        if (c.cyclic)
            return foldLoopTime (start, c.period());
        return std::clamp<int64_t> (start, 0, std::max<int64_t> (0, c.length - 1));
    }

    int64_t maxLength (const MidiClip& c, int64_t start)
    {
        if (c.cyclic)
            return std::max<int64_t> (kMinLength, (int64_t) std::floor (c.period()));
        return std::max<int64_t> (kMinLength, c.length - start);
    }
}

uint32_t addNote (MidiClip& c, int64_t start, int64_t length, int pitch, int velocity)
{
    MidiNote n;
    n.start = place (c, start);
    n.length = std::clamp<int64_t> (length, kMinLength, maxLength (c, n.start));
    n.pitch = (uint8_t) std::clamp (pitch, 0, 127);
    n.velocity = (uint8_t) std::clamp (velocity, 1, 127);
    n.layer = 1;
    return c.add (n);
}

bool remove (MidiClip& c, const std::vector<uint32_t>& ids)
{
    const auto before = c.notes.size();
    std::erase_if (c.notes, [&] (const MidiNote& n) { return selected (ids, n.id); });
    return c.notes.size() != before;
}

bool move (MidiClip& c, const std::vector<uint32_t>& ids, int64_t dt, int dPitch)
{
    int lo = 127, hi = 0;
    int64_t first = INT64_MAX, last = INT64_MIN;
    bool any = false;
    for (const auto& n : c.notes)
        if (selected (ids, n.id))
        {
            any = true;
            lo = std::min (lo, (int) n.pitch);
            hi = std::max (hi, (int) n.pitch);
            first = std::min (first, n.start);
            last = std::max (last, n.start);
        }
    if (! any)
        return false;
    dPitch = std::clamp (dPitch, -lo, 127 - hi);
    if (! c.cyclic)
        dt = std::clamp<int64_t> (dt, -first, std::max<int64_t> (0, c.length - 1 - last));   // the group keeps its shape
    if (dt == 0 && dPitch == 0)
        return false;
    for (auto& n : c.notes)
        if (selected (ids, n.id))
        {
            n.start = place (c, n.start + dt);
            n.pitch = (uint8_t) (n.pitch + dPitch);
            n.length = std::min (n.length, maxLength (c, n.start));
        }
    c.sort();
    return true;
}

bool setLength (MidiClip& c, const std::vector<uint32_t>& ids, int64_t length)
{
    bool changed = false;
    for (auto& n : c.notes)
        if (selected (ids, n.id))
        {
            const auto l = std::clamp<int64_t> (length, kMinLength, maxLength (c, n.start));
            changed = changed || l != n.length;
            n.length = l;
        }
    return changed;
}

bool resize (MidiClip& c, const std::vector<uint32_t>& ids, int64_t dLength)
{
    bool changed = false;
    for (auto& n : c.notes)
        if (selected (ids, n.id))
        {
            const auto l = std::clamp<int64_t> (n.length + dLength, kMinLength, maxLength (c, n.start));
            changed = changed || l != n.length;
            n.length = l;
        }
    return changed;
}

bool setVelocity (MidiClip& c, const std::vector<uint32_t>& ids, int velocity)
{
    const auto v = (uint8_t) std::clamp (velocity, 1, 127);
    bool changed = false;
    for (auto& n : c.notes)
        if (selected (ids, n.id) && n.velocity != v)
        {
            n.velocity = v;
            changed = true;
        }
    return changed;
}

bool changeVelocity (MidiClip& c, const std::vector<uint32_t>& ids, int delta)
{
    bool changed = false;
    for (auto& n : c.notes)
        if (selected (ids, n.id))
        {
            const auto v = (uint8_t) std::clamp ((int) n.velocity + delta, 1, 127);
            changed = changed || v != n.velocity;
            n.velocity = v;
        }
    return changed;
}

bool quantize (MidiClip& c, const std::vector<uint32_t>& ids, const MidiGrid& grid, bool ends)
{
    const auto step = grid.step();
    if (! (step > 0.0))
        return false;
    bool changed = false;
    for (auto& n : c.notes)
        if (selected (ids, n.id))
        {
            const auto start = place (c, grid.snap ((double) n.start));
            auto length = n.length;
            if (ends)
            {
                const auto steps = std::max (1.0, std::round ((double) n.length / step));
                length = std::clamp<int64_t> ((int64_t) std::llround (steps * step), kMinLength, maxLength (c, start));
            }
            changed = changed || start != n.start || length != n.length;
            n.start = start;
            n.length = length;
        }
    c.sort();
    return changed;
}

std::vector<uint32_t> allIds (const MidiClip& c)
{
    std::vector<uint32_t> ids;
    ids.reserve (c.notes.size());
    for (const auto& n : c.notes)
        ids.push_back (n.id);
    return ids;
}
} // namespace MidiEdit

//==============================================================================
size_t MidiAudio::bytes() const noexcept
{
    size_t sum = 0;
    for (const auto& channel : channels)
        sum += channel.size() * sizeof (float);
    return sum;
}

void MidiHistory::push (const MidiClip& before)
{
    undoStack.push_back ({ before, std::move (now.audio), now.id });
    now = { {}, nullptr, nextId++ };
    // (the oldest step goes; the state the visit started from stays)
    if (undoStack.size() > kMaxSteps)
        undoStack.erase (undoStack.begin() + (undoStack.front().id == start ? 1 : 0));
    redoStack.clear();
}

bool MidiHistory::undo (MidiClip& clip)
{
    if (undoStack.empty())
        return false;
    redoStack.push_back ({ std::move (clip), std::move (now.audio), now.id });
    clip = std::move (undoStack.back().clip);
    now = { {}, std::move (undoStack.back().audio), undoStack.back().id };
    undoStack.pop_back();
    return true;
}

bool MidiHistory::redo (MidiClip& clip)
{
    if (redoStack.empty())
        return false;
    undoStack.push_back ({ std::move (clip), std::move (now.audio), now.id });
    clip = std::move (redoStack.back().clip);
    now = { {}, std::move (redoStack.back().audio), redoStack.back().id };
    redoStack.pop_back();
    return true;
}

void MidiHistory::clear()
{
    undoStack.clear();
    redoStack.clear();
    now = { {}, nullptr, nextId++ };
    start = now.id;
}

void MidiHistory::sounded (uint64_t id, std::shared_ptr<const MidiAudio> audio)
{
    if (now.id == id)
        now.audio = audio;
    for (auto* stack : { &undoStack, &redoStack })
        for (auto& state : *stack)
            if (state.id == id)
                state.audio = audio;
    for (auto over = audioBytes(); over > maxBytes; over = audioBytes())
    {
        State* oldest = nullptr;
        for (auto* stack : { &undoStack, &redoStack })
            for (auto& state : *stack)
                if (state.audio != nullptr && state.id != start && state.id != id && (oldest == nullptr || state.id < oldest->id))
                    oldest = &state;
        if (oldest == nullptr)
            break;
        oldest->audio = nullptr;
    }
}

bool MidiHistory::hasAudio (uint64_t id) const noexcept
{
    if (now.id == id)
        return now.audio != nullptr;
    for (const auto* stack : { &undoStack, &redoStack })
        for (const auto& state : *stack)
            if (state.id == id)
                return state.audio != nullptr;
    return false;
}

size_t MidiHistory::audioBytes() const noexcept
{
    size_t sum = now.audio != nullptr ? now.audio->bytes() : 0;
    for (const auto* stack : { &undoStack, &redoStack })
        for (const auto& state : *stack)
            if (state.audio != nullptr)
                sum += state.audio->bytes();
    return sum;
}

//==============================================================================
void MidiRecorder::message (MidiClip& c, int64_t at, const uint8_t* data, int size, int layer, int64_t windowEnd)
{
    if (data == nullptr || size < 1)
        return;
    const auto status = data[0] & 0xf0;
    const auto channel = data[0] & 0x0f;
    if (at >= 0)
        flushBefore (c);
    const auto foldNow = [&] (int64_t t) { return folded && c.cyclic ? foldLoopTime (t, c.period()) : t; };
    if ((status == 0x90 || status == 0x80) && size >= 3)
    {
        auto& keys = open[(size_t) (channel * 128 + (data[1] & 0x7f))];
        if (status == 0x90 && data[2] > 0)
        {
            if (at < 0)
                return;
            MidiNote n;
            n.start = foldNow (at);
            n.length = 0;   // held
            n.pitch = data[1] & 0x7f;
            n.velocity = (uint8_t) std::clamp ((int) data[2], 1, 127);
            n.channel = (uint8_t) channel;
            n.layer = layer;
            keys.push_back ({ c.add (n), at });
            return;
        }
        if (keys.empty())
            return;
        const auto o = keys.front();   // the oldest strike of the key ends first
        keys.erase (keys.begin());
        if (auto* n = c.find (o.id))
            n->length = std::max<int64_t> (MidiEdit::kMinLength, at - o.start);
        return;
    }
    if (status == 0xb0 || status == 0xe0 || status == 0xd0 || status == 0xa0)
    {
        MidiControl m;
        m.size = (uint8_t) std::min (3, size);
        for (int i = 0; i < m.size; ++i)
            m.data[(size_t) i] = data[i];
        m.layer = layer;
        if (at < 0)
        {
            if (status == 0xa0)
                return;   // a key's pressure: no state of its own
            const auto same = [&m] (const MidiControl& k)
            {
                return k.data[0] == m.data[0] && ((m.data[0] & 0xf0) != 0xb0 || k.data[1] == m.data[1]);
            };
            if (beforeDone)
            {
                // late in the stream: straight onto 0
                std::erase_if (c.controls, [&] (const MidiControl& k) { return k.at == 0 && same (k); });
                if (! midiControlAtRest (m.data.data(), m.size))
                {
                    c.controls.push_back (m);
                    c.sort();
                }
                return;
            }
            std::erase_if (before, same);
            before.push_back (m);
            return;
        }
        if (windowEnd >= 0 && at >= windowEnd && c.cyclic)
        {
            if (layer <= 1 && ! folded)
            {
                m.at = at;   // the fold keeps it where it is (takeLateFrom)
                takeLateFrom = takeLateFrom < 0 ? windowEnd : std::min (takeLateFrom, windowEnd);
            }
            else if (layer <= 1 || ! (c.period() > 0.0))
                m.at = at;   // the take's axis is the loop's first pass: past its end as it is
            else
                m.at = foldLoopTime (windowEnd - 1, c.period()) + 1 + (at - windowEnd);
        }
        else
            m.at = foldNow (at);
        c.controls.push_back (m);
        c.sort();
    }
}

void MidiRecorder::flushBefore (MidiClip& c)
{
    if (beforeDone)
        return;
    beforeDone = true;
    bool any = false;
    for (auto m : before)
        if (! midiControlAtRest (m.data.data(), m.size))
        {
            m.at = 0;
            c.controls.push_back (m);
            any = true;
        }
    before.clear();
    before.shrink_to_fit();
    if (any)
        c.sort();
}

void MidiRecorder::fold (MidiClip& c)
{
    flushBefore (c);
    if (folded)
        return;
    folded = true;
    if (! c.cyclic || ! (c.period() > 0.0))
        return;
    for (auto& n : c.notes)
        n.start = foldLoopTime (n.start, c.period());
    for (auto& m : c.controls)
        if (takeLateFrom < 0 || m.at < takeLateFrom)
            m.at = foldLoopTime (m.at, c.period());
    c.sort();
}

void MidiRecorder::release (MidiClip& c, int64_t at)
{
    flushBefore (c);
    for (auto& keys : open)
    {
        for (const auto& o : keys)
            if (auto* n = c.find (o.id))
                n->length = std::max<int64_t> (MidiEdit::kMinLength, at - o.start);
        keys.clear();
    }
}

bool MidiRecorder::holding() const noexcept
{
    return std::any_of (open.begin(), open.end(), [] (const auto& k) { return ! k.empty(); });
}

//==============================================================================
namespace MidiRender
{
namespace
{
    struct Event { int64_t at; int order; std::array<uint8_t, 3> data; int size; };

    /** The clip's messages in the order they play; `lastEnd`: the last note-off, at least the clip's end. */
    std::vector<Event> eventsOf (const MidiClip& clip, int64_t& lastEnd)
    {
        std::vector<Event> events;
        events.reserve (clip.notes.size() * 2 + clip.controls.size());
        lastEnd = clip.length;
        for (const auto& n : clip.notes)
        {
            if (n.length <= 0)
                continue;
            const auto ch = (uint8_t) (n.channel & 0x0f);
            events.push_back ({ n.start, 2, { (uint8_t) (0x90 | ch), n.pitch, n.velocity }, 3 });
            events.push_back ({ n.end(), 0, { (uint8_t) (0x80 | ch), n.pitch, 0 }, 3 });
            lastEnd = std::max (lastEnd, n.end());
        }
        for (const auto& m : clip.controls)
            events.push_back ({ m.at, 1, m.data, m.size });
        std::stable_sort (events.begin(), events.end(), [] (const Event& a, const Event& b)
        {
            return a.at != b.at ? a.at < b.at : a.order < b.order;
        });
        return events;
    }

    /** `instrument` plays `events` for `total` samples: `take` (position, left, right, n) gets each piece and
        returns false to end there. `sampled`: its long tails are read by another thread (ConcertGrand). */
    template <class Take>
    void play (Instrument& instrument, bool sampled, const std::vector<Event>& events, int64_t total, Take&& take)
    {
        std::array<float, kBlock> l {}, r {};
        size_t next = 0;
        for (int64_t pos = 0; pos < total;)
        {
            bool struck = false;
            while (next < events.size() && events[next].at <= pos)
            {
                const auto& e = events[next++];
                instrument.handleMidi (e.data.data(), e.size);
                struck = struck || ((e.data[0] & 0xf0) == 0x90 && e.data[2] > 0);
            }
            if (struck && sampled)
                ConcertGrand::waitForTails();
            auto n = std::min<int64_t> (kBlock, total - pos);
            if (next < events.size())
                n = std::min (n, std::max<int64_t> (1, events[next].at - pos));
            float* channels[] { l.data(), r.data() };
            instrument.process (channels, 2, (int) n);
            if (! take (pos, l.data(), r.data(), (int) n))
                return;
            pos += n;
        }
    }

    std::unique_ptr<Instrument> builtIn (int preset, const std::array<float, kInstrumentMacros>& macros, double sampleRate)
    {
        auto instrument = createInstrument (preset);
        instrument->prepare (sampleRate, kBlock);
        for (int i = 0; i < kInstrumentMacros; ++i)
            instrument->setMacro (i, macros[(size_t) i]);
        return instrument;
    }

    bool isSampled (int preset) { return InstrumentPresets::get (preset).engine == InstrumentEngine::Piano; }

    bool stopSet (const std::atomic<bool>* stop, juce::String& error)
    {
        if (stop == nullptr || ! stop->load (std::memory_order_relaxed))
            return false;
        error = "The render was stopped.";
        return true;
    }
}

bool render (const MidiClip& clip, double sampleRate, std::vector<float>& left, std::vector<float>& right,
             juce::String& error, double tailSeconds, const std::atomic<bool>* stop)
{
    const auto preset = InstrumentPresets::indexOf (clip.instrument.toRawUTF8());
    if (preset < 0)
    {
        error = clip.instrumentName.isNotEmpty() ? "This take was played on " + clip.instrumentName + ": only a take on one built-in instrument can play an edit."
                                                 : juce::String ("This take names no built-in instrument.");
        return false;
    }
    if (clip.length <= 0 || ! (sampleRate > 0.0))
    {
        error = "The take is empty.";
        return false;
    }
    int64_t lastEnd = 0;
    const auto events = eventsOf (clip, lastEnd);
    const auto instrument = builtIn (preset, clip.macros, sampleRate);
    const auto length = clip.length;
    const auto total = clip.cyclic ? lastEnd + (int64_t) std::llround (std::max (0.0, tailSeconds) * sampleRate) : length;
    left.assign ((size_t) length, 0.0f);
    right.assign ((size_t) length, 0.0f);
    bool stopped = false;
    play (*instrument, isSampled (preset), events, total, [&] (int64_t pos, const float* l, const float* r, int n)
    {
        stopped = stopSet (stop, error);
        if (stopped)
            return false;
        for (int i = 0; i < n; ++i)
        {
            const auto t = pos + i;
            const auto w = clip.cyclic ? t % length : t;
            if (w < length)
            {
                left[(size_t) w] += l[i] * clip.trim;
                right[(size_t) w] += r[i] * clip.trim;
            }
        }
        return true;
    });
    return ! stopped;
}

void Sound::describe (MidiClip& clip) const
{
    clip.instrument = id;
    clip.instrumentName = name;
    clip.macros = macros;
    clip.trim = trim;
    clip.early = false;   // (the render puts each sound on its note)
    clip.gaps = 0;
}

bool render (const MidiClip& clip, const Sound& sound, double sampleRate, std::vector<float>& left, std::vector<float>& right,
             juce::String& error, const std::atomic<bool>* stop)
{
    constexpr float kSilence = 1.0e-4f;       // as the end of a take is found (Engine::kTailSilence)
    constexpr double kQuietSeconds = 2.5;     // longer than a delay's longest repeat
    constexpr double kFadeSeconds = 0.08;
    if (clip.length <= 0 || ! (sampleRate > 0.0))
    {
        error = "The take is empty.";
        return false;
    }
    const auto preset = InstrumentPresets::indexOf (sound.id.toRawUTF8());
    if (sound.plugin == nullptr && preset < 0)
    {
        error = "There is no instrument to play the notes.";
        return false;
    }
    int64_t lastEnd = 0;
    const auto events = eventsOf (clip, lastEnd);
    std::unique_ptr<Instrument> fresh;
    if (sound.plugin == nullptr)
        fresh = builtIn (preset, sound.macros, sampleRate);
    auto& instrument = fresh != nullptr ? *fresh : *sound.plugin;
    std::unique_ptr<MixerFxStack> stack;
    if (! fxStackIsDry (sound.fx))
    {
        stack = std::make_unique<MixerFxStack> (sound.fx);
        stack->prepare (sampleRate, kBlock);
    }
    auto* inserts = sound.inserts.get();
    int64_t late = std::max (0, instrument.latencySamples());
    if (stack != nullptr)
        late += std::max (0, stack->signalLatencySamples());
    if (inserts != nullptr)
        late += std::max (0, inserts->latencySamples());

    const auto seconds = [sampleRate] (double s) { return (int64_t) std::llround (s * sampleRate); };
    const auto length = clip.length;
    const bool rings = stack != nullptr || inserts != nullptr || sound.plugin != nullptr;
    // (positions below are on the clip: what comes out before its first sample is the latency's silence)
    const auto end = clip.cyclic ? lastEnd + seconds (rings ? 8.0 : 4.0) : length;
    const auto fade = clip.cyclic ? seconds (kFadeSeconds) : int64_t (0);
    left.assign ((size_t) length, 0.0f);
    right.assign ((size_t) length, 0.0f);
    int64_t quiet = 0;
    bool stopped = false, sane = true;
    // (before the first block: each follows the tempo from its first sample, on any instance)
    for (InputProcessor* p : { static_cast<InputProcessor*> (&instrument), static_cast<InputProcessor*> (stack.get()), static_cast<InputProcessor*> (inserts) })
        if (p != nullptr)
            p->setHostTempo (sound.bpm);
    play (instrument, sound.plugin == nullptr && isSampled (preset), events, end + late, [&] (int64_t pos, float* l, float* r, int n)
    {
        stopped = stopSet (stop, error);
        if (stopped)
            return false;
        for (int i = 0; i < n; ++i)
        {
            l[i] *= sound.trim;
            r[i] *= sound.trim;
        }
        float* channels[] { l, r };
        if (stack != nullptr)
            stack->processWithInserts (channels, 2, n, inserts);
        else if (inserts != nullptr)
            inserts->process (channels, 2, n);
        for (int i = 0; i < n; ++i)
        {
            const auto t = pos + i - late;
            if (t < 0)
                continue;
            sane = sane && std::isfinite (l[i]) && std::isfinite (r[i]);
            const auto w = clip.cyclic ? t % length : t;
            const auto g = end - t <= fade ? (float) (end - t) / (float) (fade + 1) : 1.0f;
            left[(size_t) w] += l[i] * sound.left * g;
            right[(size_t) w] += r[i] * sound.right * g;
            if (t >= lastEnd)
                quiet = std::max (std::abs (l[i]), std::abs (r[i])) < kSilence ? quiet + 1 : 0;
        }
        return ! rings || quiet < seconds (kQuietSeconds);
    });
    if (stopped)
        return false;
    if (! sane || instrument.failed() || (inserts != nullptr && inserts->failed()))
    {
        error = (instrument.failed() ? sound.name : juce::String ("A plugin of this track")) + " produced invalid audio: the edit was not recorded.";
        return false;
    }
    return true;
}
} // namespace MidiRender

//==============================================================================
namespace MidiJson
{
juce::var toVar (const MidiClip& c)
{
    auto* o = new juce::DynamicObject();
    juce::var result (o);
    o->setProperty ("instrument", c.instrument);
    if (c.instrumentName.isNotEmpty())
        o->setProperty ("name", c.instrumentName);
    juce::Array<juce::var> macros;
    for (const auto m : c.macros)
        macros.add ((double) m);
    o->setProperty ("macros", macros);
    o->setProperty ("trim", (double) c.trim);
    if (c.early)
        o->setProperty ("early", true);
    if (c.gaps != 0)
        o->setProperty ("gaps", (int) c.gaps);
    o->setProperty ("cyclic", c.cyclic);
    o->setProperty ("length", (juce::int64) c.length);
    if (c.exactLength > 0.0 && c.exactLength != (double) c.length)
        o->setProperty ("exactLength", c.exactLength);
    juce::Array<juce::var> notes;
    for (const auto& n : c.notes)
    {
        if (n.length <= 0)
            continue;
        notes.add (juce::Array<juce::var> { (juce::int64) n.start, (juce::int64) n.length, (int) n.pitch, (int) n.velocity, (int) n.channel });
    }
    o->setProperty ("notes", notes);
    juce::Array<juce::var> controls;
    for (const auto& m : c.controls)
    {
        juce::Array<juce::var> row { (juce::int64) m.at };
        for (int i = 0; i < m.size; ++i)
            row.add ((int) m.data[(size_t) i]);
        controls.add (row);
    }
    o->setProperty ("controls", controls);
    return result;
}

std::shared_ptr<MidiClip> fromVar (const juce::var& v)
{
    if (! v.isObject() || ! v.hasProperty ("notes"))
        return {};
    auto c = std::make_shared<MidiClip>();
    c->instrument = v.getProperty ("instrument", "").toString();
    c->instrumentName = v.getProperty ("name", "").toString();
    const auto preset = InstrumentPresets::indexOf (c->instrument.toRawUTF8());
    if (preset >= 0)
        c->macros = InstrumentPresets::get (preset).macroDefaults;
    if (const auto* macros = v.getProperty ("macros", {}).getArray())
        for (int i = 0; i < std::min (kInstrumentMacros, macros->size()); ++i)
            c->macros[(size_t) i] = std::clamp ((float) (double) (*macros)[i], 0.0f, 1.0f);
    c->trim = std::clamp ((float) (double) v.getProperty ("trim", 1.0), 0.0f, 4.0f);
    c->early = (bool) v.getProperty ("early", false);
    c->gaps = (uint8_t) ((int) v.getProperty ("gaps", 0) & ((1 << MidiGap::kCount) - 1));
    c->cyclic = (bool) v.getProperty ("cyclic", false);
    c->length = std::max<int64_t> (0, (int64_t) (juce::int64) v.getProperty ("length", (juce::int64) 0));
    c->exactLength = (double) v.getProperty ("exactLength", 0.0);
    if (const auto* notes = v.getProperty ("notes", {}).getArray())
        for (const auto& row : *notes)
        {
            const auto* a = row.getArray();
            if (a == nullptr || a->size() < 4)
                continue;
            MidiNote n;
            n.start = (int64_t) (juce::int64) (*a)[0];
            n.length = std::max<int64_t> (1, (int64_t) (juce::int64) (*a)[1]);
            n.pitch = (uint8_t) std::clamp ((int) (*a)[2], 0, 127);
            n.velocity = (uint8_t) std::clamp ((int) (*a)[3], 1, 127);
            n.channel = (uint8_t) (a->size() > 4 ? std::clamp ((int) (*a)[4], 0, 15) : 0);
            if (n.start < 0 || (c->length > 0 && n.start >= c->length))
                continue;
            n.id = c->nextId++;
            c->notes.push_back (n);
        }
    if (const auto* controls = v.getProperty ("controls", {}).getArray())
        for (const auto& row : *controls)
        {
            const auto* a = row.getArray();
            if (a == nullptr || a->size() < 2)
                continue;
            MidiControl m;
            m.at = (int64_t) (juce::int64) (*a)[0];
            m.size = (uint8_t) std::min (3, a->size() - 1);
            for (int i = 0; i < m.size; ++i)
                m.data[(size_t) i] = (uint8_t) std::clamp ((int) (*a)[i + 1], 0, 255);
            const auto status = m.data[0] & 0xf0;
            if (status != 0xb0 && status != 0xe0 && status != 0xd0 && status != 0xa0)
                continue;
            c->controls.push_back (m);
        }
    c->sort();
    return c;
}
} // namespace MidiJson
} // namespace lm
