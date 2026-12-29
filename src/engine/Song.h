#pragma once

#include "Fifo.h"
#include "Types.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <vector>

#include <juce_core/juce_core.h>

namespace lm
{
/** The multitrack song (the SONG view): audio items laid out on a timeline per track, played
    by their own transport beside the loop grid. Items are copies of loops (dragged from the
    grid, a clip or a whole scene) or of other items; editing an item never touches its loop.

    Threading: the message thread owns the song (SongModel, src/model) and publishes an
    immutable SongSnapshot after every change. The audio thread swaps the newest snapshot in at
    its next block and hands the old one back through a FIFO; the message thread deletes it
    (collectGarbage). Nothing on the audio thread allocates, locks or frees. */

struct MidiClip;   // model/MidiClip.h

/** One recording an item plays: immutable once published, shared by items that copy it. */
struct SongTake
{
    std::vector<std::vector<float>> channels;   // 1 or 2, all the same length
    int64_t length() const noexcept { return channels.empty() ? 0 : (int64_t) channels[0].size(); }
    int numChannels() const noexcept { return (int) channels.size(); }
};

/** One item on a track. It plays [start, start + length) of the timeline from its take,
    beginning `offset` samples into the take; an item longer than its take loops it (a loop
    dragged in and stretched to repeat). Fades are linear-in-power (raised cosine). */
struct SongItem
{
    int id = 0;
    int track = 0;
    int64_t start = 0;
    int64_t length = 0;
    int64_t offset = 0;
    int64_t fadeIn = 0;
    int64_t fadeOut = 0;
    float gain = 1.0f;
    float pan = 0.0f;       // -1 left .. 1 right, before the track's own pan (a stack member's own)
    bool reverse = false;
    bool muted = false;
    int sourceScene = -1;   // the scene it was copied from (-1: unknown)
    /** A scene dropped on one lane: its loops share a stack id (0: not in a stack) and play
        as one group on that track, each with its own gain and pan. */
    int stack = 0;
    int sourceTrack = -1;   // the LOOPER track it was copied from (-1: unknown)
    /** How its source looked when it was copied (message thread only): the loop's own name, else its
        instrument's, else its track's; the track's colour; an instrument (1) or audio (0) track in
        that scene. The tracks can change after it. Empty / -1: an item from before these were kept,
        which looks its source track up. sourceSceneName: its scene's name, which its title adds when
        the loop had no name of its own (empty when it had one). */
    juce::String sourceName, sourceSceneName;
    int sourceColour = -1;
    int sourceInstrument = -1;
    /** The take already carries the effects it was heard through (a stack member, a loop printed
        through its Playback FX): it plays after the lane's rack instead of through it. */
    bool printed = false;
    /** A name of its own (a stem, a dropped file); empty: named from its clip or track. Message
        thread only: the audio thread never copies items, so this never allocates there. */
    juce::String name;
    std::shared_ptr<const SongTake> take;
    /** The MIDI the take was played from (an instrument take, docs/DESIGN.md "MIDI editing"), on the
        take's axis; its audio is this rendered. Null: an audio take, or one changed since (a bounce, a
        stem). Message thread only, like `name`. */
    std::shared_ptr<const MidiClip> midi;

    int64_t end() const noexcept { return start + length; }

    /** The take sample that plays at `local` samples into the item. */
    int64_t sourceIndex (int64_t local) const noexcept
    {
        const auto n = take != nullptr ? take->length() : 0;
        if (n <= 0)
            return 0;
        auto i = (offset + local) % n;
        if (i < 0)
            i += n;
        return reverse ? n - 1 - i : i;
    }

    /** Fade and gain at `local` samples into the item. */
    float envelope (int64_t local) const noexcept
    {
        auto g = gain;
        if (fadeIn > 0 && local < fadeIn)
            g *= curve ((double) local / (double) fadeIn);
        const auto fromEnd = length - 1 - local;
        if (fadeOut > 0 && fromEnd < fadeOut)
            g *= curve ((double) fromEnd / (double) fadeOut);
        return g;
    }

    static float curve (double x) noexcept
    {
        x = std::clamp (x, 0.0, 1.0);
        const auto s = std::sin (0.5 * 3.14159265358979323846 * x);
        return (float) (s * s);
    }
};

/** What the audio thread plays: items per track, sorted by start. Built on the message thread. */
struct SongSnapshot
{
    std::array<std::vector<SongItem>, kMaxSongTracks> tracks;   // indexed by SONG track
    int64_t end = 0;   // where the last item ends

    static std::unique_ptr<SongSnapshot> build (const std::vector<SongItem>& items)
    {
        auto s = std::make_unique<SongSnapshot>();
        for (const auto& item : items)
            if (item.track >= 0 && item.track < kMaxSongTracks && item.length > 0 && item.take != nullptr
                && item.take->length() > 0)
            {
                s->tracks[(size_t) item.track].push_back (item);
                s->end = std::max (s->end, item.end());
            }
        for (auto& t : s->tracks)
            std::stable_sort (t.begin(), t.end(), [] (const SongItem& a, const SongItem& b) { return a.start < b.start; });
        return s;
    }
};

/** The song's transport and renderer. */
class SongPlayer
{
public:
    static constexpr int kDeclickSamples = 256;

    ~SongPlayer()
    {
        delete current;
        delete next.exchange (nullptr);
        collectGarbage();
    }

    // ---- message thread
    /** Make `snapshot` the song the audio thread plays from its next block. */
    void publish (std::unique_ptr<SongSnapshot> snapshot)
    {
        collectGarbage();
        delete next.exchange (snapshot.release());   // a snapshot the audio thread never took
        published.store (true);
    }

    /** Delete snapshots the audio thread has let go of. Call from a timer. */
    void collectGarbage()
    {
        SongSnapshot* old = nullptr;
        while (garbage.pop (old))
            delete old;
    }

    /** Is a snapshot waiting? Tests: no audio thread runs. */
    void adoptForTest() { swapIn(); collectGarbage(); }

    /** The Multitrack loop region [first, last). Session-only: never saved with the project. */
    struct LoopRange
    {
        int64_t first = 0, last = 0;
        bool enabled = false;
        int64_t length() const noexcept { return last - first; }
        bool operator== (const LoopRange&) const = default;
    };

    /** Whether Play first goes back to the top: Stop at end is on, the playhead is at or past
        the last item, and no loop lies ahead of it. */
    static bool playsFromTop (int64_t position, int64_t end, bool stopAtEnd, const LoopRange& loop) noexcept
    {
        const bool loopAhead = loop.enabled && loop.length() > 0 && position < loop.last;
        return stopAtEnd && end > 0 && position >= end && ! loopAhead;
    }

    /** Where Stop and go to the beginning puts the playhead: the start of the selected items
        (-1: none selected), else of the loop region when it is on, else of the song. Pressed
        again while the playhead rests there, it is the beginning of the song. */
    static int64_t returnTarget (int64_t position, bool resting, int64_t selectedStart, const LoopRange& region) noexcept
    {
        const auto start = selectedStart >= 0 ? selectedStart
                         : region.enabled && region.length() > 0 ? std::max<int64_t> (0, region.first) : 0;
        return resting && position == start ? 0 : start;
    }

    /** Publish the loop region as one consistent triple (a seqlock: the generation is odd
        while a write is in progress). One writer only: the message thread. Never blocks. */
    void setLoop (int64_t first, int64_t last, bool enabled) noexcept
    {
        first = std::max<int64_t> (0, first);
        const auto g = loopGeneration.load (std::memory_order_relaxed);
        loopGeneration.store (g + 1, std::memory_order_relaxed);
        std::atomic_thread_fence (std::memory_order_release);
        loopFirst.store (first, std::memory_order_relaxed);
        loopLast.store (last, std::memory_order_relaxed);
        loopEnabled.store (enabled && last > first, std::memory_order_relaxed);
        loopGeneration.store (g + 2, std::memory_order_release);
    }
    /** A consistent copy of the loop region; false (out untouched) while a write is in progress.
        Wait-free: any thread, the audio thread included. */
    bool tryReadLoop (LoopRange& out) const noexcept
    {
        for (int attempt = 0; attempt < 4; ++attempt)
        {
            const auto g = loopGeneration.load (std::memory_order_acquire);
            if ((g & 1u) != 0)
                continue;
            LoopRange r;
            r.first = loopFirst.load (std::memory_order_relaxed);
            r.last = loopLast.load (std::memory_order_relaxed);
            r.enabled = loopEnabled.load (std::memory_order_relaxed);
            std::atomic_thread_fence (std::memory_order_acquire);
            if (loopGeneration.load (std::memory_order_relaxed) == g)
            {
                out = r;
                return true;
            }
        }
        return false;
    }
    /** The loop region as published. Message thread (the writer itself: always consistent). */
    LoopRange loop() const noexcept
    {
        LoopRange r;
        while (! tryReadLoop (r)) {}
        return r;
    }
    bool looping() const noexcept { return loop().enabled; }
    int64_t loopStart() const noexcept { return loop().first; }
    int64_t loopEnd() const noexcept { return loop().last; }

    /** Audio thread: the loop region this chunk plays with (refreshed at every block and chunk). */
    const LoopRange& audioLoop() const noexcept { return liveLoop; }
    /** Audio thread, at the start of each chunk: refresh the loop region and cut the chunk so
        it ends exactly at the loop end (the wrap then falls between two chunks). */
    int limitToLoop (int n) noexcept
    {
        syncLoop();
        if (! liveLoop.enabled || ! playing) return n;
        return pos < liveLoop.last ? (int) std::min<int64_t> (n, liveLoop.last - pos) : n;
    }

    // ---- any thread
    void play() noexcept { playRequest.store (true); }
    void stop() noexcept { playRequest.store (false); }
    void locate (int64_t sample) noexcept
    {
        returnRequest.store (-1);
        locateRequest.store (std::max<int64_t> (0, sample));
    }
    /** Stop, and rest the playhead at `sample` once the stop has faded out. While a take is being
        recorded the song plays on until the take has its last samples, so ask the engine to end
        the take first (Engine::stopSongRecord). A later locate wins. */
    void returnTo (int64_t sample) noexcept
    {
        locateRequest.store (-1);
        returnRequest.store (std::max<int64_t> (0, sample));
    }
    /** A returnTo the audio thread has not finished yet. */
    bool returning() const noexcept { return returnRequest.load() >= 0; }
    bool isPlaying() const noexcept { return playRequest.load (std::memory_order_relaxed); }
    int64_t position() const noexcept { return shownPosition.load (std::memory_order_relaxed); }
    /** Play until the end of the last item, then stop (false: play on through silence). */
    void setStopAtEnd (bool b) noexcept { stopAtEnd.store (b); }

    // ---- audio thread
    /** Private render engine only. Preserve the attack at sample zero without the live transport fade. */
    void startOffline() noexcept
    {
        pos = 0;
        fadeInLeft = fadeOutLeft = 0;
        playing = true;
        playRequest.store (true);
        syncLoop();
    }

    /** Start of a block: take the newest song, a locate, a play / stop. */
    void beginBlock() noexcept
    {
        swapIn();
        syncLoop();
        if (const auto at = locateRequest.exchange (-1); at >= 0)
        {
            if (playing)
                fadeOutLeft = 0;   // jump: a short fade in at the new place
            pos = at;
            fadeInLeft = kDeclickSamples;
        }
        if (auto to = returnRequest.load(); to >= 0 && ! holdOpen)
        {
            if (playing)
                playRequest.store (false);   // the fade below comes first
            else if (returnRequest.compare_exchange_strong (to, -1))
                pos = to;
        }
        const bool want = playRequest.load (std::memory_order_relaxed);
        if (want && ! playing)
        {
            playing = true;
            fadeInLeft = kDeclickSamples;
            fadeOutLeft = 0;
        }
        else if (! want && playing && fadeOutLeft == 0)
        {
            fadeOutLeft = kDeclickSamples;   // finish the fade, then stop
        }
    }

    /** Add SONG track `t`'s items for the chunk [pos, pos + n) into left / right (every item,
        printed or not: the song track's own chain applies on top). Returns whether any item
        sounded. Each item plays at its gain and pan (the pan law of the track's own pan). */
    bool renderTrack (int t, float* left, float* right, int n) const noexcept
    {
        if (! playing || current == nullptr || t < 0 || t >= kMaxSongTracks)
            return false;
        bool any = false;
        for (const auto& item : current->tracks[(size_t) t])
        {
            if (item.start >= pos + n)
                break;
            if (item.end() <= pos || item.muted)
                continue;
            const auto panL = std::min (1.0f, 1.0f - item.pan);
            const auto panR = std::min (1.0f, 1.0f + item.pan);
            const auto& take = *item.take;
            const auto* s0 = take.channels[0].data();
            const auto* s1 = take.numChannels() > 1 ? take.channels[1].data() : s0;
            const auto from = (int) std::max<int64_t> (0, item.start - pos);
            const auto to = (int) std::min<int64_t> (n, item.end() - pos);
            for (int i = from; i < to; ++i)
            {
                const auto local = pos + i - item.start;
                const auto idx = item.sourceIndex (local);
                const auto g = item.envelope (local) * declick (i);
                left[i] += s0[idx] * g * panL;
                right[i] += s1[idx] * g * panR;
            }
            any = true;
        }
        return any;
    }

    /** Smooth each track's playback across a loop wrap, before its effects. Live input and
        recorded samples stay outside this bridge. The fixed state never allocates. */
    void smoothLoopBoundary (int track, float* left, float* right, int n) noexcept
    {
        auto& state = loopTracks[(size_t) track];
        if (state.wrap != loopWrap)
        {
            state.wrap = loopWrap;
            state.fromLeft = state.lastLeft;
            state.fromRight = state.lastRight;
            state.remaining = kDeclickSamples;
        }
        for (int i = 0; i < n; ++i)
        {
            if (state.remaining > 0)
            {
                const auto old = (float) (--state.remaining) / (float) kDeclickSamples;
                left[i] += (state.fromLeft - left[i]) * old;
                right[i] += (state.fromRight - right[i]) * old;
            }
            state.lastLeft = left[i];
            state.lastRight = right[i];
        }
    }

    /** Audio thread: the song position at the start of the current chunk (a recording's punch-in). */
    int64_t audioPosition() const noexcept { return pos; }
    /** Audio thread: while true (a take is being recorded) the song plays on past its last item. */
    void setHoldOpen (bool hold) noexcept { holdOpen = hold; }

    /** End of a chunk of n samples: move the playhead. */
    void advance (int n) noexcept
    {
        if (! playing)
            return;
        fadeInLeft = std::max (0, fadeInLeft - n);
        if (fadeOutLeft > 0)
        {
            fadeOutLeft -= n;
            if (fadeOutLeft <= 0)
            {
                fadeOutLeft = 0;
                playing = false;
            }
        }
        const auto before = pos;
        pos += n;
        // Wrap only when this chunk reached the loop end from before it: a playhead started
        // past the region plays on. limitToLoop ends chunks exactly there, so nothing is skipped
        // or repeated; the modulo keeps a caller that did not split continuous all the same.
        const auto& lp = liveLoop;
        // A stop whose fade ends on the loop end wraps too, so the next Play stays in the loop.
        if (lp.enabled && lp.length() > 0 && before < lp.last && pos >= lp.last)
        {
            pos = lp.first + (pos - lp.last) % lp.length();
            ++loopWrap;
        }
        const bool insideLoop = lp.enabled && pos < lp.last;
        if (! insideLoop && ! holdOpen && stopAtEnd.load (std::memory_order_relaxed) && current != nullptr && pos >= current->end && fadeOutLeft == 0)
        {
            playRequest.store (false, std::memory_order_relaxed);
            playing = false;
        }
        shownPosition.store (pos, std::memory_order_relaxed);
    }

    /** End of a block: publish the playhead for the UI. */
    void endBlock() noexcept { shownPosition.store (pos, std::memory_order_relaxed); }

    bool audioPlaying() const noexcept { return playing; }

private:
    void swapIn() noexcept
    {
        if (garbage.getFreeSpace() == 0)
            return;   // the message thread is behind: keep the current song one more block
        if (auto* fresh = next.exchange (nullptr))
        {
            if (current != nullptr)
                garbage.push (current);
            current = fresh;
        }
    }

    float declick (int i) const noexcept
    {
        float g = 1.0f;
        if (fadeInLeft > 0)
            g *= 1.0f - (float) std::max (0, fadeInLeft - i) / (float) kDeclickSamples;
        if (fadeOutLeft > 0)
            g *= (float) std::max (0, fadeOutLeft - i) / (float) kDeclickSamples;
        return g;
    }

    void syncLoop() noexcept
    {
        LoopRange r;
        if (tryReadLoop (r))
            liveLoop = r;   // mid-write: keep the previous region for one more chunk
    }

    std::atomic<uint32_t> loopGeneration { 0 };
    std::atomic<bool> loopEnabled { false };
    std::atomic<int64_t> loopFirst { 0 }, loopLast { 0 };
    LoopRange liveLoop;   // audio thread
    struct LoopTrack
    {
        uint64_t wrap = 0;
        int remaining = 0;
        float lastLeft = 0.0f, lastRight = 0.0f, fromLeft = 0.0f, fromRight = 0.0f;
    };
    uint64_t loopWrap = 0;
    std::array<LoopTrack, kMaxSongTracks> loopTracks {};
    std::atomic<SongSnapshot*> next { nullptr };
    SpscFifo<SongSnapshot*, 64> garbage;
    std::atomic<bool> playRequest { false }, stopAtEnd { true }, published { false };
    std::atomic<int64_t> locateRequest { -1 }, returnRequest { -1 }, shownPosition { 0 };

    // audio thread
    SongSnapshot* current = nullptr;
    int64_t pos = 0;
    bool playing = false;
    bool holdOpen = false;
    int fadeInLeft = 0, fadeOutLeft = 0;
};
} // namespace lm
