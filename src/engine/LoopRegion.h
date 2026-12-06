#pragma once

#include "Engine.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <cmath>
#include <memory>
#include <utility>
#include <vector>

namespace lm
{
/** A loop-region fix for one clip, relative to the clip as it was when the editor opened.

    The order is: cut the region [trimStart, length - trimEnd) out of the recording,
    crossfade its seam (where the take's end joins its start), then rotate it by `slip`.
    Slip moves the audio inside the loop without changing its length, so it is allowed on
    every clip. Trimming changes the loop length, so only the clip that set its scene's loop
    (free mode) may trim, and the scene's other clips are re-cut with it. */
struct LoopRegionEdit
{
    int64_t slip = 0;       // samples; > 0 plays the audio later in the loop
    int64_t trimStart = 0;  // samples cut from the start of the recording
    int64_t trimEnd = 0;    // samples cut from its end
    int64_t seamFade = 0;   // loop-point crossfade length in samples

    bool trims() const noexcept { return trimStart != 0 || trimEnd != 0; }
    bool operator== (const LoopRegionEdit&) const = default;
};

namespace LoopRegion
{
    constexpr double kMaxSeamFadeSeconds = 0.05;
    constexpr double kMinLoopSeconds = 0.1;      // trimming never makes a loop shorter
    constexpr double kRecutJoinSeconds = 0.002;  // declick where a re-cut drops audio inside a clip

    inline int64_t wrap (int64_t v, int64_t len) noexcept
    {
        if (len <= 0)
            return 0;
        auto r = v % len;
        return r < 0 ? r + len : r;
    }

    /** Raised-cosine fade-in gain for sample i of n (the fade-out is 1 - this). */
    inline float fadeIn (int64_t i, int64_t n) noexcept
    {
        const auto s = std::sin (0.5 * juce::MathConstants<double>::pi * ((double) i + 0.5) / (double) n);
        return (float) (s * s);
    }

    /** One stretch of the source that plays as part of the loop: samples [start, end). */
    struct Window
    {
        int64_t start = 0, end = 0;
        int64_t length() const noexcept { return end - start; }
    };

    /** Writes the windows back to back into dst (the sum of their lengths) and crossfades
        every join where the source is not continuous (window 0 follows the last one: the
        loop seam) over `fade` samples:
          - with the audio that followed the previous window, when the source has it
            (post-roll): the join is then exactly as continuous as the recording;
          - else with the audio before the next window (pre-roll);
          - else (no extra audio) a fade out / fade in of fade/2 each side, which removes
            the click at the cost of a short dip. */
    inline void renderWindows (const float* src, int64_t srcLen, const Window* windows, int count,
                               int64_t fade, float* dst)
    {
        std::vector<int64_t> offsets ((size_t) count + 1, 0);
        for (int j = 0; j < count; ++j)
        {
            const auto& w = windows[j];
            for (int64_t i = 0; i < w.length(); ++i)
            {
                const auto p = w.start + i;
                dst[offsets[(size_t) j] + i] = p >= 0 && p < srcLen ? src[p] : 0.0f;
            }
            offsets[(size_t) j + 1] = offsets[(size_t) j] + w.length();
        }
        if (fade <= 0 || count <= 0)
            return;

        auto at = [src, srcLen] (int64_t p) { return p >= 0 && p < srcLen ? src[p] : 0.0f; };
        for (int j = 0; j < count; ++j)
        {
            const auto prev = (j + count - 1) % count;
            const auto& before = windows[prev];
            const auto& next = windows[j];
            if (before.end == next.start && count > 1)
                continue;   // continuous in the source: nothing to hide
            const auto f = std::min ({ fade, next.length() / 2, before.length() / 2 });
            if (f <= 0)
                continue;
            const auto head = offsets[(size_t) j];
            const auto tail = offsets[(size_t) prev] + before.length();
            if (before.end + f <= srcLen)
            {
                for (int64_t i = 0; i < f; ++i)
                {
                    const auto g = fadeIn (i, f);
                    dst[head + i] = at (next.start + i) * g + at (before.end + i) * (1.0f - g);
                }
            }
            else if (next.start >= f)
            {
                for (int64_t i = 0; i < f; ++i)
                {
                    const auto g = fadeIn (i, f);
                    dst[tail - f + i] = at (before.end - f + i) * (1.0f - g) + at (next.start - f + i) * g;
                }
            }
            else
            {
                const auto half = std::max<int64_t> (1, f / 2);
                for (int64_t i = 0; i < half; ++i)
                {
                    dst[tail - half + i] *= 1.0f - fadeIn (i, half);
                    dst[head + i] *= fadeIn (i, half);
                }
            }
        }
    }

    /** Length of the loop an edit makes from a source of `sourceLength` samples. */
    inline int64_t editedLength (int64_t sourceLength, const LoopRegionEdit& e) noexcept
    {
        return sourceLength - e.trimStart - e.trimEnd;
    }

    /** One channel of the edited clip: dst holds editedLength() samples. */
    inline void renderEdit (const float* src, int64_t srcLen, const LoopRegionEdit& e, float* dst)
    {
        const auto len = editedLength (srcLen, e);
        if (len <= 0)
            return;
        const Window w { e.trimStart, srcLen - e.trimEnd };
        renderWindows (src, srcLen, &w, 1, std::min (e.seamFade, len / 2), dst);
        const auto shift = wrap (e.slip, len);
        if (shift != 0)
            std::rotate (dst, dst + (len - shift), dst + len);   // dst[i] = content[i - slip]
    }

    /** Windows that re-cut a phase-locked clip of `sourceLength` (k loops of the scene's old
        length L) to k loops of the trimmed length: the same part of every loop is kept. */
    inline std::vector<Window> recutWindows (int64_t sourceLength, int64_t sceneLength, const LoopRegionEdit& e)
    {
        const auto k = std::max<int64_t> (1, (int64_t) std::llround ((double) sourceLength / (double) std::max<int64_t> (1, sceneLength)));
        std::vector<Window> windows;
        for (int64_t j = 0; j < k; ++j)
            windows.push_back ({ j * sceneLength + e.trimStart, (j + 1) * sceneLength - e.trimEnd });
        return windows;
    }

    /** Index of the zero crossing nearest to `index` within `radius` samples (in the
        direction of `direction` only when it is not 0), or `index` when there is none. A
        crossing at i means x[i - 1] and x[i] differ in sign (or x[i] is 0). */
    inline int64_t nearestZeroCrossing (const float* x, int64_t len, int64_t index, int64_t radius, int direction = 0)
    {
        auto crossing = [x, len] (int64_t i)
        {
            if (i <= 0 || i >= len)
                return i == 0 || i == len;
            return x[i] == 0.0f || (x[i - 1] < 0.0f) != (x[i] < 0.0f);
        };
        for (int64_t d = 0; d <= radius; ++d)
        {
            if (direction >= 0 && index + d <= len && crossing (index + d))
                return index + d;
            if (direction <= 0 && index - d >= 0 && crossing (index - d))
                return index - d;
        }
        return index;
    }

    /** FX changes of the source, moved with the audio: points inside the kept windows go
        to their new place (then rotated by slip), and the rack state at the new loop start
        becomes the first point. */
    inline void remapFxAutomation (const FxAutomation& source, const std::vector<Window>& windows, int64_t slip,
                                   FxAutomation& out)
    {
        out.count = 0;
        const auto count = std::clamp (source.count, 0, kMaxFxAutomationPoints);
        if (count == 0 || windows.empty())
            return;

        int64_t total = 0;
        for (const auto& w : windows)
            total += w.length();
        if (total <= 0)
            return;
        const auto shift = wrap (slip, total);

        auto stateAt = [&source, count] (int64_t p) -> const FxState&
        {
            int found = count - 1;   // before the first point: the loop wraps to the last one
            for (int i = 0; i < count; ++i)
                if (source.points[(size_t) i].sample <= p)
                    found = i;
            return source.points[(size_t) found].state;
        };

        std::vector<std::pair<int64_t, const FxState*>> mapped;   // new position, state from there on
        int64_t offset = 0;
        for (const auto& w : windows)
        {
            // every window starts with the state the source had at its start
            mapped.push_back ({ wrap (offset + shift, total), &stateAt (w.start) });
            for (int i = 0; i < count; ++i)
            {
                const auto p = source.points[(size_t) i].sample;
                if (p > w.start && p < w.end)
                    mapped.push_back ({ wrap (offset + (p - w.start) + shift, total), &source.points[(size_t) i].state });
            }
            offset += w.length();
        }
        std::stable_sort (mapped.begin(), mapped.end(),
                          [] (const auto& a, const auto& b) { return a.first < b.first; });

        // the state at new position 0 is the one at the source position that now plays there
        const auto first = wrap (-shift, total);
        int64_t sourceFirst = windows.front().start;
        offset = 0;
        for (const auto& w : windows)
        {
            if (first < offset + w.length())
            {
                sourceFirst = w.start + (first - offset);
                break;
            }
            offset += w.length();
        }

        auto append = [&out] (int64_t sample, const FxState& state)
        {
            if (out.count > 0)
            {
                auto& last = out.points[(size_t) (out.count - 1)];
                if (last.state == state)
                    return;
                if (last.sample == sample)
                {
                    last.state = state;
                    return;
                }
            }
            if (out.count < kMaxFxAutomationPoints)
                out.points[(size_t) out.count++] = { sample, state };
        };
        append (0, stateAt (sourceFirst));
        for (const auto& [sample, state] : mapped)
            append (sample, *state);
    }
} // namespace LoopRegion

/** Message-thread side of the loop-region editor for one clip.

    begin() copies the clip (and, when it may trim its scene's loop, the scene's other
    clips) as they are now. apply() renders an edit from those copies into new buffers and
    posts them; the engine swaps them in with a short crossfade. All applies of one session
    form one undo step: undo/redo (keyboard, board) swaps the originals back and forth, and
    revert() (Cancel) puts them back for good. The edited audio is the clip's audio from
    then on, so a saved project simply stores it. */
class LoopRegionSession
{
public:
    struct Clip
    {
        int track = -1;
        const ClipBuffer* audio = nullptr;   // identity only: the engine owns it
        uint64_t gen = 0;
        int64_t length = 0;
        double exactLength = 0.0;
        int channels = 1;
        int layerCount = 1;
        bool legacyPrintedFx = false;
        std::vector<std::vector<float>> data;
        std::unique_ptr<FxAutomation> automation;
    };

    bool begin (Engine& engine, int track, int scene, juce::String& error)
    {
        *this = LoopRegionSession();
        ClipSnapshot snap;
        if (! engine.readClip (track, scene, snap)
             || (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
             || engine.slotStatus (track, scene).capturing.load())
        {
            error = "Only a playing or stopped loop can be fixed (not while it records or overdubs).";
            return false;
        }

        const auto& ts = engine.transport();
        sessionTrack = track;
        sessionScene = scene;
        rate = engine.getSampleRate();
        freeMode = ts.mode.load() == (int) LoopMode::Free;
        sceneLoop = freeMode ? ts.sceneLength[(size_t) scene].load() : 0;
        sceneTempo = freeMode ? ts.sceneBpm[(size_t) scene].load() : ts.bpm.load();
        copy (snap, track, mainClip);

        // Trim: only the loop that set the scene's length L. A phase-locked clip is k * L.
        trimNote = {};
        if (! freeMode)
            trimNote = "Trim needs free mode: in tempo mode loops follow the tempo grid.";
        else if (sceneLoop <= 0 || mainClip.length != sceneLoop)
            trimNote = "Phase-locked loop (" + juce::String ((double) mainClip.length / (double) std::max<int64_t> (1, sceneLoop), 0)
                       + " x the scene loop): its length stays a whole number of scene loops. Only slip and the seam apply.";
        else
        {
            const auto master = ts.sceneMasterTrack[(size_t) scene].load();
            ClipSnapshot m;
            if (master >= 0 && master != track && engine.readClip (master, scene, m) && m.length == sceneLoop
                 && (m.state == ClipState::Playing || m.state == ClipState::Stopped || m.state == ClipState::Overdubbing))
                trimNote = "Only the scene's first loop (track " + juce::String (master + 1)
                           + ") can trim the scene loop. This loop can slip.";
        }

        if (trimNote.isEmpty())
        {
            for (int t = 0; t < ts.numTracks.load() && t < kMaxTracks; ++t)
            {
                if (t == track)
                    continue;
                const auto state = engine.slotStatus (t, scene).getState();
                if (state == ClipState::Empty)
                    continue;
                ClipSnapshot other;
                if (state == ClipState::ArmedRecord || state == ClipState::Recording || state == ClipState::Overdubbing
                     || engine.slotStatus (t, scene).capturing.load() || ! engine.readClip (t, scene, other)
                     || (other.state != ClipState::Playing && other.state != ClipState::Stopped))
                {
                    trimNote = "Another loop in this scene is recording or overdubbing: trim is off until it is done.";
                    others.clear();
                    break;
                }
                others.emplace_back();
                copy (other, t, others.back());
            }
        }
        open = true;
        return true;
    }

    bool isOpen() const noexcept               { return open; }
    int track() const noexcept                 { return sessionTrack; }
    int scene() const noexcept                 { return sessionScene; }
    uint64_t id() const noexcept               { return sessionId; }
    double sampleRate() const noexcept         { return rate; }
    const Clip& clip() const noexcept          { return mainClip; }
    int64_t sourceLength() const noexcept      { return mainClip.length; }
    int64_t sceneLength() const noexcept       { return sceneLoop; }
    double sceneBpm() const noexcept           { return sceneTempo; }
    bool canTrim() const noexcept              { return open && trimNote.isEmpty(); }
    const juce::String& trimUnavailableReason() const noexcept { return trimNote; }
    /** Other clips of the scene a trim re-cuts. */
    int otherClipCount() const noexcept        { return (int) others.size(); }
    /** Trims re-cut the other clips: the caller must have warned about it (setRecutOthers). */
    void setRecutOthers (bool allowed) noexcept { recutAllowed = allowed; }
    bool recutOthers() const noexcept          { return recutAllowed; }
    bool hasPosted() const noexcept            { return posted; }
    const ClipBuffer* lastPostedAudio() const noexcept { return lastPosted; }
    const LoopRegionEdit& appliedEdit() const noexcept { return applied; }

    int64_t minLength() const noexcept
    {
        return std::min (mainClip.length, std::max<int64_t> (1, (int64_t) std::llround (LoopRegion::kMinLoopSeconds * rate)));
    }

    /** Clamp an edit to what this clip allows. */
    LoopRegionEdit constrain (LoopRegionEdit e) const noexcept
    {
        const bool mayTrim = canTrim() && (others.empty() || recutAllowed);
        if (! mayTrim)
            e.trimStart = e.trimEnd = 0;
        const auto room = std::max<int64_t> (0, mainClip.length - minLength());
        e.trimStart = std::clamp<int64_t> (e.trimStart, 0, room);
        e.trimEnd = std::clamp<int64_t> (e.trimEnd, 0, room - e.trimStart);
        const auto len = LoopRegion::editedLength (mainClip.length, e);
        e.seamFade = std::clamp<int64_t> (e.seamFade, 0, std::min<int64_t> (len / 2, (int64_t) std::llround (LoopRegion::kMaxSeamFadeSeconds * rate)));
        e.slip = LoopRegion::wrap (e.slip, len);
        if (e.slip > len / 2)
            e.slip -= len;   // the shortest way round
        return e;
    }

    /** The edited loop of a mono signal (the mix, for display): linear, so it matches the
        mix of the edited channels. */
    std::vector<float> preview (const std::vector<float>& mono, const LoopRegionEdit& edit) const
    {
        const auto e = constrain (edit);
        std::vector<float> out ((size_t) std::max<int64_t> (0, LoopRegion::editedLength ((int64_t) mono.size(), e)));
        if (! out.empty())
            LoopRegion::renderEdit (mono.data(), (int64_t) mono.size(), e, out.data());
        return out;
    }

    /** The clip's channels mixed to mono, as recorded. */
    std::vector<float> sourceMono() const
    {
        std::vector<float> mono ((size_t) mainClip.length, 0.0f);
        const auto gain = 1.0f / (float) std::max<size_t> (1, mainClip.data.size());
        for (const auto& ch : mainClip.data)
            for (size_t i = 0; i < mono.size(); ++i)
                mono[i] += ch[i] * gain;
        return mono;
    }

    /** Render `edit` and post it. False when the engine queue is full or memory ran out;
        the engine itself refuses (TransportStatus::regionRejects) if the clip changed. */
    bool apply (Engine& engine, const LoopRegionEdit& edit, juce::String& error)
    {
        if (! open)
            return false;
        const auto e = constrain (edit);
        const bool trims = e.trims();
        refreshExpected (engine);

        struct Built { const Clip* clip; ClipBuffer* a; ClipBuffer* b; int64_t length; double exact; };
        std::vector<Built> built;
        auto cleanup = [&built]
        {
            for (auto& b : built) { delete b.a; delete b.b; }
            built.clear();
        };

        try
        {
            const auto len = LoopRegion::editedLength (mainClip.length, e);
            auto* a = new ClipBuffer (mainClip.channels, len);
            built.push_back ({ &mainClip, a, nullptr, len, trims ? (double) len : mainClip.exactLength });
            built.back().b = new ClipBuffer (mainClip.channels, len);
            for (int c = 0; c < mainClip.channels; ++c)
                LoopRegion::renderEdit (mainClip.data[(size_t) c].data(), mainClip.length, e, a->channel (c));
            const std::vector<LoopRegion::Window> windows { { e.trimStart, mainClip.length - e.trimEnd } };
            finishBuffers (mainClip, windows, e.slip, *a, *built.back().b);

            if (trims || othersTouched)
            {
                const auto joinFade = trims ? std::max (e.seamFade, (int64_t) std::llround (LoopRegion::kRecutJoinSeconds * rate)) : 0;
                for (const auto& o : others)
                {
                    const auto windows2 = LoopRegion::recutWindows (o.length, sceneLoop, e);
                    int64_t total = 0;
                    for (const auto& w : windows2)
                        total += w.length();
                    auto* oa = new ClipBuffer (o.channels, total);
                    built.push_back ({ &o, oa, nullptr, total, (double) total });
                    built.back().b = new ClipBuffer (o.channels, total);
                    for (int c = 0; c < o.channels; ++c)
                        LoopRegion::renderWindows (o.data[(size_t) c].data(), o.length, windows2.data(), (int) windows2.size(),
                                                   joinFade, oa->channel (c));
                    finishBuffers (o, windows2, 0, *oa, *built.back().b);
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            cleanup();
            error = "Not enough memory to build the edited loop.";
            return false;
        }

        bool first = true;
        for (size_t i = 0; i < built.size(); ++i)
        {
            auto& b = built[i];
            Command cmd;
            cmd.type = Command::Type::RegionEdit;
            cmd.track = b.clip->track;
            cmd.scene = sessionScene;
            cmd.a = b.a;
            cmd.b = b.b;
            cmd.i64 = b.length;
            cmd.value = b.exact;
            cmd.expected = const_cast<ClipBuffer*> (b.clip->audio);
            cmd.gen = b.clip->gen;
            cmd.layerCount = (int) (uint32_t) sessionId;
            cmd.flag = first;
            if (! engine.post (cmd))
            {
                // the ones already posted belong to the engine now
                built.erase (built.begin(), built.begin() + (std::ptrdiff_t) i);
                cleanup();
                error = "The engine is busy - try again.";
                return false;
            }
            first = false;
            if (b.clip == &mainClip)
                lastPosted = b.a;
        }
        built.clear();

        if (trims || sceneTouched)
        {
            Command scene;
            scene.type = Command::Type::RegionScene;
            scene.scene = sessionScene;
            scene.i64 = LoopRegion::editedLength (mainClip.length, e);
            scene.value = sceneTempo * (double) sceneLoop / (double) std::max<int64_t> (1, scene.i64);  // same bars
            scene.layerCount = (int) (uint32_t) sessionId;
            engine.post (scene);
            sceneTouched = true;
        }
        othersTouched = othersTouched || (trims && ! others.empty());
        posted = true;
        applied = e;
        return true;
    }

    /** Cancel: the engine puts the clips back as they were when the session began. */
    void revert (Engine& engine)
    {
        if (! posted)
            return;
        Command cmd;
        cmd.type = Command::Type::RegionRevert;
        cmd.layerCount = (int) (uint32_t) sessionId;
        engine.post (cmd);
        posted = false;
        applied = {};
    }

    /** The new loop's bpm when an edit trims the scene loop (same number of bars). */
    double bpmFor (const LoopRegionEdit& e) const noexcept
    {
        const auto len = LoopRegion::editedLength (mainClip.length, e);
        return sceneLoop > 0 && len > 0 ? sceneTempo * (double) sceneLoop / (double) len : sceneTempo;
    }

private:
    static uint64_t nextSessionId() noexcept
    {
        static uint32_t counter = 0;
        if (++counter == 0)
            counter = 1;
        return counter;
    }

    void copy (const ClipSnapshot& snap, int t, Clip& out)
    {
        out.track = t;
        out.audio = snap.audio;
        out.gen = snap.gen;
        out.length = snap.length;
        out.exactLength = snap.exactLength;
        out.channels = std::clamp (snap.channels, 1, 2);
        out.layerCount = snap.layerCount;
        out.legacyPrintedFx = snap.audio->legacyPrintedFx;
        out.automation = std::make_unique<FxAutomation> (snap.audio->fxAutomation);
        out.data.assign ((size_t) out.channels, {});
        for (int c = 0; c < out.channels; ++c)
            out.data[(size_t) c].assign (snap.audio->channel (c), snap.audio->channel (c) + snap.length);
    }

    void finishBuffers (const Clip& c, const std::vector<LoopRegion::Window>& windows, int64_t slip,
                        ClipBuffer& a, ClipBuffer& b) const
    {
        a.legacyPrintedFx = b.legacyPrintedFx = c.legacyPrintedFx;
        LoopRegion::remapFxAutomation (*c.automation, windows, slip, a.fxAutomation);
        b.fxAutomation = a.fxAutomation;
    }

    /** A clip still holding its source (nothing changed it, or our edit was undone) may
        have a newer gen: take it, so the engine accepts the first edit of a new record. */
    void refreshExpected (Engine& engine)
    {
        auto refresh = [this, &engine] (Clip& c)
        {
            const auto& st = engine.slotStatus (c.track, sessionScene);
            ClipSnapshot now;
            if (engine.readClip (c.track, sessionScene, now) && now.audio == c.audio && now.length == c.length
                 && now.layerCount == c.layerCount && ! st.capturing.load()
                 && (now.state == ClipState::Playing || now.state == ClipState::Stopped))
                c.gen = now.gen;
        };
        refresh (mainClip);
        for (auto& o : others)
            refresh (o);
    }

    bool open = false, freeMode = false, posted = false, recutAllowed = false;
    bool othersTouched = false, sceneTouched = false;
    int sessionTrack = -1, sessionScene = -1;
    uint64_t sessionId = nextSessionId();
    double rate = 48000.0;
    int64_t sceneLoop = 0;
    double sceneTempo = 120.0;
    Clip mainClip;
    std::vector<Clip> others;
    juce::String trimNote;
    const ClipBuffer* lastPosted = nullptr;
    LoopRegionEdit applied;
};
} // namespace lm
