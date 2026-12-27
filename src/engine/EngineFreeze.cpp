// Frozen replay: a replayed loop plays a wet render of itself instead of running its replay
// rack live. See EngineConfig::freezeReplay.
//
// Audio thread (renderFrozenReplay): tracks the key of the playing loop (clip buffer, edit
// generation, length, scene, layer gain, tempo and the rack state it replays). Once the key
// has been still for freezeIdleSeconds it posts a FreezeRequest. When a render with the same
// key arrives it crossfades from the live rack to the render (50 ms) and stops running the
// rack. Any key change (a knob, an overdub, an undo, a region edit, a tempo change) makes the
// render stale: it crossfades back to the live rack (reset first: its history is old) over
// 200 ms, and the render is retired once silent.
//
// Message thread (serviceFreeze): checks each request against the published clip status,
// copies the dry loop and its replay automation, and hands the job to the worker thread
// (or renders it at once when EngineConfig::asyncFreeze is off). The worker renders through
// its own MixerFxPlayback: freezePreRollSeconds of loop passes, so tails wrap the seam as in
// live replay, then the kept pass. Tempo-synced effects get the same host tempo. LFOs keep
// the phase of that one pass (a loop of modulation repeats).
//
// Tracks with replay plugin inserts are never frozen: a plugin's state is not part of the
// key, and running a second copy of an arbitrary plugin off the audio thread is not safe.
// Their loops always replay live (a third offline plugin instance per slot was rejected: it
// doubles plugin memory and cannot follow the editor's state).

#include "Engine.h"
#include "NamModel.h"

#include <algorithm>

namespace lm
{
class Engine::FreezeWorker final : public juce::Thread
{
public:
    explicit FreezeWorker (Engine& e) : juce::Thread ("LoopMind loop freeze"), engine (e) {}
    ~FreezeWorker() override { stopThread (10000); }

    bool busy() const noexcept { return working.load (std::memory_order_acquire); }

    /** Message thread, only while not busy. */
    void start (std::unique_ptr<FreezeJob> j, std::unique_ptr<MixerFxPlayback> r, double seconds)
    {
        job = std::move (j);
        rack = std::move (r);
        preRoll = seconds;
        working.store (true, std::memory_order_release);
        notify();
    }

    /** Message thread, only while not busy. */
    std::unique_ptr<MixerFxPlayback> takeRack() { return std::move (rack); }

    void run() override
    {
        while (! threadShouldExit())
        {
            if (working.load (std::memory_order_acquire) && job != nullptr && rack != nullptr)
            {
                auto* frozen = renderFreezeChecked (*rack, *job, preRoll, this);
                engine.publishFrozen (job->request.track, frozen);
                job.reset();
                working.store (false, std::memory_order_release);
            }
            wait (50);
        }
    }

private:
    Engine& engine;
    std::unique_ptr<FreezeJob> job;
    std::unique_ptr<MixerFxPlayback> rack;
    double preRoll = EngineConfig {}.freezePreRollSeconds;
    std::atomic<bool> working { false };
};

void Engine::FreezeWorkerDeleter::operator() (FreezeWorker* worker) const noexcept
{
    delete worker;
}

namespace
{
    bool anyEffectOn (const FxState& state) noexcept
    {
        for (int i = 0; i < state.count; ++i)
            if (! state.slots[(size_t) i].bypassed)
                return true;
        return false;
    }

    constexpr double kFreezeFadeInSeconds = 0.05;    // live rack -> render (they match)
    constexpr double kFreezeFadeOutSeconds = 0.2;    // render -> restarted live rack
}

bool Engine::isReplayFrozen (int track) const noexcept
{
    return track >= 0 && track < kMaxTracks && freezes[(size_t) track].frozen.load (std::memory_order_relaxed);
}

bool Engine::frozenMatches (const FrozenLoop& f, const TrackFreeze& z) const noexcept
{
    return f.audio == z.audio && f.gen == z.gen && f.length == z.length && f.scene == z.scene
           && f.gain == z.gain && f.fxVersion == z.fxVersion && f.bpm == z.bpm && f.rate == sampleRate;
}

bool Engine::retireFrozen (FrozenLoop*& f) noexcept
{
    if (f == nullptr)
        return true;
    if (! frozenGarbage.push (f))
        return false;   // the message thread is behind: keep it and try again next block
    f = nullptr;
    return true;
}

void Engine::dropFreeze (int track) noexcept
{
    auto& z = freezes[(size_t) track];
    if (z.active == nullptr && z.next == nullptr && z.audio == nullptr
        && z.ready.load (std::memory_order_relaxed) == nullptr)
        return;
    if (z.next == nullptr)
        z.next = z.ready.exchange (nullptr, std::memory_order_acq_rel);
    retireFrozen (z.active);
    retireFrozen (z.next);
    z.audio = nullptr;
    z.scene = -1;
    z.requested = false;
    z.mix = 0.0f;
    z.liveStale = false;   // the replay rack restarts from silence when the loop plays again
    z.frozen.store (false, std::memory_order_relaxed);
}

bool Engine::renderFrozenReplay (int track, int scene, int playingCount, const FxAutomation* motion,
                                 float* left, float* right, int n) noexcept
{
    if (! config.freezeReplay)
        return false;

    auto& z = freezes[(size_t) track];
    auto& c = slot (track, scene);
    auto* replay = static_cast<MixerFxPlayback*> (replayChains[(size_t) track].active);

    // 1. The key of what live replay plays right now.
    const bool automated = motion != nullptr && motion->count > 0;
    const auto state = automated ? FxState {} : trackFxState (track);
    if (! (state == z.state))
    {
        z.state = state;
        ++z.fxVersion;
        z.changedAt = clock;
        z.requested = false;
    }
    const auto gain = c.averageLevel();
    if (c.audio != z.audio || c.gen != z.gen || c.length != z.length || scene != z.scene || gain != z.gain
        || bpm != z.bpm || automated != z.automated)
    {
        z.audio = c.audio;
        z.gen = c.gen;
        z.length = c.length;
        z.scene = scene;
        z.gain = gain;
        z.bpm = bpm;
        z.automated = automated;
        z.changedAt = clock;
        z.requested = false;
    }

    // 2. Take a finished render; swap renders only while the frozen side is silent.
    if (z.next == nullptr)
        z.next = z.ready.exchange (nullptr, std::memory_order_acq_rel);
    if (z.next != nullptr && ! frozenMatches (*z.next, z))
        retireFrozen (z.next);
    bool valid = z.active != nullptr && frozenMatches (*z.active, z);
    if (z.next != nullptr)
    {
        if (valid)
            retireFrozen (z.next);
        else if ((z.active == nullptr || z.mix == 0.0f) && retireFrozen (z.active))
        {
            z.active = z.next;
            z.next = nullptr;
            valid = true;
        }
    }
    if (! valid && z.active != nullptr && z.mix == 0.0f)
        retireFrozen (z.active);

    // 3. Ask for a render once the key has been still for a moment.
    const bool canFreeze = (automated || anyEffectOn (state)) && replay != nullptr
                           && activeInserts (replayInserts[(size_t) track]) == nullptr
                           && playingCount == 1 && c.state == ClipState::Playing && c.regionFadeLeft == 0
                           && ! loopFading[(size_t) track] && ! c.wrapPending   // (its start is still read from past its end)
                           && c.audio != nullptr && ! c.audio->printedFx;
    const auto idle = (int64_t) (config.freezeIdleSeconds * sampleRate);
    // One request per key: the clip status the message thread checks it against is published
    // at the end of this block, so it only fails when the key has changed (and is re-posted).
    if (canFreeze && ! valid && z.next == nullptr && ! z.requested && clock - z.changedAt >= idle)
    {
        FreezeRequest request;
        request.track = track;
        request.scene = scene;
        request.audio = c.audio;
        request.gen = c.gen;
        request.length = c.length;
        request.gain = gain;
        request.fxVersion = z.fxVersion;
        request.bpm = bpm;
        request.rate = sampleRate;
        request.automated = automated;
        request.state = state;
        z.requested = freezeRequests.push (request);   // a full queue: try again next block
    }

    // 4. Play: live rack, render, or a crossfade between them.
    const bool use = valid && canFreeze && std::abs (c.playbackGain.current - gain) <= 1.0e-6f;
    const auto target = use ? 1.0f : 0.0f;
    if (z.mix == 0.0f && target == 0.0f)
    {
        if (z.liveStale && replay != nullptr)
            replay->setState ({});
        z.liveStale = false;
        z.frozen.store (false, std::memory_order_relaxed);
        return false;
    }

    const auto* phase = scratchReplayPhase.data();
    if (z.mix == 1.0f && target == 1.0f)
    {
        const auto* fl = z.active->left.data();
        const auto* fr = z.active->right.data();
        for (int i = 0; i < n; ++i)
        {
            const auto idx = (size_t) phase[i];
            left[i] = fl[idx];
            right[i] = fr[idx];
        }
        z.liveStale = true;   // the rack did not run: its history is old
        z.frozen.store (true, std::memory_order_relaxed);
        return true;
    }

    if (z.liveStale && replay != nullptr)
    {
        replay->setState ({});   // restart from silence (the render carries the tail meanwhile)
        z.liveStale = false;
    }
    renderReplayFx (track, scene, motion, left, right, n);

    const auto step = target > z.mix ? (float) (1.0 / (kFreezeFadeInSeconds * sampleRate))
                                     : -(float) (1.0 / (kFreezeFadeOutSeconds * sampleRate));
    const auto* f = z.active;
    for (int i = 0; i < n; ++i)
    {
        z.mix = std::clamp (z.mix + step, 0.0f, 1.0f);
        const auto idx = phase[i];
        const bool inside = f != nullptr && idx >= 0 && idx < f->length;
        const auto fl = inside ? f->left[(size_t) idx] : 0.0f;
        const auto fr = inside ? f->right[(size_t) idx] : 0.0f;
        left[i] += (fl - left[i]) * z.mix;
        right[i] += (fr - right[i]) * z.mix;
    }
    z.frozen.store (z.mix >= 1.0f, std::memory_order_relaxed);
    return true;
}

//==============================================================================
Engine::FrozenLoop* Engine::renderFreeze (MixerFxPlayback& rack, const FreezeJob& job, double preRollSeconds)
{
    return renderFreezeChecked (rack, job, preRollSeconds, nullptr);
}

Engine::FrozenLoop* Engine::renderFreezeChecked (MixerFxPlayback& rack, const FreezeJob& job, double preRollSeconds,
                                                 const juce::Thread* thread)
{
    const auto& r = job.request;
    const auto length = r.length;
    if (length <= 0 || (int64_t) job.dryLeft.size() < length)
        return nullptr;

    auto frozen = std::make_unique<FrozenLoop>();
    frozen->audio = r.audio;
    frozen->gen = r.gen;
    frozen->length = length;
    frozen->scene = r.scene;
    frozen->gain = r.gain;
    frozen->fxVersion = r.fxVersion;
    frozen->bpm = r.bpm;
    frozen->rate = r.rate;
    frozen->left.assign ((size_t) length, 0.0f);
    frozen->right.assign ((size_t) length, 0.0f);

    // as live replay: the rack starts from silence and follows the host tempo
    rack.setState ({});
    rack.setHostTempo (r.bpm);
    if (job.inserts != nullptr)
        job.inserts->setHostTempo (r.bpm);
    const auto preRoll = std::max<int64_t> (1, (int64_t) std::ceil (preRollSeconds * r.rate / (double) length));
    const auto* dryRight = job.channels > 1 && (int64_t) job.dryRight.size() >= length ? job.dryRight.data() : job.dryLeft.data();
    const auto* points = job.points.data();
    const auto pointCount = (int) job.points.size();
    std::array<float, kChunk> l {}, rr {};

    for (int64_t pass = 0; pass <= preRoll; ++pass)
    {
        if (thread != nullptr && thread->threadShouldExit())
            return nullptr;
        for (int64_t start = 0; start < length; start += kChunk)
        {
            const auto n = (int) std::min<int64_t> (kChunk, length - start);
            for (int i = 0; i < n; ++i)
            {
                l[(size_t) i] = job.dryLeft[(size_t) (start + i)] * r.gain;
                rr[(size_t) i] = dryRight[start + i] * r.gain;
            }

            const auto renderPart = [&rack, &l, &rr, inserts = job.inserts] (int from, int to)
            {
                float* channels[] { l.data() + from, rr.data() + from };
                if (inserts != nullptr)
                    rack.processWithInserts (channels, 2, to - from, inserts);
                else
                    rack.process (channels, 2, to - from);
            };
            if (! r.automated)
            {
                rack.setState (r.state);
                renderPart (0, n);
            }
            else
            {
                int from = 0;
                while (from < n)
                {
                    const auto at = start + from;
                    const auto next = std::upper_bound (points, points + pointCount, at, [] (int64_t phase, const FxAutomationPoint& point)
                    {
                        return phase < point.sample;
                    });
                    const auto current = (int) (next - points) - 1;
                    const auto to = next != points + pointCount ? (int) std::clamp<int64_t> (next->sample - start, from + 1, n) : n;
                    rack.setState (current >= 0 ? points[current].state : FxState {});
                    renderPart (from, to);
                    from = to;
                }
            }

            if (pass == preRoll)
            {
                std::copy_n (l.data(), n, frozen->left.data() + start);
                std::copy_n (rr.data(), n, frozen->right.data() + start);
            }
        }
    }
    rack.setState ({});
    return frozen.release();
}

void Engine::publishFrozen (int track, FrozenLoop* frozen)
{
    if (frozen == nullptr || track < 0 || track >= kMaxTracks)
        return;
    frozenByteCount.fetch_add (frozen->bytes());
    freezeRenders.fetch_add (1);
    if (auto* old = freezes[(size_t) track].ready.exchange (frozen, std::memory_order_acq_rel))
        deleteFrozen (old);   // never taken by the audio thread
}

void Engine::deleteFrozen (FrozenLoop* frozen)
{
    if (frozen == nullptr)
        return;
    frozenByteCount.fetch_sub (frozen->bytes());
    delete frozen;
}

void Engine::serviceFreeze()
{
    FrozenLoop* dead = nullptr;
    while (frozenGarbage.pop (dead))
        deleteFrozen (dead);

    FreezeRequest request;
    while (freezeRequests.pop (request))
        if (request.track >= 0 && request.track < kMaxTracks)
            pendingFreeze[(size_t) request.track] = std::make_unique<FreezeRequest> (request);

    if (! config.freezeReplay)
        return;
    const bool async = config.asyncFreeze;
    if (async)
    {
        if (freezeWorker == nullptr)
        {
            freezeWorker.reset (new FreezeWorker (*this));
            freezeWorker->startThread (juce::Thread::Priority::low);
        }
        if (freezeWorker->busy())
            return;
        if (freezeRack == nullptr)
            freezeRack = freezeWorker->takeRack();
    }

    for (int k = 0; k < kMaxTracks; ++k)
    {
        const auto t = (freezeCursor + k) % kMaxTracks;
        auto pending = std::move (pendingFreeze[(size_t) t]);
        if (pending == nullptr)
            continue;
        const auto& r = *pending;

        // Plugins are never frozen (see the top of this file). The clip must still be the one
        // the request saw: status buffers stay alive until the next service() call.
        if (getReplayInserts (t) != nullptr || r.rate != sampleRateAtomic.load())
            continue;
        ClipSnapshot snap;
        if (! readClip (t, r.scene, snap) || snap.audio != r.audio || snap.gen != r.gen || snap.length != r.length)
            continue;
        auto& last = lastFreezeDispatch[(size_t) t];
        if (last.audio == r.audio && last.gen == r.gen && last.length == r.length && last.scene == r.scene
            && last.gain == r.gain && last.fxVersion == r.fxVersion && last.bpm == r.bpm && last.rate == r.rate
            && freezes[(size_t) t].ready.load() != nullptr)
            continue;   // already rendered, waiting for the audio thread

        auto job = std::make_unique<FreezeJob>();
        job->request = r;
        job->channels = snap.channels;
        const auto length = (size_t) r.length;
        job->dryLeft.assign (snap.audio->channel (0), snap.audio->channel (0) + length);
        if (snap.channels > 1)
            job->dryRight.assign (snap.audio->channel (1), snap.audio->channel (1) + length);
        if (r.automated)
        {
            const auto& automation = snap.audio->fxAutomation;
            const auto count = std::clamp (automation.count, 0, kMaxFxAutomationPoints);
            job->points.assign (automation.points.begin(), automation.points.begin() + count);
        }

        if (freezeRack == nullptr)
            freezeRack = std::make_unique<MixerFxPlayback>();
        const auto stateFloats = NamLibrary::instance().maxStateFloats();
        if (freezeRackRate != r.rate || freezeRackStateFloats != stateFloats)
        {
            freezeRack->prepare (r.rate, kChunk);
            freezeRackRate = r.rate;
            freezeRackStateFloats = NamLibrary::instance().maxStateFloats();
        }

        last = r;
        freezeCursor = (t + 1) % kMaxTracks;
        if (async)
        {
            freezeWorker->start (std::move (job), std::move (freezeRack), config.freezePreRollSeconds);
            return;
        }
        publishFrozen (t, renderFreeze (*freezeRack, *job, config.freezePreRollSeconds));
    }
}

struct Engine::ReplayPrint
{
    FreezeJob job;
    double preRollSeconds = EngineConfig {}.freezePreRollSeconds;
};

std::shared_ptr<Engine::ReplayPrint> Engine::beginReplayPrint (int track, int scene, const FxStackConfig& stack)
{
    if (track < 0 || track >= kMaxTracks)
        return nullptr;
    if (! isCell (track, scene))
        return nullptr;
    const auto& state = cell (track, scene);   // the loop sounds as in its own scene
    const auto* overrideStack = state.playbackOn.load() ? static_cast<const MixerFxStack*> (state.playback.owned.get()) : nullptr;
    if (overrideStack == nullptr && getSceneReplayInserts (track, scene) != nullptr)
        return nullptr;
    ClipSnapshot snap;
    if (! readClip (track, scene, snap) || snap.audio == nullptr || snap.length <= 0)
        return nullptr;
    const auto rate = sampleRateAtomic.load() > 0.0 ? sampleRateAtomic.load() : 48000.0;

    auto print = std::make_shared<ReplayPrint>();
    print->preRollSeconds = config.freezePreRollSeconds;
    auto& job = print->job;
    auto& r = job.request;
    r.track = track;
    r.scene = scene;
    r.audio = snap.audio;
    r.gen = snap.gen;
    r.length = snap.length;
    r.gain = 1.0f / (float) std::max (1, snap.layerCount);
    r.bpm = transport().bpm.load();
    r.rate = rate;
    r.state.count = std::min ((int) stack.size(), kMaxFxSlots);
    for (int i = 0; i < r.state.count; ++i)
        r.state.slots[(size_t) i] = stack[(size_t) i];
    if (overrideStack != nullptr)
        r.state = overrideStack->snapshot();
    job.channels = snap.channels;
    const auto length = (size_t) snap.length;
    job.dryLeft.assign (snap.audio->channel (0), snap.audio->channel (0) + length);
    if (snap.channels > 1)
        job.dryRight.assign (snap.audio->channel (1), snap.audio->channel (1) + length);
    if (overrideStack == nullptr && sceneFlag (track, scene, &TrackParams::replayFxChanges, &SceneCell::replayFxChanges))
    {
        const auto& automation = snap.audio->fxAutomation;
        const auto count = std::clamp (automation.count, 0, kMaxFxAutomationPoints);
        job.points.assign (automation.points.begin(), automation.points.begin() + count);
        r.automated = count > 0;
    }
    r.audio = nullptr;   // the copies above are all the render needs: never touch the live buffer again
    return print;
}

bool Engine::finishReplayPrint (const ReplayPrint& print, std::vector<float>& outLeft, std::vector<float>& outRight)
{
    MixerFxPlayback rack;
    rack.prepare (print.job.request.rate, kChunk);
    std::unique_ptr<FrozenLoop> wet (renderFreeze (rack, print.job, print.preRollSeconds));
    if (wet == nullptr)
        return false;
    outLeft = std::move (wet->left);
    outRight = std::move (wet->right);
    return true;
}

bool Engine::renderPrint (const PrintSource& source, std::vector<float>& outLeft, std::vector<float>& outRight)
{
    if (source.left == nullptr || source.length <= 0 || source.rate <= 0.0)
        return false;
    FreezeJob job;
    auto& r = job.request;
    r.length = source.length;
    r.gain = source.gain;
    r.bpm = source.bpm;
    r.rate = source.rate;
    r.state.count = std::min ((int) source.stack.size(), kMaxFxSlots);
    for (int i = 0; i < r.state.count; ++i)
        r.state.slots[(size_t) i] = source.stack[(size_t) i];
    job.channels = source.right != nullptr ? 2 : 1;
    job.dryLeft.assign (source.left, source.left + source.length);
    if (source.right != nullptr)
        job.dryRight.assign (source.right, source.right + source.length);
    job.points = source.points;
    r.automated = ! job.points.empty();
    job.inserts = source.inserts;

    MixerFxPlayback rack;
    rack.prepare (source.rate, kChunk);
    std::unique_ptr<FrozenLoop> wet (renderFreeze (rack, job, source.preRollSeconds));
    if (wet == nullptr)
        return false;
    outLeft = std::move (wet->left);
    outRight = std::move (wet->right);
    return true;
}

bool Engine::renderReplayPrint (int track, int scene, const FxStackConfig& stack,
                                std::vector<float>& outLeft, std::vector<float>& outRight)
{
    const auto print = beginReplayPrint (track, scene, stack);
    return print != nullptr && finishReplayPrint (*print, outLeft, outRight);
}

void Engine::freeAllFrozen()
{
    freezeWorker.reset();   // waits for a render in progress
    freezeRack.reset();
    freezeRackRate = 0.0;
    for (auto& z : freezes)
    {
        deleteFrozen (z.active);
        deleteFrozen (z.next);
        deleteFrozen (z.ready.exchange (nullptr));
        z.active = z.next = nullptr;
        z.audio = nullptr;
        z.scene = -1;
        z.requested = false;
        z.mix = 0.0f;
        z.liveStale = false;
        z.frozen.store (false);
    }
    FrozenLoop* dead = nullptr;
    while (frozenGarbage.pop (dead))
        deleteFrozen (dead);
    FreezeRequest request;
    while (freezeRequests.pop (request)) {}
    for (auto& p : pendingFreeze)
        p.reset();
    lastFreezeDispatch.fill ({});
}
} // namespace lm
