#include "Engine.h"
#include "MixerFx.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <new>

namespace lm
{
namespace
{
    int64_t wrapIndex (int64_t v, int64_t len) noexcept
    {
        auto r = v % len;
        return r < 0 ? r + len : r;
    }

    int busDestination (uint32_t routes, int bus) noexcept
    {
        return (int) ((routes >> (4u * (unsigned) bus)) & 0x0fu) - 1;
    }

    bool isMixerBus (int bus) noexcept
    {
        return bus >= 0 && bus < kMixerBusCount;
    }

    float mixerGain (float gain, float maximum) noexcept
    {
        return std::isfinite (gain) ? std::clamp (gain, 0.0f, maximum) : 0.0f;
    }

    float mixerFader (const MixerOutputParams& params) noexcept
    {
        constexpr auto relaxed = std::memory_order_relaxed;
        return params.mute.load (relaxed) ? 0.0f : mixerGain (params.volume.load (relaxed), 2.0f);
    }

    bool appendFxPoint (FxAutomation& automation, int64_t sample, const FxState& state) noexcept
    {
        if (automation.count > 0)
        {
            auto& last = automation.points[(size_t) (automation.count - 1)];
            if (sample < last.sample || last.state == state)
                return false;
            if (sample == last.sample)
            {
                last.state = state;
                return true;
            }
        }
        if (automation.count == kMaxFxAutomationPoints)
            return false;
        automation.points[(size_t) automation.count++] = { sample, state };
        return true;
    }

    void copyFxPoints (FxAutomation& destination, const FxAutomation& source, int64_t length,
                       int64_t offset = 0) noexcept
    {
        const auto count = std::clamp (source.count, 0, kMaxFxAutomationPoints);
        for (int i = 0; i < count; ++i)
        {
            const auto& point = source.points[(size_t) i];
            if (point.sample >= 0 && point.sample < length)
                appendFxPoint (destination, point.sample + offset, point.state);
        }
    }

    bool discreteFxChange (const FxState& before, const FxState& after) noexcept
    {
        if (before.count != after.count)
            return true;
        for (int i = 0; i < before.count; ++i)
        {
            const auto& a = before.slots[(size_t) i];
            const auto& b = after.slots[(size_t) i];
            if (a.type != b.type || a.bypassed != b.bypassed)
                return true;
        }
        return false;
    }

    void thinFxPoints (FxAutomation& automation, int64_t spacing, int targetCount) noexcept
    {
        const auto originalCount = automation.count;
        if (originalCount <= 2)
            return;

        auto& points = automation.points;
        int kept = 1; // retain the starting rack state
        bool previousChange = false;
        for (int i = 1; i < originalCount - 1; ++i)
        {
            const auto& point = points[(size_t) i];
            const bool change = discreteFxChange (points[(size_t) (i - 1)].state, point.state);
            const bool nextChange = discreteFxChange (point.state, points[(size_t) (i + 1)].state);
            if (previousChange || change || nextChange || point.sample - points[(size_t) (kept - 1)].sample >= spacing)
                points[(size_t) kept++] = point;
            previousChange = change;
        }
        points[(size_t) kept++] = points[(size_t) (originalCount - 1)];
        automation.count = kept;

        // A long run dominated by switch changes can exceed the fixed capacity even with
        // no continuous points. Distribute the retained points evenly to keep both ends.
        if (kept > targetCount)
        {
            for (int i = 1; i < targetCount; ++i)
                points[(size_t) i] = points[(size_t) (i * (kept - 1) / (targetCount - 1))];
            automation.count = targetCount;
        }
    }

    void trimFxPoints (FxAutomation& automation, int64_t length) noexcept
    {
        while (automation.count > 0 && automation.points[(size_t) automation.count - 1].sample >= length)
            --automation.count;
    }
}

//==============================================================================
/** Keeps the record pool full off the message thread, so a blocked message thread (a save,
    an import) can never starve the footswitch of record buffers. */
class Engine::PoolThread final : public juce::Thread
{
public:
    explicit PoolThread (Engine& e) : juce::Thread ("LoopMind record pool"), engine (e) {}
    ~PoolThread() override { stopThread (10000); }

    void run() override
    {
        while (! threadShouldExit())
        {
            engine.refillPool();
            wait (100);   // also woken by service()
        }
    }

private:
    Engine& engine;
};

//==============================================================================
Engine::Engine (EngineConfig cfg) : config (cfg)
{
    maxClipSecondsAtomic.store (cfg.maxClipSeconds);
    inMap.fill (-1);
    outMap.fill (-1);
    for (int i = 0; i < kMaxDeviceChannels; ++i)
        inMap[(size_t) i] = outMap[(size_t) i] = i;
    retiredChains.reserve (64);
    pendingFree.reserve (2048);
    pendingUndo.reserve (256);
    metronome.prepare (sampleRate);
    monitorStep = (float) (1.0 / (kMonitorFadeSeconds * sampleRate));

    if (config.asyncPoolRefill)
    {
        poolThread = std::make_unique<PoolThread> (*this);
        poolThread->startThread (juce::Thread::Priority::low);
    }
}

Engine::~Engine()
{
    poolThread.reset();

    Command c;
    while (commands.pop (c))
    {
        if (c.type == Command::Type::Install || c.type == Command::Type::SwapBuffers)
        {
            delete c.a;
            delete c.b;
        }
        else if (c.type == Command::Type::UndoInstall)
        {
            delete c.a;
        }
    }

    Retired g;
    while (garbage.pop (g))
        delete g.buffer;
    for (auto& r : pendingFree)
        delete r.buffer;
    pendingFree.clear();

    for (auto& row : slots)
        for (auto& s : row)
        {
            delete s.audio;
            delete s.undo;
            s.audio = s.undo = nullptr;
        }

    for (auto& p : pool)
        delete p.exchange (nullptr);
}

//==============================================================================
void Engine::prepare (double sr, int maxBlockSize, int numActiveInputs, int numActiveOutputs)
{
    sampleRate = sr > 0 ? sr : 48000.0;
    sampleRateAtomic.store (sampleRate);
    maxBlock = std::max (1, maxBlockSize);
    smoothCoeff = (float) (1.0 - std::exp (-1.0 / (0.015 * sampleRate))); // ~15 ms one-pole
    monitorStep = (float) (1.0 / (kMonitorFadeSeconds * sampleRate));     // ~8 ms linear crossfade
    metronome.prepare (sampleRate);

    std::vector<int> ins, outs;
    for (int i = 0; i < numActiveInputs; ++i)  ins.push_back (i);
    for (int i = 0; i < numActiveOutputs; ++i) outs.push_back (i);
    setChannelMaps (ins, outs);

    // snap smoothers to their targets so a fresh engine starts exactly at unity
    masterSm.current = masterVolumeTarget.load();
    feedbackSm.current = feedbackTarget.load();
    metroSm.current = metronomeLevelTarget.load();
    metroAccentSm.current = metronomeAccentGain;
    metroDivisionSm.current = metronomeSubdivisionGain;
    for (size_t i = 0; i < metroRouteSm.size(); ++i)
        metroRouteSm[i].current = metronomeRouteGains[i];
    inputMonitorSm.current = inputMonitorTarget.load();
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto& tp = tracks[(size_t) t];
        const auto vol = tp.volume.load();
        const auto pan = tp.pan.load();
        panLSm[(size_t) t].current = vol * std::min (1.0f, 1.0f - pan);
        panRSm[(size_t) t].current = vol * std::min (1.0f, 1.0f + pan);
        inputTrimSm[(size_t) t].current = mixerGain (tp.inputTrim.load(), 4.0f);
        sendSm[(size_t) t].current = mixerGain (tp.sendLevel.load(), 1.0f);
    }
    for (size_t i = 0; i < buses.size(); ++i)
        busGainSm[i].current = mixerFader (buses[i]);
    for (size_t i = 0; i < outputPairs.size(); ++i)
        outputGainSm[i].current = mixerFader (outputPairs[i]);

    // monitoring starts at its owners' full level (no fade-in from silence)
    computeMonitorOwners();
    for (int t = 0; t < kMaxTracks; ++t)
    {
        monLSm[(size_t) t].current = (monitorMask[(size_t) t] & 1) != 0 ? 1.0f : 0.0f;
        monRSm[(size_t) t].current = (monitorMask[(size_t) t] & 2) != 0 ? 1.0f : 0.0f;
    }

    const auto prepareChains = [this] (auto& chains)
    {
        for (auto& chain : chains)
            if (chain.owned != nullptr)
                chain.owned->prepare (sampleRate, kChunk);
    };
    prepareChains (trackChains);
    for (auto& chains : sceneTrackChains)
        prepareChains (chains);
    prepareChains (replayChains);
    prepareChains (busChains);
    prepareChains (outputChains);

    transportStatus.latencySamples.store (latencySamples);
}

void Engine::setChannelMaps (const std::vector<int>& activeIn, const std::vector<int>& activeOut)
{
    inMap.fill (-1);
    outMap.fill (-1);
    for (size_t i = 0; i < activeIn.size(); ++i)
        if (activeIn[i] >= 0 && activeIn[i] < kMaxDeviceChannels)
            inMap[(size_t) activeIn[i]] = (int) i;
    for (size_t i = 0; i < activeOut.size(); ++i)
        if (activeOut[i] >= 0 && activeOut[i] < kMaxDeviceChannels)
            outMap[(size_t) activeOut[i]] = (int) i;
}

//==============================================================================
bool Engine::post (const Command& c)
{
    return commands.push (c);
}

bool Engine::postMetronomeRoute (int index, MetronomeRoute route)
{
    Command c;
    c.type = Command::Type::SetMetronomeRoute;
    c.track = index;
    c.i64 = route.channel;
    c.channels = route.channels;
    c.value = route.levelDb;
    c.flag = route.enabled;
    return post (c);
}

bool Engine::postAction (Action a)
{
    Command c;
    c.type = Command::Type::Action;
    c.i64 = (int64_t) a;
    return post (c);
}

void Engine::beginLearn (int entry, bool excludeUsedControls) noexcept
{
    learnExclude.store (excludeUsedControls);
    learnEntry.store (entry);
}

void Engine::setMaxClipSeconds (double seconds)
{
    maxClipSecondsAtomic.store (seconds);
    if (poolThread != nullptr)
        poolThread->notify();
}

int64_t Engine::getMaxClipSamples() const noexcept
{
    return (int64_t) (getMaxClipSeconds() * sampleRateAtomic.load());
}

void Engine::setTrackChain (int track, std::unique_ptr<InputProcessor> chain)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    if (dynamic_cast<MixerFxStack*> (chain.get()) != nullptr)
        ensureReplayChain (track);
    setChain (trackChains[(size_t) track], std::move (chain));
}

void Engine::setSceneTrackChain (int track, int scene, std::unique_ptr<InputProcessor> chain)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return;
    if (dynamic_cast<MixerFxStack*> (chain.get()) != nullptr)
        ensureReplayChain (track);
    setChain (sceneTrackChains[(size_t) track][(size_t) scene], std::move (chain));
}

void Engine::ensureReplayChain (int track)
{
    auto& replay = replayChains[(size_t) track];
    if (replay.owned == nullptr)
        setChain (replay, std::make_unique<MixerFxPlayback>());
}

void Engine::setBusChain (int bus, std::unique_ptr<InputProcessor> chain)
{
    if (isMixerBus (bus))
        setChain (busChains[(size_t) bus], std::move (chain));
}

void Engine::setOutputChain (int pair, std::unique_ptr<InputProcessor> chain)
{
    if (pair >= 0 && pair < kMixerOutputCount)
        setChain (outputChains[(size_t) pair], std::move (chain));
}

void Engine::setChain (ChainSlot& slot, std::unique_ptr<InputProcessor> chain)
{
    if (chain != nullptr)
        chain->prepare (sampleRateAtomic.load(), kChunk);

    if (slot.owned != nullptr)
        retiredChains.push_back ({ nullptr, 0 });
    slot.current.exchange (chain.get());
    if (slot.owned != nullptr)
        retiredChains.back() = { std::move (slot.owned), transportStatus.blocksProcessed.load() + 2 };
    slot.owned = std::move (chain);
}

InputProcessor* Engine::getTrackChain (int track) const noexcept
{
    return track >= 0 && track < kMaxTracks ? trackChains[(size_t) track].current.load() : nullptr;
}

InputProcessor* Engine::getSceneTrackChain (int track, int scene) const noexcept
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return nullptr;
    return sceneTrackChains[(size_t) track][(size_t) scene].current.load();
}

InputProcessor* Engine::getBusChain (int bus) const noexcept
{
    return isMixerBus (bus) ? busChains[(size_t) bus].current.load() : nullptr;
}

InputProcessor* Engine::getOutputChain (int pair) const noexcept
{
    return pair >= 0 && pair < kMixerOutputCount ? outputChains[(size_t) pair].current.load() : nullptr;
}

int Engine::getBusOutputBus (int bus) const noexcept
{
    return isMixerBus (bus) ? busDestination (busRoutes.load (std::memory_order_relaxed), bus) : kMixerHardware;
}

bool Engine::setBusOutputBus (int bus, int destination) noexcept
{
    if (! isMixerBus (bus) || (destination != kMixerHardware && ! isMixerBus (destination)))
        return false;

    constexpr auto relaxed = std::memory_order_relaxed;
    const auto shift = 4u * (unsigned) bus;
    auto routes = busRoutes.load (relaxed);
    do
    {
        for (int next = destination; next != kMixerHardware; next = busDestination (routes, next))
            if (next == bus)
                return false;
        const auto updated = (routes & ~(0x0fu << shift)) | ((uint32_t) (destination + 1) << shift);
        if (busRoutes.compare_exchange_weak (routes, updated, std::memory_order_release, relaxed))
            return true;
    }
    while (true);
}

//==============================================================================
int Engine::getPoolTarget() const noexcept
{
    if (config.recordPoolBuffers > 0)
        return std::clamp (config.recordPoolBuffers, 2, kPoolMax);
    // two buffers (audio + undo) per track so every track can start a recording at the
    // same time, plus one spare recording
    return std::clamp (2 * transportStatus.numTracks.load() + 2, 4, kPoolMax);
}

int Engine::countReadyPoolBuffers() const noexcept
{
    int n = 0;
    for (auto& p : pool)
        if (p.load() != nullptr)
            ++n;
    return n;
}

void Engine::refillPool()
{
    // message thread or pool thread; both may run this concurrently (CAS keeps it safe)
    const auto capacity = getMaxClipSamples();
    if (capacity <= 0)
        return;

    const int want = getPoolTarget();
    bool failed = false;
    for (int i = 0; i < kPoolMax; ++i)
    {
        auto& entry = pool[(size_t) i];
        auto* current = entry.load();

        if (current != nullptr && (current->capacity != capacity || i >= want))
        {
            // wrong size (max length or rate changed) or surplus: replace / drop it
            if (entry.compare_exchange_strong (current, nullptr))
                delete current;
            current = nullptr;
        }

        if (current == nullptr && i < want && ! failed)
        {
            ClipBuffer* fresh = nullptr;
            try
            {
                fresh = new ClipBuffer (2, capacity);
            }
            catch (const std::bad_alloc&)
            {
                failed = true;
                continue;
            }

            ClipBuffer* expected = nullptr;
            if (! entry.compare_exchange_strong (expected, fresh))
                delete fresh;
        }
    }
    poolAllocFailed.store (failed);
}

//==============================================================================
void Engine::serviceRetired()
{
    // A buffer retired during block k may still be named by SlotStatus until block k has
    // published. Free it only once blocksProcessed has moved past k (or audio is stopped,
    // in which case the retiring block has completed and published).
    Retired r;
    while (garbage.pop (r))
        pendingFree.push_back (r);

    const auto done = transportStatus.blocksProcessed.load (std::memory_order_acquire);
    const auto live = audioRunning.load();
    for (auto it = pendingFree.begin(); it != pendingFree.end();)
    {
        if (! live || (int32_t) (done - it->block) >= 1)
        {
            delete it->buffer;
            it = pendingFree.erase (it);
        }
        else
        {
            ++it;
        }
    }

    // retired FX chains: free once the audio thread has started a block after the swap
    for (auto it = retiredChains.begin(); it != retiredChains.end();)
    {
        if (! live || (int32_t) (done - it->afterBlock) >= 0)
            it = retiredChains.erase (it);
        else
            ++it;
    }
}

void Engine::serviceUndo()
{
    UndoRequest req;
    while (undoRequests.pop (req))
        pendingUndo.push_back (req);

    for (auto it = pendingUndo.begin(); it != pendingUndo.end();)
    {
        const auto& st = slotStatus (it->track, it->scene);
        if (st.audio.load() != it->audio || st.undo.load() != it->undo || ! st.undoPending.load())
        {
            it = pendingUndo.erase (it);   // slot changed meanwhile (cleared, replaced...)
            continue;
        }
        if (st.capturing.load())
        {
            ++it;                          // a latency tail is still being written: next tick
            continue;
        }

        const auto gen = st.gen.load (std::memory_order_acquire);
        const auto len = it->length;
        const auto ch = it->channels;
        if (len <= 0 || len > it->audio->capacity || len > it->undo->capacity
             || ch > it->audio->numChannels || ch > it->undo->numChannels)
        {
            it = pendingUndo.erase (it);
            continue;
        }

        // the other version of the clip: current audio with the layer's region taken from
        // the undo buffer. The current audio buffer becomes the new undo buffer, so the
        // audio thread only swaps pointers.
        ClipBuffer* na = nullptr;
        try { na = new ClipBuffer (ch, len); }
        catch (const std::bad_alloc&) { ++it; continue; }
        copyFxPoints (na->fxAutomation, it->audio->fxAutomation, len);
        na->legacyPrintedFx = it->audio->legacyPrintedFx;

        const auto start = std::clamp<int64_t> (it->start, 0, len - 1);
        const auto written = std::clamp<int64_t> (it->written, 0, len);
        const auto first = std::min (written, len - start);
        const auto second = written - first;
        for (int c = 0; c < ch; ++c)
        {
            auto* dst = na->channel (c);
            const auto* a = it->audio->channel (c);
            const auto* u = it->undo->channel (c);
            std::memcpy (dst, a, sizeof (float) * (size_t) len);
            std::memcpy (dst + start, u + start, sizeof (float) * (size_t) first);
            std::memcpy (dst, u, sizeof (float) * (size_t) second);
        }

        Command cmd;
        cmd.type = Command::Type::UndoInstall;
        cmd.track = it->track;
        cmd.scene = it->scene;
        cmd.a = na;
        cmd.expected = it->audio;
        cmd.gen = gen;
        if (post (cmd))
        {
            it = pendingUndo.erase (it);
        }
        else
        {
            delete na;
            ++it;
        }
    }
}

void Engine::serviceCompaction()
{
    // shrink one finished clip per call to its exact length
    const auto blocks = transportStatus.blocksProcessed.load();
    if (blocks == lastCompactBlock)
        return;

    const auto nt = transportStatus.numTracks.load();
    const auto ns = transportStatus.numScenes.load();
    for (int t = 0; t < nt; ++t)
    {
        for (int s = 0; s < ns; ++s)
        {
            const auto& st = slotStatus (t, s);
            const auto state = st.getState();
            if (state != ClipState::Playing && state != ClipState::Stopped)
                continue;
            if (st.capturing.load() || st.undoPending.load())
                continue;

            const auto gen = st.gen.load (std::memory_order_acquire);
            auto* a = st.audio.load();
            auto* u = st.undo.load();
            const auto len = st.length.load();
            const auto ch = st.channels.load();
            if (a == nullptr || len <= 0 || len > a->capacity || ch > a->numChannels)
                continue;
            if (a->capacity <= len + len / 8 + 4800 && a->numChannels == ch)
                continue;
            if (compactRequested[(size_t) t][(size_t) s] == a)
                continue;

            auto* na = new ClipBuffer (ch, len);
            auto* nu = new ClipBuffer (ch, len);
            copyFxPoints (na->fxAutomation, a->fxAutomation, len);
            nu->fxAutomation = na->fxAutomation;
            na->legacyPrintedFx = nu->legacyPrintedFx = a->legacyPrintedFx;
            for (int c = 0; c < ch; ++c)
            {
                std::memcpy (na->channel (c), a->channel (c), sizeof (float) * (size_t) len);
                if (u != nullptr && u->capacity >= len && c < u->numChannels)
                    std::memcpy (nu->channel (c), u->channel (c), sizeof (float) * (size_t) len);
            }

            Command cmd;
            cmd.type = Command::Type::SwapBuffers;
            cmd.track = t;
            cmd.scene = s;
            cmd.a = na;
            cmd.b = nu;
            cmd.expected = a;
            cmd.gen = gen;
            cmd.i64 = len;
            cmd.flag = true;
            if (post (cmd))
            {
                compactRequested[(size_t) t][(size_t) s] = a;
                lastCompactBlock = blocks;
            }
            else
            {
                delete na;
                delete nu;
            }
            return;
        }
    }
}

void Engine::service()
{
    // free first: every status read below then sees only buffers that stay alive until the
    // next service() call
    serviceRetired();
    serviceUndo();

    if (poolThread != nullptr)
        poolThread->notify();
    else
        refillPool();

    serviceCompaction();
}

//==============================================================================
bool Engine::readClip (int t, int s, ClipSnapshot& out) const noexcept
{
    if (t < 0 || t >= kMaxTracks || s < 0 || s >= kMaxScenes)
        return false;

    const auto& st = slotStatus (t, s);
    for (int attempt = 0; attempt < 8; ++attempt)
    {
        const auto g1 = st.gen.load (std::memory_order_acquire);
        out.audio = st.audio.load (std::memory_order_acquire);
        out.length = st.length.load();
        out.exactLength = st.exactLength.load();
        out.channels = st.channels.load();
        out.layerCount = st.layerCount.load();
        out.state = st.getState();
        const auto g2 = st.gen.load (std::memory_order_acquire);
        out.gen = g2;
        if (g1 == g2)
            break;
    }

    if (out.exactLength <= 0.0)
        out.exactLength = (double) out.length;
    return out.audio != nullptr && out.length > 0 && out.length <= out.audio->capacity
            && out.channels >= 1 && out.channels <= out.audio->numChannels;
}

bool Engine::installClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                          double exactLength, int layerCount, const FxAutomation* automation, bool legacyPrintedFx)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes || length <= 0 || numChannels <= 0)
        return false;

    const auto ch = std::clamp (numChannels, 1, 2);
    ClipBuffer* a = nullptr;
    ClipBuffer* u = nullptr;
    try
    {
        a = new ClipBuffer (ch, length);
        u = new ClipBuffer (ch, length);
        a->legacyPrintedFx = u->legacyPrintedFx = legacyPrintedFx;
        if (automation != nullptr)
        {
            copyFxPoints (a->fxAutomation, *automation, length);
            if (a->fxAutomation.count > 0)
                ensureReplayChain (track);
            u->fxAutomation = a->fxAutomation;
        }
    }
    catch (const std::bad_alloc&)
    {
        delete a;
        delete u;
        return false;
    }
    for (int c = 0; c < ch; ++c)
        std::memcpy (a->channel (c), data[std::min (c, numChannels - 1)], sizeof (float) * (size_t) length);

    Command cmd;
    cmd.type = Command::Type::Install;
    cmd.track = track;
    cmd.scene = scene;
    cmd.a = a;
    cmd.b = u;
    cmd.i64 = length;
    cmd.value = exactLength > 0.0 && std::abs (exactLength - (double) length) < 1.0 ? exactLength : 0.0;
    cmd.channels = ch;
    cmd.layerCount = layerCount;
    if (! post (cmd))
    {
        delete a;
        delete u;
        return false;
    }
    return true;
}

bool Engine::copyClip (int st, int ss, int dt, int ds)
{
    if (st == dt && ss == ds)
        return false;

    ClipSnapshot snap;
    if (! readClip (st, ss, snap))
        return false;
    // never copy a clip that is being written (an overdub layer would be torn)
    if (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
        return false;
    if (slotStatus (st, ss).capturing.load())
        return false;

    auto* a = snap.audio;
    const float* ptrs[2] = { a->channel (0), a->channel (std::min (1, a->numChannels - 1)) };
    return installClip (dt, ds, ptrs, snap.channels, snap.length, snap.exactLength, snap.layerCount,
                        &snap.audio->fxAutomation, snap.audio->legacyPrintedFx);
}

bool Engine::moveClip (int st, int ss, int dt, int ds)
{
    if (! copyClip (st, ss, dt, ds))
        return false;

    Command c;
    c.type = Command::Type::Clear;
    c.track = st;
    c.scene = ss;
    return post (c);
}

int Engine::duplicateClip (int track, int scene)
{
    const auto ns = transport().numScenes.load();
    for (int s = scene + 1; s < ns; ++s)
        if (slotStatus (track, s).getState() == ClipState::Empty)
            return copyClip (track, scene, track, s) ? s : -1;
    return -1;
}

bool Engine::doubleClipLength (int track, int scene)
{
    ClipSnapshot snap;
    if (! readClip (track, scene, snap))
        return false;
    if (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
        return false;

    const auto len = snap.length;
    const auto exact2 = 2.0 * snap.exactLength;
    const auto newLen = std::max<int64_t> (1, (int64_t) std::llround (exact2));
    const auto second = std::max<int64_t> (0, (int64_t) std::llround (snap.exactLength));  // start of the 2nd pass
    auto* na = new ClipBuffer (snap.channels, newLen);
    auto* nu = new ClipBuffer (snap.channels, newLen);
    auto& automation = na->fxAutomation;
    copyFxPoints (automation, snap.audio->fxAutomation, std::min (len, newLen));
    if (automation.count > kMaxFxAutomationPoints / 2)
        thinFxPoints (automation, std::max<int64_t> (1, len / (kMaxFxAutomationPoints / 2)),
                      kMaxFxAutomationPoints / 2);
    const auto originalPoints = automation.count;
    for (int i = 0; i < originalPoints; ++i)
    {
        const auto& point = automation.points[(size_t) i];
        if (point.sample < newLen - second)
            appendFxPoint (automation, point.sample + second, point.state);
    }
    nu->fxAutomation = na->fxAutomation;
    na->legacyPrintedFx = nu->legacyPrintedFx = snap.audio->legacyPrintedFx;
    for (int c = 0; c < snap.channels; ++c)
    {
        const auto* src = snap.audio->channel (c);
        auto* dst = na->channel (c);
        std::memcpy (dst, src, sizeof (float) * (size_t) std::min (len, newLen));
        if (second < newLen)
            std::memcpy (dst + second, src, sizeof (float) * (size_t) std::min (len, newLen - second));
    }

    Command cmd;
    cmd.type = Command::Type::SwapBuffers;
    cmd.track = track;
    cmd.scene = scene;
    cmd.a = na;
    cmd.b = nu;
    cmd.expected = snap.audio;
    cmd.gen = snap.gen;
    cmd.i64 = newLen;
    cmd.value = exact2;
    cmd.flag = false;
    if (! post (cmd))
    {
        delete na;
        delete nu;
        return false;
    }
    return true;
}

//==============================================================================
// Audio thread
//==============================================================================
TempoGrid Engine::grid() const noexcept
{
    TempoGrid g;
    g.sampleRate = sampleRate;
    g.bpm = bpm;
    g.numerator = numerator;
    g.denominator = denominator;
    g.origin = origin;
    return g;
}

double Engine::snapUnit() const noexcept
{
    if (mode == LoopMode::Tempo)
        return grid().barLength();
    return masterLength > 0 ? (double) masterLength : 0.0;
}

int64_t Engine::quantizedStart (int64_t earliest) const noexcept
{
    if (quantize == Quantize::Off || (mode == LoopMode::Free && masterLength == 0))
        return earliest;

    const auto g = grid();
    double bar = g.barLength();
    if (mode == LoopMode::Free && masterLength > 0)
    {
        // the bar grid always divides the master loop exactly
        const auto bars = std::max<int64_t> (1, (int64_t) std::llround ((double) masterLength / bar));
        bar = (double) masterLength / (double) bars;
    }

    double unit = bar;
    switch (quantize)
    {
        case Quantize::Beat: unit = bar / (double) std::max (1, numerator); break;
        case Quantize::Bar:  unit = bar; break;
        case Quantize::Loop: unit = masterLength > 0 ? (double) masterLength : bar; break;
        case Quantize::Off:  return earliest;
    }
    return g.ceilToGrid (earliest, unit);
}

double Engine::gridPhase (int64_t p) const noexcept
{
    // Exact (fractional) grid position of a loop start that was quantized to the grid, so
    // tempo-mode loops repeat on the same llround grid as the metronome and ceilToGrid.
    if (mode != LoopMode::Tempo)
        return (double) p;
    const auto beat = grid().beatLength();
    if (beat <= 0.0)
        return (double) p;
    const auto k = std::round ((double) (p - origin) / beat);
    const auto exact = (double) origin + k * beat;
    return std::abs (exact - (double) p) <= 0.5 ? exact : (double) p;
}

void Engine::closeCaptureWindows() noexcept
{
    for (auto& row : slots)
        for (auto& c : row)
        {
            c.recStart = c.recEnd = 0;
            c.dubStart = c.dubEnd = 0;
        }
}

int64_t Engine::ensureRunning (bool forRecord) noexcept
{
    if (stopping)
        finishStop();   // a start during the Stop All tail: end the old timeline now

    if (running)
        return pos;

    running = true;
    pos = 0;
    origin = 0;
    metronome.reset();
    closeCaptureWindows();   // windows from an earlier run are on the old timeline

    if (forRecord && countInBars > 0)
    {
        countInEnd = (int64_t) std::llround ((double) countInBars * grid().barLength());
        return countInEnd;
    }

    countInEnd = 0;
    return 0;
}

bool Engine::anyClips() const noexcept
{
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            const auto st = slots[(size_t) t][(size_t) s].state;
            if (st != ClipState::Empty && st != ClipState::ArmedRecord)
                return true;
        }
    return false;
}

void Engine::retire (ClipBuffer* b) noexcept
{
    // stamped with the block that retires it: freed once that block has published
    if (b != nullptr)
        garbage.push ({ b, transportStatus.blocksProcessed.load (std::memory_order_relaxed) });
        // if this ever fails the buffer leaks rather than freeing on the audio thread
}

bool Engine::takeFromPool (ClipBuffer*& a, ClipBuffer*& b) noexcept
{
    ClipBuffer* got[2] = { nullptr, nullptr };
    int n = 0;
    for (auto& entry : pool)
    {
        if (n == 2)
            break;
        if (auto* p = entry.exchange (nullptr))
            got[n++] = p;
    }

    if (n < 2)
    {
        for (int i = 0; i < n; ++i)
            for (auto& entry : pool)
            {
                ClipBuffer* expected = nullptr;
                if (entry.compare_exchange_strong (expected, got[i]))
                    break;
            }
        return false;
    }

    a = got[0];
    b = got[1];
    return true;
}

int64_t Engine::retryRecordAt() const noexcept
{
    // armed without buffers: try again at the next quantize point (never sooner than one
    // chunk, so the block is not split into single samples)
    const auto q = quantizedStart (pos + 1);
    return std::max<int64_t> (q, pos + kChunk);
}

void Engine::setTempo (double requested) noexcept
{
    if (! (requested > 0.0))
        return;

    if (mode == LoopMode::Free && masterLength > 0)
    {
        // Free mode: the master loop defines the timeline. Pick the tempo closest to the
        // request that divides the master into whole bars, so the bar grid, the click and
        // every loop stay locked together.
        auto g = grid();
        g.bpm = requested;
        const auto bars = std::max<int64_t> (1, (int64_t) std::llround ((double) masterLength / g.barLength()));
        bpm = TempoGrid::bpmForLength (sampleRate, masterLength, (int) std::min<int64_t> (bars, 4096),
                                       numerator, denominator);
    }
    else
    {
        bpm = requested;
    }
}

void Engine::setMasterFromClip (const Slot& c) noexcept
{
    masterLength = c.length;
    if (mode == LoopMode::Free)
    {
        const auto bars = freeBars > 0 ? freeBars
                                       : TempoGrid::autoBarsForLength (sampleRate, c.length, numerator, denominator);
        bpm = TempoGrid::bpmForLength (sampleRate, c.length, bars, numerator, denominator);
        origin = c.anchor;
    }
}

//==============================================================================
void Engine::initCursor (const Slot& c, int64_t p, LoopCursor& cur) noexcept
{
    auto k = std::floor (((double) p - c.phase) / c.exactLen);
    auto start = (int64_t) std::llround (c.phase + k * c.exactLen);
    if (start > p)
    {
        k -= 1.0;
        start = (int64_t) std::llround (c.phase + k * c.exactLen);
    }
    auto next = (int64_t) std::llround (c.phase + (k + 1.0) * c.exactLen);
    if (next <= p)
    {
        k += 1.0;
        start = next;
        next = (int64_t) std::llround (c.phase + (k + 1.0) * c.exactLen);
    }
    cur.k = k;
    cur.start = start;
    cur.next = next;
}

int64_t Engine::cursorIndex (const Slot& c, LoopCursor& cur, int64_t p) noexcept
{
    while (p >= cur.next)
    {
        cur.k += 1.0;
        cur.start = cur.next;
        cur.next = (int64_t) std::llround (c.phase + (cur.k + 1.0) * c.exactLen);
    }
    // a period of length+1 repeats the last sample once; nothing accumulates
    return std::clamp<int64_t> (p - cur.start, 0, c.length - 1);
}

//==============================================================================
void Engine::cycle (int t, int s) noexcept
{
    auto& c = slot (t, s);
    switch (c.state)
    {
        case ClipState::Empty:       requestRecord (t, s); break;
        case ClipState::ArmedRecord: c.state = ClipState::Empty; c.pending = Pending::None; c.needsBuffers = false; break;
        case ClipState::Recording:
            if (c.pending != Pending::EndRecord || c.pendingAuto)
                requestEndRecord (t, s, false);
            break;
        case ClipState::Playing:
            if (c.pending == Pending::Stop)
                c.pending = Pending::None;
            else
                startOverdub (c);
            break;
        case ClipState::Overdubbing: endOverdub (c); break;
        case ClipState::Stopped:     requestPlay (t, s); break;
    }
}

void Engine::requestRecord (int t, int s) noexcept
{
    auto& c = slot (t, s);
    const bool haveBuffers = c.audio != nullptr || takeFromPool (c.audio, c.undo);

    const auto earliest = ensureRunning (true);
    const auto at = quantizedStart (earliest);

    // armed either way: if the pool ran dry the press is kept and retried at the next
    // quantize point, and the cell shows that it is waiting for buffers
    c.state = ClipState::ArmedRecord;
    c.pending = Pending::Record;
    c.fireAt = at;
    c.needsBuffers = ! haveBuffers;

    if (at <= pos)
    {
        if (haveBuffers)
        {
            c.pending = Pending::None;
            startRecord (t, s);
        }
        else
        {
            c.fireAt = retryRecordAt();
        }
    }
}

void Engine::startRecord (int t, int s) noexcept
{
    stopOthersOnTrack (t, s);

    auto& c = slot (t, s);
    const auto lat = latencySamples;
    const auto stereo = tracks[(size_t) t].stereoInput.load();

    c.state = ClipState::Recording;
    c.needsBuffers = false;
    c.anchor = pos;
    c.phase = gridPhase (pos);
    c.length = 0;
    c.exactLen = 0.0;
    c.channels = std::min (stereo ? 2 : 1, c.audio->numChannels);
    c.recStart = pos + lat;
    c.recEnd = kForever;
    c.recLatency = lat;
    c.audio->fxAutomation.count = 0;
    c.audio->legacyPrintedFx = false;
    if (c.undo != nullptr)
    {
        c.undo->fxAutomation.count = 0;
        c.undo->legacyPrintedFx = false;
    }
    c.capturingFx = tracks[(size_t) t].captureFxChanges.load (std::memory_order_relaxed);
    c.fxPointSpacing = std::max<int64_t> (1, (int64_t) (sampleRate / 60.0));
    if (c.capturingFx)
    {
        const bool liveFx = tracks[(size_t) t].liveFx.load (std::memory_order_relaxed);
        captureTrackFx (c, 0, liveFx ? trackFxState (t, s) : FxState {});
    }
    c.dubStart = c.dubEnd = 0;
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    c.canUndo = c.canRedo = false;
    c.undoPending = 0;
    c.pending = Pending::EndRecord;
    c.pendingAuto = true;
    c.stopAfterEnd = false;
    c.fireAt = pos + std::max<int64_t> (1, c.audio->capacity - lat);
    ++c.gen;
    ++c.contentVersion;
}

void Engine::requestEndRecord (int t, int s, bool stopAfter) noexcept
{
    auto& c = slot (t, s);
    const auto elapsed = pos - c.anchor;

    if (elapsed <= 0)
    {
        // pressed again on the very first sample: cancel
        c.state = ClipState::Empty;
        c.pending = Pending::None;
        c.recEnd = pos;
        return;
    }

    const auto unit = snapUnit();
    if (unit <= 0.0)
    {
        endRecord (t, s, elapsed, (double) elapsed);
        if (stopAfter)
            stopClip (c);
        return;
    }

    const auto limit = std::max<int64_t> (1, c.audio->capacity - c.recLatency);
    auto n = std::max<int64_t> (1, (int64_t) std::llround ((double) elapsed / unit));
    n = std::min (n, std::max<int64_t> (1, (int64_t) std::floor ((double) limit / unit)));
    const auto exact = (double) n * unit;
    const auto len = (int64_t) std::llround (exact);
    const auto end = (int64_t) std::llround (c.phase + exact);   // on the grid

    if (end > pos)
    {
        c.pending = Pending::EndRecord;
        c.pendingAuto = false;
        c.stopAfterEnd = stopAfter;
        c.fireAt = end;
        c.pendingLen = len;
        c.pendingExact = exact;
    }
    else
    {
        endRecord (t, s, len, exact);
        if (stopAfter)
            stopClip (c);
    }
}

void Engine::forceEndRecord (int t, int s) noexcept
{
    auto& c = slot (t, s);
    const auto elapsed = pos - c.anchor;
    if (elapsed <= 0)
    {
        c.state = ClipState::Empty;
        c.pending = Pending::None;
        c.recEnd = pos;
        return;
    }

    auto len = elapsed;
    auto exact = (double) elapsed;
    const auto unit = snapUnit();
    if (unit > 0.0)
    {
        // the take ends now: round down to whole units (never past what was recorded,
        // which would leave an unrecorded hole at the loop seam), at least one unit
        const auto n = std::max<int64_t> (1, (int64_t) std::floor ((double) elapsed / unit + 1.0e-9));
        exact = (double) n * unit;
        len = (int64_t) std::llround (exact);
    }
    if (len > c.audio->capacity)
    {
        len = c.audio->capacity;
        exact = (double) len;
    }
    endRecord (t, s, len, exact);
    stopClip (c);
}

void Engine::endRecord (int t, int s, int64_t len, double exact) noexcept
{
    auto& c = slot (t, s);
    c.length = std::max<int64_t> (1, std::min (len, c.audio->capacity));
    c.exactLen = (exact > 0.0 && std::abs (exact - (double) c.length) < 1.0) ? exact : (double) c.length;
    c.state = ClipState::Playing;
    c.capturingFx = false; // publish immutable motion now, then finish the dry input tail
    trimFxPoints (c.audio->fxAutomation, c.length);
    if (c.undo != nullptr)
        trimFxPoints (c.undo->fxAutomation, c.length);
    c.layerCount = 1;
    c.playbackGain.current = c.averageLevel();
    c.recEnd = pos + c.recLatency;   // keep capturing the latency tail
    c.pending = Pending::None;
    c.pendingAuto = false;
    ++c.gen;
    ++c.contentVersion;

    if (masterLength == 0)
        setMasterFromClip (c);
}

void Engine::requestPlay (int t, int s) noexcept
{
    auto& c = slot (t, s);
    if (c.state != ClipState::Stopped || c.length <= 0)
        return;

    const auto earliest = ensureRunning (false);
    const auto at = quantizedStart (earliest);
    if (at <= pos)
    {
        c.pending = Pending::None;
        startPlay (t, s);
    }
    else
    {
        c.pending = Pending::Play;
        c.fireAt = at;
    }
}

void Engine::startPlay (int t, int s) noexcept
{
    selectReplayScene (t, -1);
    stopOthersOnTrack (t, s);
    auto& c = slot (t, s);
    c.state = ClipState::Playing;
    c.playbackGain.current = c.averageLevel();
    c.anchor = pos;
    c.phase = gridPhase (pos);
    c.pending = Pending::None;
}

void Engine::startOverdub (Slot& c) noexcept
{
    if (c.length <= 0 || c.undoPending != 0)
        return;   // an undo/redo is being installed: the buffers must stay as they are

    c.state = ClipState::Overdubbing;

    if (c.dubEnd > pos && c.dubEnd != kForever)
    {
        // previous layer's latency tail still open: continue that layer
        c.dubEnd = kForever;
        return;
    }

    const auto lat = latencySamples;
    c.dubStart = pos + lat;
    c.dubEnd = kForever;
    c.dubLatency = lat;
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    c.canUndo = false;
    c.canRedo = false;
}

void Engine::endOverdub (Slot& c) noexcept
{
    c.state = ClipState::Playing;
    if (c.dubEnd == kForever)
        c.dubEnd = pos + c.dubLatency;
    ++c.contentVersion;
}

void Engine::stopClip (Slot& c) noexcept
{
    if (c.state == ClipState::Overdubbing)
        endOverdub (c);
    if (c.state == ClipState::Playing)
        c.state = ClipState::Stopped;
    c.pending = Pending::None;
}

void Engine::stopOthersOnTrack (int t, int exceptScene) noexcept
{
    for (int s = 0; s < kMaxScenes; ++s)
    {
        if (s == exceptScene)
            continue;

        auto& o = slot (t, s);
        switch (o.state)
        {
            case ClipState::Playing:
            case ClipState::Overdubbing: stopClip (o); break;
            case ClipState::Recording:   forceEndRecord (t, s); break;
            case ClipState::ArmedRecord: o.state = ClipState::Empty; o.pending = Pending::None; o.needsBuffers = false; break;
            case ClipState::Stopped:     o.pending = Pending::None; break;
            case ClipState::Empty:       break;
        }
    }
}

void Engine::stopTrack (int t) noexcept
{
    for (int s = 0; s < kMaxScenes; ++s)
    {
        auto& c = slot (t, s);
        switch (c.state)
        {
            case ClipState::Playing:
            case ClipState::Overdubbing:
            {
                const auto at = quantizedStart (pos);
                if (at <= pos)
                    stopClip (c);
                else
                {
                    c.pending = Pending::Stop;
                    c.fireAt = at;
                }
                break;
            }
            case ClipState::Recording:   requestEndRecord (t, s, true); break;
            case ClipState::ArmedRecord: c.state = ClipState::Empty; c.pending = Pending::None; c.needsBuffers = false; break;
            case ClipState::Stopped:     c.pending = Pending::None; break;
            case ClipState::Empty:       break;
        }
    }
}

void Engine::stopAll() noexcept
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& c = slot (t, s);
            switch (c.state)
            {
                case ClipState::Recording:   forceEndRecord (t, s); break;   // opens the rec latency tail
                case ClipState::Playing:
                case ClipState::Overdubbing: stopClip (c); break;           // opens the dub latency tail
                case ClipState::ArmedRecord: c.state = ClipState::Empty; c.needsBuffers = false; break;
                case ClipState::Stopped:
                case ClipState::Empty:       break;
            }
            c.pending = Pending::None;
        }
    }

    if (! running)
    {
        stopping = false;
        countInEnd = 0;
        closeCaptureWindows();
        return;
    }

    // Keep the transport going (silently) until the last latency tail has been captured,
    // then reset the timeline: the takes keep their last samples.
    auto tailEnd = pos;
    for (auto& row : slots)
        for (auto& c : row)
        {
            if (c.recEnd == kForever) c.recEnd = pos;   // defensive: nothing may stay open
            if (c.dubEnd == kForever) c.dubEnd = pos;
            if (c.recEnd > pos) tailEnd = std::max (tailEnd, c.recEnd);
            if (c.dubEnd > pos) tailEnd = std::max (tailEnd, c.dubEnd);
        }

    if (tailEnd > pos)
    {
        stopping = true;
        stopAt = tailEnd;
        countInEnd = 0;
    }
    else
    {
        finishStop();
    }
}

void Engine::finishStop() noexcept
{
    stopping = false;
    stopAt = 0;
    running = false;
    pos = 0;
    countInEnd = 0;
    metronome.reset();
    closeCaptureWindows();   // pos is back at 0: no window from the old timeline may reopen
}

void Engine::launchScene (int s) noexcept
{
    for (int t = 0; t < numTracks; ++t)
        if (slot (t, s).state == ClipState::Stopped)
            requestPlay (t, s);
}

void Engine::undoLayer (int t, int s, bool redo) noexcept
{
    auto& c = slot (t, s);
    if ((redo ? ! c.canRedo : ! c.canUndo) || c.undo == nullptr || c.length <= 0 || c.undoPending != 0)
        return;

    if (c.state == ClipState::Overdubbing)
        c.state = ClipState::Playing;
    c.dubEnd = std::min (c.dubEnd, pos);

    if (c.layerWritten >= c.length)
    {
        std::swap (c.audio, c.undo);   // full layer: O(1) pointer swap
        std::swap (c.layerCount, c.undoLayerCount);
        c.canUndo = redo;
        c.canRedo = ! redo;
        ++c.gen;
        ++c.contentVersion;
        return;
    }

    // Partial layer: the other version is rebuilt on the message thread (service()) and
    // installed with a pointer swap (UndoInstall). The audio thread does no O(n) work.
    UndoRequest req;
    req.track = t;
    req.scene = s;
    req.audio = c.audio;
    req.undo = c.undo;
    req.length = c.length;
    req.start = c.layerStartIdx;
    req.written = c.layerWritten;
    req.channels = c.channels;
    if (! undoRequests.push (req))
        return;

    c.undoPending = redo ? 2 : 1;
    c.canUndo = c.canRedo = false;
    ++c.gen;
}

void Engine::installUndo (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    if (c.undoPending == 0 || c.audio != cmd.expected || c.undo == nullptr)
    {
        retire (cmd.a);
        return;
    }

    const bool capturing = running && (c.recEnd > pos || c.dubEnd > pos);
    if (c.gen != cmd.gen || capturing)
    {
        // something was written after the copy was made: build it again
        retire (cmd.a);
        UndoRequest req;
        req.track = cmd.track;
        req.scene = cmd.scene;
        req.audio = c.audio;
        req.undo = c.undo;
        req.length = c.length;
        req.start = c.layerStartIdx;
        req.written = c.layerWritten;
        req.channels = c.channels;
        if (! undoRequests.push (req))
        {
            const bool redo = c.undoPending == 2;
            c.undoPending = 0;
            c.canUndo = ! redo;   // give the action back
            c.canRedo = redo;
        }
        return;
    }

    const bool redo = c.undoPending == 2;
    retire (c.undo);
    c.undo = c.audio;     // holds the version we just left (inside the layer region)
    c.audio = cmd.a;
    std::swap (c.layerCount, c.undoLayerCount);
    c.undoPending = 0;
    c.canUndo = redo;
    c.canRedo = ! redo;
    ++c.gen;
    ++c.contentVersion;
}

void Engine::clearSlot (int t, int s) noexcept
{
    if (trackMix[(size_t) t].replayScene == s)
        selectReplayScene (t, -1);
    auto& c = slot (t, s);
    retire (c.audio);
    retire (c.undo);
    const auto g = c.gen;
    const auto v = c.contentVersion;
    c = Slot {};
    c.gen = g + 1;
    c.contentVersion = v + 1;

    if (! anyClips())
        masterLength = 0;
}

void Engine::halve (Slot& c) noexcept
{
    if ((c.state != ClipState::Playing && c.state != ClipState::Stopped) || c.length < 2 || c.undoPending != 0)
        return;
    c.exactLen = c.exactLen / 2.0;
    c.length = std::clamp<int64_t> ((int64_t) std::llround (c.exactLen), 1, c.length);
    if (std::abs (c.exactLen - (double) c.length) >= 1.0)
        c.exactLen = (double) c.length;
    c.canUndo = c.canRedo = false;
    ++c.gen;
    ++c.contentVersion;
}

void Engine::install (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);

    // never replace a take that is being recorded or overdubbed
    const bool capturing = c.state == ClipState::Recording || c.state == ClipState::ArmedRecord
                            || c.state == ClipState::Overdubbing
                            || (running && (c.recEnd > pos || c.dubEnd > pos));
    if (capturing)
    {
        retire (cmd.a);
        retire (cmd.b);
        return;
    }

    retire (c.audio);
    retire (c.undo);
    const auto g = c.gen;
    const auto v = c.contentVersion;
    c = Slot {};
    c.gen = g + 1;
    c.contentVersion = v + 1;
    c.audio = cmd.a;
    c.undo = cmd.b;
    c.channels = cmd.channels;
    c.layerCount = std::max (1, cmd.layerCount);
    c.length = cmd.i64;
    c.exactLen = cmd.value > 0.0 ? cmd.value : (double) cmd.i64;
    c.state = ClipState::Stopped;

    if (masterLength == 0)
        setMasterFromClip (c);
}

void Engine::swapBuffers (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    const bool capturing = running && (c.recEnd > pos || c.dubEnd > pos);
    const bool ok = c.audio == cmd.expected && c.gen == cmd.gen
                     && (c.state == ClipState::Playing || c.state == ClipState::Stopped)
                     && ! capturing && c.undoPending == 0 && garbage.getFreeSpace() >= 2
                     && cmd.a != nullptr && cmd.a->capacity >= cmd.i64;

    if (! ok)
    {
        retire (cmd.a);
        retire (cmd.b);
        return;
    }

    retire (c.audio);
    retire (c.undo);
    c.audio = cmd.a;
    c.undo = cmd.b;
    if (c.length != cmd.i64)
        ++c.contentVersion;
    c.length = cmd.i64;
    if (cmd.value > 0.0)
        c.exactLen = cmd.value;
    if (std::abs (c.exactLen - (double) c.length) >= 1.0)
        c.exactLen = (double) c.length;
    if (! cmd.flag)
    {
        c.canUndo = c.canRedo = false;
        c.layerWritten = 0;
    }
    ++c.gen;
}

void Engine::resetAll() noexcept
{
    stopAll();
    if (stopping)
        finishStop();
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            clearSlot (t, s);
    masterLength = 0;
    origin = 0;
    selTrack = selScene = 0;
}

void Engine::tapTempo() noexcept
{
    if (lastTapClock >= 0)
    {
        const auto iv = clock - lastTapClock;
        if (iv <= 0 || iv > (int64_t) (2.0 * sampleRate))
        {
            numTapIntervals = 0;
        }
        else
        {
            for (int i = (int) tapIntervals.size() - 1; i > 0; --i)
                tapIntervals[(size_t) i] = tapIntervals[(size_t) i - 1];
            tapIntervals[0] = iv;
            numTapIntervals = std::min (numTapIntervals + 1, (int) tapIntervals.size());

            double sum = 0;
            for (int i = 0; i < numTapIntervals; ++i)
                sum += (double) tapIntervals[(size_t) i];
            const auto avg = sum / numTapIntervals;
            // beat = 1/denominator note: beatLen = sr*60/bpm*4/den
            setTempo (std::clamp (sampleRate * 240.0 / ((double) denominator * avg), 30.0, 300.0));
        }
    }
    lastTapClock = clock;
}

//==============================================================================
void Engine::doAction (Action a) noexcept
{
    switch (a)
    {
        case Action::Cycle:           cycle (selTrack, selScene); break;
        case Action::StopTrack:       stopTrack (selTrack); break;
        case Action::StopAll:         stopAll(); break;
        case Action::Undo:            undoLayer (selTrack, selScene, false); break;
        case Action::Redo:            undoLayer (selTrack, selScene, true); break;
        case Action::PrevTrack:       selTrack = std::max (0, selTrack - 1); break;
        case Action::NextTrack:       selTrack = std::min (numTracks - 1, selTrack + 1); break;
        case Action::PrevScene:       selScene = std::max (0, selScene - 1); break;
        case Action::NextScene:       selScene = std::min (numScenes - 1, selScene + 1); break;
        case Action::LaunchScene:     launchScene (selScene); break;
        case Action::ToggleMetronome:
            if (! running || stopping)
            {
                metronomeOn = true;
                ensureRunning (false);
            }
            else
            {
                metronomeOn = ! metronomeOn;
            }
            break;
        case Action::TapTempo:        tapTempo(); break;
        case Action::ClearSlot:       clearSlot (selTrack, selScene); break;
        case Action::CycleTrack1:
        case Action::CycleTrack2:
        case Action::CycleTrack3:
        case Action::CycleTrack4:
        case Action::CycleTrack5:
        case Action::CycleTrack6:
        case Action::CycleTrack7:
        case Action::CycleTrack8:
        {
            const auto t = (int) a - (int) Action::CycleTrack1;
            if (t < numTracks)
            {
                selTrack = t;   // the highlight follows the feet
                cycle (t, selScene);
            }
            break;
        }
        case Action::ToggleExpressionTarget:
            exprTarget = exprTarget == ExpressionTarget::TrackVolume ? ExpressionTarget::Feedback
                                                                     : ExpressionTarget::TrackVolume;
            fbvPerformance.setToeActive (BoardMode::Loop, exprTarget == ExpressionTarget::Feedback);
            break;
        case Action::ToggleBoardMode: fbvPerformance.toggleMode(); break;
        case Action::ToggleBoardOverlay: fbvPerformance.requestOverlay(); break;
        case Action::ShowTuner: fbvPerformance.setTunerActive (true); break;
        case Action::DismissTuner: fbvPerformance.setTunerActive (false); break;
        case Action::ClearTrack1:
        case Action::ClearTrack2:
        case Action::ClearTrack3:
        case Action::ClearTrack4:
        {
            const auto track = (int) a - (int) Action::ClearTrack1;
            if (track < numTracks)
                clearSlot (track, selScene);
            break;
        }
        case Action::ToggleFxExpression:
            fbvPerformance.setToeActive (BoardMode::Fx, ! fbvPerformance.toeActive (BoardMode::Fx));
            break;
        case Action::RecallPreset1:
        case Action::RecallPreset2:
        case Action::RecallPreset3:
        case Action::RecallPreset4:
        case Action::PrevPresetBank:
        case Action::NextPresetBank:
        case Action::TapDelay:
            fbvPerformance.requestFx();
            break;
        case Action::ToggleDrive:
        case Action::ToggleChorus:
        case Action::ToggleDelay:
        case Action::ToggleReverb:
        {
            constexpr std::array types { FxType::Drive, FxType::Chorus, FxType::Delay, FxType::Reverb };
            const auto effect = types[(size_t) ((int) a - (int) Action::ToggleDrive)];
            auto* chain = liveTrackChain (monitoredTrack());
            if (chain == nullptr || ! chain->toggleEffect (effect))
                fbvPerformance.requestFx();
            break;
        }
        case Action::Count: break;
    }
}

void Engine::applyContinuous (Continuous c, float v) noexcept
{
    const auto vol = v * v; // simple audio taper; full travel = unity
    switch (c)
    {
        case Continuous::SelectedTrackVolume: tracks[(size_t) selTrack].volume.store (vol); break;
        case Continuous::MasterVolume:        masterVolumeTarget.store (vol); break;
        case Continuous::OverdubFeedback:     feedbackTarget.store (v); break;
        case Continuous::MetronomeLevel:      metronomeLevelTarget.store (metronomeGainFromDb (-60.0f + 66.0f * v)); break;
        case Continuous::Expression:
            if (exprTarget == ExpressionTarget::TrackVolume)
                tracks[(size_t) selTrack].volume.store (vol);
            else
                feedbackTarget.store (v);
            break;
        case Continuous::FxExpression:
        {
            if (fbvPerformance.toeActive (BoardMode::Fx))
                inputMonitorTarget.store (vol);
            else
            {
                auto* stack = dynamic_cast<MixerFxStack*> (liveTrackChain (monitoredTrack()));
                if (stack == nullptr || ! stack->setWahPosition (v))
                    fbvPerformance.requestFx();
            }
            break;
        }
        case Continuous::Count: break;
    }
}

void Engine::finishLearn (TriggerMode m) noexcept
{
    const auto entry = learnObserving;
    const auto candidate = learnCandidate;
    const auto e = midiMapping.updateEntry (entry, [candidate, m] (MappingEntry& x)
    {
        x.used = true;
        x.valid = true;
        x.binding = candidate;
        x.binding.mode = m;
    });

    Learned l { entry, e.pack(), -1, 0 };
    if (learnExclude.load())
    {
        // wizard: the switch now belongs to its board slot; a generic mapping of the same
        // control is taken over (the panel tells the user)
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
        {
            if (i == entry)
                continue;
            const auto o = midiMapping.getEntry (i);
            if (! (o.used && o.valid && o.boardSlot == BoardSlot::None && o.binding.sameControl (candidate)))
                continue;
            midiMapping.updateEntry (i, [] (MappingEntry& x) { x.valid = false; });
            if (l.stolen < 0)
            {
                l.stolen = i;
                l.stolenPacked = o.pack();
            }
        }
    }
    learnedFifo.push (l);

    auto expected = entry;
    learnEntry.compare_exchange_strong (expected, -1);
    learnObserving = -1;
}

void Engine::handleMidi (const uint8_t* data, int size) noexcept
{
    // the trailing release of a switch that was held through the toggle-detect window
    if (suppressUntil >= 0)
    {
        MidiBinding ctl;
        int value = 0;
        if (MidiBinding::identify (data, size, ctl, value) && ctl.sameControl (suppressControl))
        {
            const bool inTime = clock <= suppressUntil;
            suppressUntil = -1;
            if (inTime && value <= 63)
                return;
        }
        else if (clock > suppressUntil)
        {
            suppressUntil = -1;
        }
    }

    const auto le = learnEntry.load();

    if (learnObserving >= 0)
    {
        if (le != learnObserving)
        {
            learnObserving = -1;   // cancelled or retargeted
        }
        else
        {
            MidiBinding ctl;
            int value = 0;
            if (MidiBinding::identify (data, size, ctl, value) && ctl.sameControl (learnCandidate) && value <= 63)
                finishLearn (TriggerMode::Press);   // release followed the press: momentary switch
            return;
        }
    }

    if (le >= 0 && le < MidiMapping::kMaxEntries)
    {
        MidiBinding ctl;
        int value = 0;
        if (! MidiBinding::identify (data, size, ctl, value))
            return;

        const auto e = midiMapping.getEntry (le);
        if (e.target.isContinuous() && ctl.type != MidiBinding::Type::CC)
            return;
        if (learnExclude.load() && midiMapping.isControlUsedByBoard (ctl, le))
            return;

        learnCandidate = ctl;
        learnObserving = le;

        if (e.target.isContinuous() || ctl.type != MidiBinding::Type::CC)
            finishLearn (TriggerMode::Press);
        else if (value <= 63)
            finishLearn (TriggerMode::AnyChange);   // first message was "off": toggle switch
        else
            learnDeadline = clock + (int64_t) std::llround (kToggleDetectSeconds * sampleRate);
        return;
    }

    const auto modeAtPress = fbvPerformance.mode();
    MidiMatch matches[16];
    const auto n = midiMapping.match (data, size, matches, 16, modeAtPress);
    for (int i = 0; i < n; ++i)
    {
        const auto& hit = matches[i];
        const auto slot = hit.mapping.boardSlot;
        if (hit.released)
        {
            fbvPerformance.release (slot, hit.mapping.binding);
            continue;
        }

        const bool dismissTuner = slot == BoardSlot::Tap && fbvPerformance.tunerActive();
        if (slot != BoardSlot::None && ! hit.target.isContinuous())
        {
            const auto hold = dismissTuner ? Action::Count : hit.mapping.holdFor (modeAtPress);
            const auto deadline = clock + (int64_t) std::llround (0.6 * sampleRate);
            if (! fbvPerformance.press (hit, hold, deadline, selScene))
                continue;
        }

        transportStatus.lastMidiEntry.store (hit.entry, std::memory_order_relaxed);
        transportStatus.midiHits.fetch_add (1, std::memory_order_relaxed);

        if (dismissTuner)
        {
            fbvPerformance.setTunerActive (false);
        }
        else if (hit.target.isContinuous())
        {
            if (slot == BoardSlot::ExpressionPedal || slot == BoardSlot::ExpressionPedal2)
            {
                fbvPerformance.setPedalPosition (hit.value);
                if (hit.target.getContinuous() == Continuous::Expression)
                {
                    // The two physical pedal modes may send distinct CCs.
                    if (slot == BoardSlot::ExpressionPedal2)
                        exprTarget = ExpressionTarget::Feedback;
                    else if (const auto other = midiMapping.findBoardEntry (BoardSlot::ExpressionPedal2);
                             other >= 0 && midiMapping.getEntry (other).valid)
                        exprTarget = ExpressionTarget::TrackVolume;
                    fbvPerformance.setToeActive (BoardMode::Loop, exprTarget == ExpressionTarget::Feedback);
                }
                else if (hit.target.getContinuous() == Continuous::FxExpression)
                {
                    if (slot == BoardSlot::ExpressionPedal2)
                        fbvPerformance.setToeActive (BoardMode::Fx, true);
                    else if (const auto other = midiMapping.findBoardEntry (BoardSlot::ExpressionPedal2);
                             other >= 0 && midiMapping.getEntry (other).valid)
                        fbvPerformance.setToeActive (BoardMode::Fx, false);
                }
            }
            applyContinuous (hit.target.getContinuous(), hit.value);
        }
        else
        {
            doAction (hit.target.getAction());
        }
    }
}

void Engine::fireFbvHolds() noexcept
{
    fbvPerformance.fireDue (clock, midiMapping, [this] (Action action, int scene)
    {
        if (action >= Action::ClearTrack1 && action <= Action::ClearTrack4)
        {
            const auto track = (int) action - (int) Action::ClearTrack1;
            if (track < numTracks && scene < numScenes)
                clearSlot (track, scene);
        }
        else
        {
            doAction (action);
        }
    });
}

void Engine::handleCommand (const Command& c) noexcept
{
    const auto validSlot = c.track >= 0 && c.track < kMaxTracks && c.scene >= 0 && c.scene < kMaxScenes;

    switch (c.type)
    {
        case Command::Type::None: break;
        case Command::Type::Action:
            if (c.i64 >= 0 && c.i64 < kNumActions)
                doAction ((Action) c.i64);
            break;
        case Command::Type::Cycle:       if (validSlot) cycle (c.track, c.scene); break;
        case Command::Type::Launch:      if (validSlot) requestPlay (c.track, c.scene); break;
        case Command::Type::StopTrack:   if (validSlot) stopTrack (c.track); break;
        case Command::Type::StopAll:     stopAll(); break;
        case Command::Type::LaunchScene: if (validSlot) launchScene (c.scene); break;
        case Command::Type::Undo:        if (validSlot) undoLayer (c.track, c.scene, false); break;
        case Command::Type::Redo:        if (validSlot) undoLayer (c.track, c.scene, true); break;
        case Command::Type::Select:
            selTrack = std::clamp (c.track, 0, numTracks - 1);
            selScene = std::clamp (c.scene, 0, numScenes - 1);
            break;
        case Command::Type::Clear:       if (validSlot) clearSlot (c.track, c.scene); break;
        case Command::Type::Halve:       if (validSlot) halve (slot (c.track, c.scene)); break;
        case Command::Type::Install:
            if (validSlot) install (c);
            else { retire (c.a); retire (c.b); }
            break;
        case Command::Type::SwapBuffers:
            if (validSlot) swapBuffers (c);
            else { retire (c.a); retire (c.b); }
            break;
        case Command::Type::UndoInstall:
            if (validSlot) installUndo (c);
            else retire (c.a);
            break;
        case Command::Type::TransportPlay: ensureRunning (false); break;
        case Command::Type::SetTempo:      setTempo (std::clamp (c.value, 20.0, 400.0)); break;
        case Command::Type::SetTimeSignature:
            numerator = (int) std::clamp<int64_t> (c.i64, 1, 32);
            denominator = std::clamp (c.channels, 1, 32);
            setTempo (bpm);   // free mode: keep whole bars in the master loop
            break;
        case Command::Type::SetRecordingPreset:
            mode = (LoopMode) std::clamp (c.track, 0, 1);
            countInBars = std::clamp (c.scene, 0, 4);
            numerator = (int) std::clamp<int64_t> (c.i64, 1, 32);
            denominator = std::clamp (c.channels, 1, 32);
            quantize = Quantize::Bar;
            freeBars = 0;
            setTempo (bpm);
            break;
        case Command::Type::SetQuantize:   quantize = (Quantize) std::clamp<int64_t> (c.i64, 0, 3); break;
        case Command::Type::SetMode:
            mode = (LoopMode) std::clamp<int64_t> (c.i64, 0, 1);
            setTempo (bpm);
            break;
        case Command::Type::SetCountIn:    countInBars = (int) std::clamp<int64_t> (c.i64, 0, 4); break;
        case Command::Type::SetFreeBars:   freeBars = (int) std::clamp<int64_t> (c.i64, 0, 64); break;
        case Command::Type::SetMetronome:  metronomeOn = c.i64 != 0; break;
        case Command::Type::SetMetronomeLevel:
            metronomeLevelTarget.store ((float) std::clamp (c.value, 0.0, (double) metronomeGainFromDb (6.0f)));
            break;
        case Command::Type::SetMetronomeOutput:
            metronomeRoutes[0] = { (int) std::clamp<int64_t> (c.i64, 0, kMaxDeviceChannels - 2), 2, 0.0f, true };
            metronomeRouteGains[0] = 1.0f;
            break;
        case Command::Type::SetMetronomeRoute:
            if (c.track >= 0 && c.track < kMetronomeRouteCount)
            {
                const auto i = (size_t) c.track;
                const auto channels = std::clamp (c.channels, 1, 2);
                const auto channel = (int) std::clamp<int64_t> (c.i64, 0, kMaxDeviceChannels - channels);
                const auto levelDb = (float) std::clamp (c.value, -60.0, 6.0);
                metronomeRoutes[i] = { channel, channels, levelDb, c.flag };
                metronomeRouteGains[i] = c.flag ? metronomeGainFromDb (levelDb) : 0.0f;
            }
            break;
        case Command::Type::SetMetronomeBeat:
            if (c.track >= 0 && c.track < kMetronomeBeatCount)
                metronomeBeats[(size_t) c.track] = (MetronomeBeat) std::clamp<int64_t> (c.i64, 0, 2);
            break;
        case Command::Type::SetMetronomeSound:
            metronomeSound = (MetronomeSound) std::clamp<int64_t> (c.i64, 0, 2);
            break;
        case Command::Type::SetMetronomeTiming:
            metronomeTiming = (MetronomeTiming) std::clamp<int64_t> (c.i64, 0, 2);
            break;
        case Command::Type::SetMetronomeSubdivision:
            metronomeSubdivision = (MetronomeSubdivision) std::clamp<int64_t> (c.i64, 0, 3);
            break;
        case Command::Type::SetMetronomeAccentLevel:
            metronomeAccentDb = (float) std::clamp (c.value, -60.0, 6.0);
            metronomeAccentGain = metronomeGainFromDb (metronomeAccentDb);
            break;
        case Command::Type::SetMetronomeSubdivisionLevel:
            metronomeSubdivisionDb = (float) std::clamp (c.value, -60.0, 0.0);
            metronomeSubdivisionGain = metronomeGainFromDb (metronomeSubdivisionDb);
            break;
        case Command::Type::SetFeedback:   feedbackTarget.store ((float) std::clamp (c.value, 0.0, 1.0)); break;
        case Command::Type::SetDeviceLatency:
            latency.inputSamples = (int) c.i64;
            latency.outputSamples = c.channels;
            latencySamples = latency.totalSamples (sampleRate);
            break;
        case Command::Type::SetCalibration:
            latency.calibrationMs = c.value;
            latencySamples = latency.totalSamples (sampleRate);
            break;
        case Command::Type::SetGridSize:
            numTracks = std::clamp (c.track, 1, kMaxTracks);
            numScenes = std::clamp (c.scene, 1, kMaxScenes);
            for (int t = 0; t < kMaxTracks; ++t)
                for (int s = 0; s < kMaxScenes; ++s)
                    if ((t >= numTracks || s >= numScenes) && slot (t, s).state != ClipState::Empty)
                        clearSlot (t, s);
            selTrack = std::min (selTrack, numTracks - 1);
            selScene = std::min (selScene, numScenes - 1);
            break;
        case Command::Type::SetMasterLength:
            masterLength = std::max<int64_t> (0, c.i64);
            setTempo (bpm);
            break;
        case Command::Type::ResetAll:        resetAll(); break;
    }
}

//==============================================================================
void Engine::firePending() noexcept
{
    if (stopping)
        return;   // Stop All cleared every pending action; nothing new starts in the tail

    for (int t = 0; t < numTracks; ++t)
    {
        for (int s = 0; s < numScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.pending == Pending::None || c.fireAt > pos)
                continue;

            const auto p = c.pending;
            c.pending = Pending::None;

            switch (p)
            {
                case Pending::Record:
                    if (c.state == ClipState::ArmedRecord)
                    {
                        if (c.audio == nullptr && ! takeFromPool (c.audio, c.undo))
                        {
                            c.needsBuffers = true;      // still waiting: try again later
                            c.pending = Pending::Record;
                            c.fireAt = retryRecordAt();
                        }
                        else
                        {
                            startRecord (t, s);
                        }
                    }
                    break;
                case Pending::EndRecord:
                    if (c.state == ClipState::Recording)
                    {
                        const auto stop = c.stopAfterEnd;
                        if (c.pendingAuto)
                        {
                            // capacity limit reached: keep whole snap units like a press would
                            auto len = pos - c.anchor;
                            auto exact = (double) len;
                            const auto unit = snapUnit();
                            if (unit > 0.0)
                            {
                                const auto limit = std::max<int64_t> (1, c.audio->capacity - c.recLatency);
                                const auto n = std::max<int64_t> (1, (int64_t) std::floor ((double) limit / unit));
                                exact = (double) n * unit;
                                len = std::min ((int64_t) std::llround (exact), c.audio->capacity);
                            }
                            endRecord (t, s, len, exact);
                        }
                        else
                        {
                            endRecord (t, s, c.pendingLen, c.pendingExact);
                        }
                        if (stop)
                            stopClip (c);
                    }
                    break;
                case Pending::Play:
                    if (c.state == ClipState::Stopped)
                        startPlay (t, s);
                    break;
                case Pending::Stop:
                    stopClip (c);
                    break;
                case Pending::None:
                    break;
            }
        }
    }
}

int64_t Engine::earliestPending() const noexcept
{
    auto best = kForever;
    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
        {
            const auto& c = slots[(size_t) t][(size_t) s];
            if (c.pending != Pending::None)
                best = std::min (best, c.fireAt);
        }
    if (stopping)
        best = std::min (best, stopAt);
    return best;
}

const float* Engine::inPtr (int ch) const noexcept
{
    if (ch < 0 || ch >= kMaxDeviceChannels)
        return nullptr;
    const auto idx = inMap[(size_t) ch];
    return (idx >= 0 && idx < curNumIn) ? curIn[idx] : nullptr;
}

float* Engine::outPtr (int ch) const noexcept
{
    if (ch < 0 || ch >= kMaxDeviceChannels)
        return nullptr;
    const auto idx = outMap[(size_t) ch];
    return (idx >= 0 && idx < curNumOut) ? curOut[idx] : nullptr;
}

void Engine::computeMonitorOwners() noexcept
{
    // Several tracks usually record the same guitar input. Monitoring is on for every
    // track by default, but each physical input channel is heard only once: through the
    // selected track if it monitors that channel, otherwise through the lowest such track.
    // A stereo track whose one channel is already heard elsewhere monitors only the other.
    std::array<bool, kMaxDeviceChannels> claimed {};
    monitorMask.fill (0);

    auto claim = [this, &claimed] (int t)
    {
        const auto& tp = tracks[(size_t) t];
        const auto inCh = tp.inputChannel.load (std::memory_order_relaxed);
        const auto stereo = tp.stereoInput.load (std::memory_order_relaxed);
        auto isFree = [&claimed] (int ch) { return ch >= 0 && ch < kMaxDeviceChannels && ! claimed[(size_t) ch]; };

        uint8_t mask = 0;
        if (stereo)
        {
            if (isFree (inCh))     mask |= 1;
            if (isFree (inCh + 1)) mask |= 2;
        }
        else if (isFree (inCh))
        {
            mask = 3;   // mono input feeds both sides of the bus
        }

        if ((mask & 1) != 0) claimed[(size_t) inCh] = true;
        if (stereo && (mask & 2) != 0) claimed[(size_t) (inCh + 1)] = true;
        monitorMask[(size_t) t] = mask;
    };

    if (selTrack < numTracks && tracks[(size_t) selTrack].monitor.load (std::memory_order_relaxed))
        claim (selTrack);

    for (int t = 0; t < numTracks; ++t)
        if (t != selTrack && tracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            claim (t);
}

void Engine::prepareLoopMix (bool anySolo) noexcept
{
    constexpr auto relaxed = std::memory_order_relaxed;
    std::array<bool, kMixerBusCount> busAudible {};
    // Downstream routing is already resolved when an upstream bus reads it.
    for (auto bus = busOrder.rbegin(); bus != busOrder.rend(); ++bus)
    {
        const auto index = (size_t) *bus;
        const auto destination = busDestination (activeBusRoutes, *bus);
        const auto downstream = isMixerBus (destination);
        busOutputChannels[index] = downstream ? busOutputChannels[(size_t) destination]
                                              : buses[index].outputChannel.load (relaxed);
        busAudible[index] = ! buses[index].mute.load (relaxed)
                            && (! downstream || busAudible[(size_t) destination]);
    }

    std::array<int, kMaxDeviceChannels> stacks {};
    std::array<int, kMaxTracks> destinations {};
    std::array<bool, kMaxTracks> starting {};
    destinations.fill (-1);
    for (int track = 0; track < numTracks; ++track)
    {
        const auto index = (size_t) track;
        const auto& params = tracks[index];
        auto& mix = trackMix[index];
        mix.bus = params.outputBus.load (std::memory_order_acquire);
        mix.channel = params.outputChannel.load (relaxed);
        mix.audible = ! params.mute.load (relaxed) && (! anySolo || params.solo.load (relaxed));
        const auto wasPlaying = mix.playing;
        mix.playing = false;
        if (running && ! stopping)
            for (int scene = 0; scene < numScenes && ! mix.playing; ++scene)
            {
                const auto& clip = slot (track, scene);
                mix.playing = (clip.state == ClipState::Playing || clip.state == ClipState::Overdubbing) && clip.length > 0;
            }
        starting[index] = mix.playing && ! wasPlaying;

        if (! mix.playing || ! mix.audible)
            continue;
        const auto grouped = isMixerBus (mix.bus);
        const auto output = grouped ? busOutputChannels[(size_t) mix.bus] : mix.channel;
        if (output >= 0 && output < kMaxDeviceChannels && (! grouped || busAudible[(size_t) mix.bus]))
        {
            destinations[index] = output;
            ++stacks[(size_t) output];
        }
    }

    for (int track = 0; track < numTracks; ++track)
    {
        const auto index = (size_t) track;
        auto& mix = trackMix[index];
        const auto output = destinations[index];
        mix.level = output >= 0 ? 1.0f / (float) stacks[(size_t) output] : 1.0f;
        if (starting[index] || ! mix.playing)
            mix.gain.current = mix.level;
    }
}

InputProcessor* Engine::activeTrackChain (int track, int scene) const noexcept
{
    const auto index = (size_t) track;
    if (auto* chain = sceneTrackChains[index][(size_t) scene].active)
        return chain;
    return trackChains[index].active;
}

InputProcessor* Engine::liveTrackChain (int track) const noexcept
{
    for (int scene = 0; scene < numScenes; ++scene)
    {
        const auto state = slots[(size_t) track][(size_t) scene].state;
        if (state == ClipState::Recording || state == ClipState::Overdubbing)
            return activeTrackChain (track, scene);
    }
    return activeTrackChain (track, selScene);
}

FxState Engine::trackFxState (int track, int scene) const noexcept
{
    if (const auto* fx = dynamic_cast<const MixerFxStack*> (activeTrackChain (track, scene)))
        return fx->snapshot();
    return {};
}

void Engine::captureTrackFx (Slot& clip, int64_t sample, const FxState& state) noexcept
{
    auto& automation = clip.audio->fxAutomation;
    if (automation.count > 0)
    {
        const auto& last = automation.points[(size_t) (automation.count - 1)];
        if (sample < last.sample || state == last.state)
            return;
        if (sample > last.sample)
        {
            if (sample - last.sample < clip.fxPointSpacing && ! discreteFxChange (last.state, state))
                return;

            if (automation.count == kMaxFxAutomationPoints)
            {
                const auto capacity = clip.audio->capacity;
                clip.fxPointSpacing = clip.fxPointSpacing >= capacity / 2 ? capacity : clip.fxPointSpacing * 2;
                thinFxPoints (automation, clip.fxPointSpacing, kMaxFxAutomationPoints * 3 / 4);
                if (clip.undo != nullptr)
                    std::copy_n (automation.points.begin(), automation.count, clip.undo->fxAutomation.points.begin());
            }
        }
    }

    if (appendFxPoint (automation, sample, state) && clip.undo != nullptr)
    {
        auto& undo = clip.undo->fxAutomation;
        const auto index = (size_t) (automation.count - 1);
        undo.points[index] = automation.points[index];
        undo.count = automation.count;
    }
}

void Engine::renderReplayFx (int track, int scene, const FxAutomation* automation,
                             float* left, float* right, int n) noexcept
{
    auto* replay = static_cast<MixerFxPlayback*> (replayChains[(size_t) track].active);
    if (replay == nullptr)
        return;

    const auto renderPart = [replay, left, right] (int start, int end)
    {
        float* channels[] { left + start, right + start };
        replay->process (channels, 2, end - start);
    };

    if (automation == nullptr || automation->count == 0)
    {
        replay->setState (trackFxState (track, scene));
        renderPart (0, n);
        return;
    }

    // The loop cursor that filled the dry signal also supplies the relative sample indices.
    // At a wrap, start the event scan again and keep the playback rack's independent history.
    int currentPoint = -1;
    int appliedPoint = -2;
    int segmentStart = 0;
    int64_t previousSample = kForever;
    const auto points = automation->points.begin();
    const auto end = points + automation->count;
    for (int i = 0; i < n; ++i)
    {
        const auto sample = scratchReplayPhase[(size_t) i];
        if (sample < previousSample)
        {
            const auto next = std::upper_bound (points, end, sample, [] (int64_t phase, const FxAutomationPoint& point)
            {
                return phase < point.sample;
            });
            currentPoint = (int) (next - points) - 1;
        }
        previousSample = sample;
        while (currentPoint + 1 < automation->count && points[currentPoint + 1].sample <= sample)
            ++currentPoint;
        if (currentPoint == appliedPoint)
            continue;

        if (i > segmentStart)
            renderPart (segmentStart, i);
        appliedPoint = currentPoint;
        segmentStart = i;
        if (currentPoint >= 0)
            replay->setState (points[currentPoint].state);
        else
            replay->setState ({});
    }
    renderPart (segmentStart, n);
}

void Engine::selectReplayScene (int track, int scene) noexcept
{
    const auto index = (size_t) track;
    auto& replayScene = trackMix[index].replayScene;
    if (scene == replayScene)
        return;

    if (auto* replay = static_cast<MixerFxPlayback*> (replayChains[index].active))
        replay->setState ({});
    replayScene = scene;
}

void Engine::renderTrack (int t, int off, int n) noexcept
{
    const auto index = (size_t) t;
    auto& tp = tracks[index];
    auto& mix = trackMix[index];
    const auto vol = tp.volume.load (std::memory_order_relaxed);
    const auto pan = tp.pan.load (std::memory_order_relaxed);
    const auto targetL = mix.audible ? vol * std::min (1.0f, 1.0f - pan) : 0.0f;
    const auto targetR = mix.audible ? vol * std::min (1.0f, 1.0f + pan) : 0.0f;

    const auto inCh = tp.inputChannel.load (std::memory_order_relaxed);
    const auto stereoIn = tp.stereoInput.load (std::memory_order_relaxed);
    const float* inL = inPtr (inCh);
    const float* inR = stereoIn ? inPtr (inCh + 1) : nullptr;
    const bool liveFx = tp.liveFx.load (std::memory_order_relaxed);
    const bool replayFx = tp.replayFx.load (std::memory_order_relaxed);
    const bool replayChanges = tp.replayFxChanges.load (std::memory_order_relaxed);

    // 1. input -> trim -> scratch (dry)
    float* x0 = scratchIn[0].data();
    float* x1 = scratchIn[1].data();
    auto& trim = inputTrimSm[index];
    const auto trimTarget = mixerGain (tp.inputTrim.load (std::memory_order_relaxed), 4.0f);
    auto& inputPeak = inputPeaks[index];
    for (int i = 0; i < n; ++i)
    {
        const auto gain = trim.next (trimTarget, smoothCoeff);
        x0[i] = inL != nullptr ? inL[off + i] * gain : 0.0f;
        x1[i] = stereoIn ? (inR != nullptr ? inR[off + i] * gain : 0.0f) : x0[i];
        inputPeak.observe (x0[i], x1[i]);
    }

    // 2. The looper always captures the trimmed dry input and collects dry playback.
    float* b0 = scratchBus[0].data();
    float* b1 = scratchBus[1].data();
    std::fill (b0, b0 + n, 0.0f);
    std::fill (b1, b1 + n, 0.0f);
    int playingScene = -1;

    if (running)
    {
        const auto* fb = scratchFeedback.data();
        for (int s = 0; s < numScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.audio == nullptr)
                continue;

            if (c.state == ClipState::Recording && c.capturingFx)
            {
                const auto recordedSample = std::max (pos, c.recStart) - c.recLatency - c.anchor;
                captureTrackFx (c, recordedSample, liveFx ? trackFxState (t, s) : FxState {});
            }

            const bool playing = ! stopping && (c.state == ClipState::Playing || c.state == ClipState::Overdubbing)
                                  && c.length > 0;
            const bool automated = playing && replayFx && replayChanges
                                   && ! c.audio->legacyPrintedFx && c.audio->fxAutomation.count > 0;
            if (playing)
                playingScene = s;
            const bool rec = c.recEnd > pos && c.recStart < pos + n;
            const bool dub = c.length > 0 && c.dubEnd > pos && c.dubStart < pos + n;
            if (! playing && ! rec && ! dub)
                continue;

            float* a0 = c.audio->channel (0);
            float* a1 = c.channels > 1 ? c.audio->channel (1) : nullptr;
            const bool haveUndo = c.undo != nullptr && c.undo->capacity >= c.length && c.undo->numChannels >= c.channels;
            float* u0 = haveUndo ? c.undo->channel (0) : nullptr;
            float* u1 = (haveUndo && c.channels > 1) ? c.undo->channel (1) : nullptr;
            const auto recLimit = c.length > 0 ? c.length : c.audio->capacity;
            const bool fractional = c.length > 0 && c.exactLen > 0.0 && c.fractional();
            LoopCursor playCur, dubCur;
            if (fractional)
            {
                initCursor (c, pos, playCur);
                initCursor (c, pos - c.dubLatency, dubCur);
            }
            bool wrote = false;
            auto averageLevel = c.averageLevel();

            for (int i = 0; i < n; ++i)
            {
                const auto p = pos + i;

                if (playing)
                {
                    const auto idx = fractional ? cursorIndex (c, playCur, p) : wrapIndex (p - c.anchor, c.length);
                    if (automated)
                        scratchReplayPhase[(size_t) i] = idx;
                    const auto gain = c.playbackGain.next (averageLevel, smoothCoeff);
                    const auto v0 = a0[idx];
                    b0[i] += v0 * gain;
                    b1[i] += (a1 != nullptr ? a1[idx] : v0) * gain;
                }

                if (rec && p >= c.recStart && p < c.recEnd)
                {
                    const auto w = p - c.recLatency - c.anchor;
                    if (w >= 0 && w < recLimit)
                    {
                        a0[w] = x0[i];
                        if (a1 != nullptr) a1[w] = x1[i];
                        wrote = true;
                    }
                }
                else if (dub && p >= c.dubStart && p < c.dubEnd)
                {
                    const auto w = fractional ? cursorIndex (c, dubCur, p - c.dubLatency)
                                              : wrapIndex (p - c.dubLatency - c.anchor, c.length);
                    if (c.layerWritten < c.length)
                    {
                        if (c.layerWritten == 0)
                        {
                            c.layerStartIdx = w;
                            c.undoLayerCount = c.layerCount;
                            c.layerCount += c.layerCount < std::numeric_limits<int>::max();
                            averageLevel = c.averageLevel();
                        }
                        if (u0 != nullptr) u0[w] = a0[w];
                        if (u1 != nullptr) u1[w] = a1[w];
                        ++c.layerWritten;
                    }
                    a0[w] = a0[w] * fb[i] + x0[i];
                    if (a1 != nullptr) a1[w] = a1[w] * fb[i] + x1[i];
                    wrote = true;
                    c.canUndo = u0 != nullptr;
                    c.canRedo = false;
                }
            }

            if (wrote)
                ++c.gen;
        }
    }

    // 3. Apply the independent playback rack before mixing in live monitoring.
    const auto* playing = playingScene >= 0 ? slot (t, playingScene).audio : nullptr;
    const bool appliesReplay = replayFx && playing != nullptr && ! playing->legacyPrintedFx;
    selectReplayScene (t, appliesReplay ? playingScene : -1);
    if (appliesReplay)
    {
        const auto* motion = replayChanges ? &playing->fxAutomation : nullptr;
        renderReplayFx (t, playingScene, motion, b0, b1, n);
    }

    // 4. Mix loops at the track's volume/pan/mute/solo and input at the monitor level.
    //    (own control), crossfaded when the monitor owner changes
    const auto mask = monitorMask[(size_t) t];
    auto& monL = monLSm[(size_t) t];
    auto& monR = monRSm[(size_t) t];
    const auto monTargetL = (mask & 1) != 0 ? 1.0f : 0.0f;
    const auto monTargetR = (mask & 2) != 0 ? 1.0f : 0.0f;
    const bool monitorSilent = monTargetL == 0.0f && monTargetR == 0.0f && monL.current == 0.0f && monR.current == 0.0f;
    const auto* level = scratchMonitor.data();
    auto& smL = panLSm[(size_t) t];
    auto& smR = panRSm[(size_t) t];
    const float* liveL = x0;
    const float* liveR = x1;
    if (auto* chain = liveFx && ! monitorSilent ? liveTrackChain (t) : nullptr)
    {
        float* live[] { scratchLive[0].data(), scratchLive[1].data() };
        std::copy_n (x0, n, live[0]);
        if (stereoIn)
            std::copy_n (x1, n, live[1]);
        chain->process (live, stereoIn ? 2 : 1, n);
        liveL = live[0];
        liveR = stereoIn ? live[1] : live[0];
    }

    for (int i = 0; i < n; ++i)
    {
        const auto loopLevel = mix.gain.next (mix.level, smoothCoeff);
        const auto gl = smL.next (targetL, smoothCoeff);
        const auto gr = smR.next (targetR, smoothCoeff);
        const auto ml = monitorSilent ? 0.0f : monL.next (monTargetL, monitorStep) * level[i];
        const auto mr = monitorSilent ? 0.0f : monR.next (monTargetR, monitorStep) * level[i];
        b0[i] = b0[i] * loopLevel * gl + liveL[i] * ml;
        b1[i] = b1[i] * loopLevel * gr + liveR[i] * mr;
    }

    auto& peak = trackPeaks[index];
    for (int i = 0; i < n; ++i)
        peak.observe (b0[i], b1[i]);

    if (isMixerBus (mix.bus))
        mixToBus (mix.bus, b0, b1, n);
    else
        mixToHardware (mix.channel, b0, b1, off, n);

    const auto send = tp.sendBus.load (std::memory_order_relaxed);
    const auto sendTarget = mixerGain (tp.sendLevel.load (std::memory_order_relaxed), 1.0f);
    auto& sendGain = sendSm[index];
    if (isMixerBus (send))
    {
        for (int i = 0; i < n; ++i)
        {
            const auto gain = sendGain.next (sendTarget, smoothCoeff);
            scratchSendLeft[(size_t) i] = b0[i] * gain;
            scratchSendRight[(size_t) i] = b1[i] * gain;
        }
        mixToBus (send, scratchSendLeft.data(), scratchSendRight.data(), n);
    }
    else
    {
        sendGain.current = sendTarget;
    }
}

void Engine::syncBusRouting() noexcept
{
    const auto routes = busRoutes.load (std::memory_order_acquire);
    if (routes == activeBusRoutes)
        return;

    // The graph is cycle-free. Buses with more downstream hops must render first.
    activeBusRoutes = routes;
    std::array<int, kMixerBusCount> depth {};
    for (int bus = 0; bus < kMixerBusCount; ++bus)
    {
        busOrder[(size_t) bus] = bus;
        for (auto next = busDestination (routes, bus); next != kMixerHardware; next = busDestination (routes, next))
            ++depth[(size_t) bus];
    }
    std::sort (busOrder.begin(), busOrder.end(), [&depth] (int a, int b)
    {
        return depth[(size_t) a] > depth[(size_t) b];
    });
}

void Engine::mixToHardware (int channel, const float* left, const float* right, int off, int n) noexcept
{
    if (channel < 0 || channel >= kMaxDeviceChannels)
        return;
    if (auto* out = outPtr (channel))
        juce::FloatVectorOperations::add (out + off, left, n);
    if (auto* out = outPtr (channel + 1))
        juce::FloatVectorOperations::add (out + off, right, n);
}

void Engine::mixToBus (int bus, const float* left, const float* right, int n) noexcept
{
    const auto index = (size_t) bus;
    auto& dest = groupBuffers[index];
    if (groupHasSignal[index])
    {
        juce::FloatVectorOperations::add (dest[0].data(), left, n);
        juce::FloatVectorOperations::add (dest[1].data(), right, n);
    }
    else
    {
        std::copy_n (left, n, dest[0].data());
        std::copy_n (right, n, dest[1].data());
        groupHasSignal[index] = true;
    }
}

void Engine::renderBuses (int off, int n) noexcept
{
    for (const auto bus : busOrder)
    {
        const auto index = (size_t) bus;
        const auto& params = buses[index];
        auto& gain = busGainSm[index];
        const auto target = mixerFader (params);
        auto* chain = busChains[index].active;
        auto& buffer = groupBuffers[index];
        if (! groupHasSignal[index])
        {
            if (chain == nullptr)
            {
                gain.current = target;
                continue;
            }
            for (auto& channel : buffer)
                std::fill_n (channel.data(), n, 0.0f);
        }

        auto* left = buffer[0].data();
        auto* right = buffer[1].data();
        if (chain != nullptr)
        {
            float* channels[] { left, right };
            chain->process (channels, 2, n);
        }

        auto& peak = groupPeaks[index];
        for (int i = 0; i < n; ++i)
        {
            const auto value = gain.next (target, smoothCoeff);
            left[i] *= value;
            right[i] *= value;
            peak.observe (left[i], right[i]);
        }

        const auto destination = busDestination (activeBusRoutes, bus);
        if (isMixerBus (destination))
            mixToBus (destination, left, right, n);
        else
            mixToHardware (busOutputChannels[index], left, right, off, n);
    }
}

void Engine::renderOutputEffects (int off, int n) noexcept
{
    for (size_t pair = 0; pair < outputChains.size(); ++pair)
    {
        auto* chain = outputChains[pair].active;
        if (chain == nullptr)
            continue;
        auto* left = outPtr ((int) pair * 2);
        auto* right = outPtr ((int) pair * 2 + 1);
        if (left == nullptr && right == nullptr)
            continue;
        auto* missing = scratchMissingOutput.data();
        if (left == nullptr || right == nullptr)
            std::fill_n (missing, n, 0.0f);
        float* channels[] { left != nullptr ? left + off : missing, right != nullptr ? right + off : missing };
        chain->process (channels, 2, n);
    }
}

void Engine::renderOutputFaders (int off, int n) noexcept
{
    for (size_t pair = 0; pair < outputPairs.size(); ++pair)
    {
        auto* left = outPtr ((int) pair * 2);
        auto* right = outPtr ((int) pair * 2 + 1);
        if (left == nullptr && right == nullptr)
            continue;
        auto& gain = outputGainSm[pair];
        auto& peak = outputPeaks[pair];
        const auto target = mixerFader (outputPairs[pair]);
        for (int i = 0; i < n; ++i)
        {
            const auto effectiveGain = gain.next (target, smoothCoeff) * scratchMaster[(size_t) i];
            const auto l = left != nullptr ? (left[off + i] *= effectiveGain) : 0.0f;
            const auto r = right != nullptr ? (right[off + i] *= effectiveGain) : 0.0f;
            peak.observe (l, r);
        }
    }
}

void Engine::StereoPeaks::publish (MixerMeter& meter, float decay) const noexcept
{
    constexpr auto relaxed = std::memory_order_relaxed;
    meter.peakLeft.store (std::max (left, meter.peakLeft.load (relaxed) * decay), relaxed);
    meter.peakRight.store (std::max (right, meter.peakRight.load (relaxed) * decay), relaxed);
}

void Engine::publishMixerMeters (int n) noexcept
{
    if (n <= 0)
        return;
    const auto decay = (float) std::exp (-(double) n / (0.15 * sampleRate));
    for (size_t i = 0; i < tracks.size(); ++i)
    {
        inputPeaks[i].publish (tracks[i].inputMeter, decay);
        trackPeaks[i].publish (tracks[i].outputMeter, decay);
    }
    for (size_t i = 0; i < buses.size(); ++i)
        groupPeaks[i].publish (buses[i].meter, decay);
    for (size_t i = 0; i < outputPairs.size(); ++i)
        outputPeaks[i].publish (outputPairs[i].meter, decay);
}

bool Engine::metronomeFollowsRecording() const noexcept
{
    if (metronomeTiming == MetronomeTiming::Always)
        return true;

    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
        {
            const auto state = slots[(size_t) t][(size_t) s].state;
            if (state == ClipState::Recording
                || (state == ClipState::Overdubbing && metronomeTiming == MetronomeTiming::RecordingAndOverdub))
                return true;
        }
    return false;
}

void Engine::renderMetronome (int off, int n) noexcept
{
    const auto target = metronomeLevelTarget.load (std::memory_order_relaxed);
    const bool active = running && ! stopping;
    const bool steadyClick = active && metronomeOn && metronomeFollowsRecording();
    const bool countIn = active && pos < countInEnd;
    if (! steadyClick && ! countIn)
    {
        for (int i = 0; i < n; ++i)
        {
            metroSm.next (target, smoothCoeff);
            metroAccentSm.next (metronomeAccentGain, smoothCoeff);
            metroDivisionSm.next (metronomeSubdivisionGain, smoothCoeff);
            for (size_t route = 0; route < metroRouteSm.size(); ++route)
                metroRouteSm[route].next (metronomeRouteGains[route], smoothCoeff);
        }
        metronome.reset();
        return;
    }

    std::array<float*, kMetronomeRouteCount> left {}, right {};
    for (size_t i = 0; i < metronomeRoutes.size(); ++i)
    {
        const auto& route = metronomeRoutes[i];
        left[i] = outPtr (route.channel);
        if (route.channels == 2)
            right[i] = outPtr (route.channel + 1);
    }

    const auto g = grid();
    const auto subdivisions = metronomeSubdivisionsPerBeat (metronomeSubdivision, denominator);
    const auto subdivisionsPerBar = numerator * subdivisions;
    const auto interval = g.beatLength() / (double) subdivisions;
    // Start below the requested position so a fractional boundary rounded up to this
    // sample is still found when it lands at the start of a render segment.
    auto index = (int64_t) std::floor ((double) (pos - g.origin) / interval);
    const auto eventPosition = [&] { return g.origin + (int64_t) std::llround ((double) index * interval); };
    auto event = eventPosition();
    while (event < pos)
    {
        ++index;
        event = eventPosition();
    }

    for (int i = 0; i < n; ++i)
    {
        const auto p = pos + i;
        const auto audible = steadyClick || p < countInEnd;
        if (! audible)
            metronome.reset();
        else if (p == event)
        {
            const auto withinBar = ((index % subdivisionsPerBar) + subdivisionsPerBar) % subdivisionsPerBar;
            const auto beat = metronomeBeats[(size_t) (withinBar / subdivisions)];
            const auto offbeat = withinBar % subdivisions != 0;
            if (beat != MetronomeBeat::Silent)
                metronome.trigger (metronomeSound, ! offbeat && beat == MetronomeBeat::Accent, offbeat);
            else
                metronome.reset();
            do
            {
                ++index;
                event = eventPosition();
            }
            while (event <= p);
        }

        const auto accent = metroAccentSm.next (metronomeAccentGain, smoothCoeff);
        const auto division = metroDivisionSm.next (metronomeSubdivisionGain, smoothCoeff);
        const auto v = metronome.next (accent, division) * metroSm.next (target, smoothCoeff);
        for (size_t route = 0; route < metroRouteSm.size(); ++route)
        {
            const auto sample = v * metroRouteSm[route].next (metronomeRouteGains[route], smoothCoeff);
            if (left[route] != nullptr)  left[route][off + i] += sample;
            if (right[route] != nullptr) right[route][off + i] += sample;
        }
    }
}

const float* Engine::trackInput (int track) const noexcept
{
    const auto& params = tracks[(size_t) track];
    const auto channel = params.inputChannel.load (std::memory_order_relaxed);
    if (const auto* left = inPtr (channel))
        return left;
    return params.stereoInput.load (std::memory_order_relaxed) ? inPtr (channel + 1) : nullptr;
}

int Engine::monitoredTrack() const noexcept
{
    const auto monitorsInput = [this] (int track)
    {
        const auto& params = tracks[(size_t) track];
        return params.monitor.load (std::memory_order_relaxed)
            && trackInput (track) != nullptr;
    };

    if (monitorsInput (selTrack))
        return selTrack;
    for (int track = 0; track < numTracks; ++track)
        if (monitorsInput (track))
            return track;
    return selTrack;
}

void Engine::render (int offset, int numSamples) noexcept
{
    bool anySolo = false;
    for (int t = 0; t < numTracks; ++t)
        anySolo = anySolo || tracks[(size_t) t].solo.load (std::memory_order_relaxed);

    const auto fbTarget = feedbackTarget.load (std::memory_order_relaxed);
    const auto masterTarget = masterVolumeTarget.load (std::memory_order_relaxed);
    const auto tunerRevision = fbvPerformance.tunerRevision();
    const bool tuning = (tunerRevision & 1u) != 0;
    const auto monitorTarget = tuning ? 0.0f : inputMonitorTarget.load (std::memory_order_relaxed);
    const auto* tunerInput = tuning ? trackInput (monitoredTrack()) : nullptr;

    int done = 0;
    while (done < numSamples)
    {
        const auto n = std::min (kChunk, numSamples - done);
        const auto off = offset + done;

        if (tunerInput != nullptr)
            pitchTap.capture (tunerInput + off, n, tunerRevision, sampleRate);

        for (int i = 0; i < n; ++i)
        {
            scratchFeedback[(size_t) i] = feedbackSm.next (fbTarget, smoothCoeff);
            scratchMaster[(size_t) i] = masterSm.next (masterTarget, smoothCoeff);
            scratchMonitor[(size_t) i] = inputMonitorSm.next (monitorTarget, smoothCoeff);
        }

        groupHasSignal.fill (false);
        prepareLoopMix (anySolo);
        computeMonitorOwners();
        for (int t = 0; t < numTracks; ++t)
            renderTrack (t, off, n);
        renderBuses (off, n);

        // Keep the click out of the output inserts while honoring the hardware fader.
        renderOutputEffects (off, n);
        renderMetronome (off, n);
        renderOutputFaders (off, n);

        if (running)
        {
            pos += n;
            if (stopping && pos >= stopAt)
                finishStop();
        }
        clock += n;
        done += n;
    }
}

void Engine::process (const float* const* inputs, int numInputs,
                      float* const* outputs, int numOutputs,
                      int numSamples, const juce::MidiBuffer* timedMidi) noexcept
{
    const juce::ScopedNoDenormals noDenormals;   // FTZ/DAZ for the whole callback

    const bool wasRunning = audioRunning.exchange (true, std::memory_order_acq_rel);
    curIn = inputs;
    curNumIn = inputs != nullptr ? numInputs : 0;
    curOut = outputs;
    curNumOut = outputs != nullptr ? numOutputs : 0;

    for (int ch = 0; ch < curNumOut; ++ch)
        if (outputs[ch] != nullptr)
            std::fill (outputs[ch], outputs[ch] + numSamples, 0.0f);

    const auto snapshotChains = [] (auto& chains)
    {
        for (auto& chain : chains)
            chain.active = chain.current.load (std::memory_order_acquire);
    };
    snapshotChains (trackChains);
    for (auto& chains : sceneTrackChains)
        snapshotChains (chains);
    snapshotChains (replayChains);
    snapshotChains (busChains);
    snapshotChains (outputChains);
    syncBusRouting();
    inputPeaks.fill ({});
    trackPeaks.fill ({});
    groupPeaks.fill ({});
    outputPeaks.fill ({});

    if (learnObserving >= 0 && learnEntry.load() != learnObserving)
        learnObserving = -1;

    Command cmd;
    while (commands.pop (cmd))
        handleCommand (cmd);

    RawMidi m;
    if (! wasRunning)
    {
        // footswitch presses made while the device was stopped (driver reset, settings
        // change) are stale: never replay them in one burst
        while (midiQueue.pop (m)) {}
        fbvPerformance.resetButtons();
    }
    fireFbvHolds();
    while (midiQueue.pop (m))
        handleMidi (m.data, m.size);

    const auto& midi = timedMidi != nullptr ? *timedMidi : emptyMidi;
    auto it = midi.cbegin();
    const auto end = midi.cend();

    int cur = 0;
    while (cur < numSamples)
    {
        fireFbvHolds();
        while (it != end && (*it).samplePosition <= cur)
        {
            const auto meta = *it;
            handleMidi (meta.data, meta.numBytes);
            ++it;
        }

        if (running)
            firePending();

        int next = numSamples;
        if (it != end)
            next = std::min (next, std::max (cur + 1, (*it).samplePosition));

        const auto holdDistance = fbvPerformance.nextHold() - clock;
        if (holdDistance > 0 && holdDistance < next - cur)
            next = cur + (int) holdDistance;

        if (running)
        {
            const auto ep = earliestPending();
            if (ep < kForever)
            {
                const auto d = ep - pos;
                if (d > 0 && d < (int64_t) (next - cur))
                    next = cur + (int) d;
            }
        }

        render (cur, next - cur);
        cur = next;
    }

    fireFbvHolds();
    while (it != end)
    {
        const auto meta = *it;
        handleMidi (meta.data, meta.numBytes);
        ++it;
    }

    if (running)
        firePending();

    // learn: no release within the window -> toggle switch. Checked after this block's MIDI,
    // so a release in the same block still counts as momentary.
    if (learnObserving >= 0)
    {
        if (learnEntry.load() != learnObserving)
        {
            learnObserving = -1;
        }
        else if (clock >= learnDeadline)
        {
            suppressControl = learnCandidate;   // a held stomp's release must not fire it
            suppressUntil = clock + (int64_t) std::llround (kHeldReleaseGraceSeconds * sampleRate);
            finishLearn (TriggerMode::AnyChange);
        }
    }

    publishMixerMeters (numSamples);
    publish();
}

void Engine::publishWaveforms() noexcept
{
    constexpr int totalSlots = kMaxTracks * kMaxScenes;
    constexpr int previewsPerBlock = 2;
    constexpr int probesPerBin = 8;
    int rendered = 0;
    for (int i = 0; i < totalSlots && rendered < previewsPerBlock; ++i)
    {
        const auto cursor = waveformCursor;
        waveformCursor = (waveformCursor + 1) % totalSlots;
        const auto track = (size_t) (cursor / kMaxScenes);
        const auto scene = (size_t) (cursor % kMaxScenes);
        const auto& clip = slots[track][scene];
        auto& published = status[track][scene];
        if (clip.audio == nullptr || clip.length <= 0 || clip.length > clip.audio->capacity
            || published.waveformVersion.load (std::memory_order_relaxed) == clip.contentVersion)
            continue;

        published.waveformSequence.fetch_add (1);
        for (int64_t bin = 0; bin < (int64_t) SlotStatus::waveformBins; ++bin)
        {
            const auto start = bin * clip.length / (int64_t) SlotStatus::waveformBins;
            const auto end = (bin + 1) * clip.length / (int64_t) SlotStatus::waveformBins;
            const auto span = std::max<int64_t> (1, end - start);
            const auto stride = std::max<int64_t> (1, (span + probesPerBin - 1) / probesPerBin);
            float peak = 0.0f;
            for (int channel = 0; channel < clip.channels; ++channel)
            {
                const auto* samples = clip.audio->channel (channel);
                for (auto sample = start; sample < start + span; sample += stride)
                    peak = std::max (peak, std::abs (samples[sample]));
            }
            published.waveform[(size_t) bin].store (peak);
        }
        published.waveformVersion.store (clip.contentVersion);
        published.waveformSequence.fetch_add (1);
        ++rendered;
    }
}

void Engine::publish() noexcept
{
    constexpr auto rl = std::memory_order_relaxed;
    bool starved = false;

    for (int t = 0; t < kMaxTracks; ++t)
    {
        for (int s = 0; s < kMaxScenes; ++s)
        {
            const auto& c = slots[(size_t) t][(size_t) s];
            auto& st = status[(size_t) t][(size_t) s];
            starved = starved || (c.state == ClipState::ArmedRecord && c.needsBuffers);

            // cheap skip for untouched empty slots outside the grid
            if ((t >= numTracks || s >= numScenes) && c.state == ClipState::Empty
                 && st.state.load (rl) == (uint8_t) ClipState::Empty && st.audio.load (rl) == nullptr)
                continue;

            st.audio.store (c.audio, std::memory_order_release);
            st.undo.store (c.undo, std::memory_order_release);
            st.state.store ((uint8_t) c.state, rl);
            st.pending.store ((uint8_t) (c.pendingAuto ? Pending::None : c.pending), rl);
            st.length.store (c.length, rl);
            st.exactLength.store (c.exactLen, rl);
            st.anchor.store (c.anchor, rl);
            st.channels.store (c.channels, rl);
            st.layerCount.store (c.state == ClipState::Recording ? 1 : c.layerCount, rl);
            st.hasFxAutomation.store (c.length > 0 && c.audio != nullptr && c.audio->fxAutomation.count > 0, rl);
            st.canUndo.store (c.canUndo, rl);
            st.canRedo.store (c.canRedo, rl);
            st.capturing.store (running && (c.recEnd > pos || c.dubEnd > pos), rl);
            st.waitingForBuffers.store (c.state == ClipState::ArmedRecord && c.needsBuffers, rl);
            st.undoPending.store (c.undoPending != 0, rl);
            st.contentVersion.store (c.contentVersion, rl);
            st.gen.store (c.gen, std::memory_order_release);
        }
    }

    publishWaveforms();
    auto& ts = transportStatus;
    ts.running.store (running && ! stopping, rl);
    ts.stopping.store (stopping, rl);
    ts.position.store (pos, rl);
    ts.bpm.store (bpm, rl);
    ts.numerator.store (numerator, rl);
    ts.denominator.store (denominator, rl);
    ts.origin.store (origin, rl);
    ts.masterLength.store (masterLength, rl);
    ts.selectedTrack.store (selTrack, rl);
    ts.selectedScene.store (selScene, rl);
    ts.numTracks.store (numTracks, rl);
    ts.numScenes.store (numScenes, rl);
    ts.metronomeOn.store (metronomeOn, rl);
    ts.metronomeLevel.store (metronomeLevelTarget.load (rl), rl);
    for (size_t i = 0; i < metronomeRoutes.size(); ++i)
    {
        auto& destination = ts.metronomeRoutes[i];
        const auto& route = metronomeRoutes[i];
        destination.channel.store (route.channel, rl);
        destination.channels.store (route.channels, rl);
        destination.levelDb.store (route.levelDb, rl);
        destination.enabled.store (route.enabled, rl);
    }
    for (size_t i = 0; i < metronomeBeats.size(); ++i)
        ts.metronomeBeats[i].store (metronomeBeats[i], rl);
    ts.metronomeSubdivision.store (metronomeSubdivision, rl);
    ts.metronomeSound.store (metronomeSound, rl);
    ts.metronomeTiming.store (metronomeTiming, rl);
    ts.metronomeAccentDb.store (metronomeAccentDb, rl);
    ts.metronomeSubdivisionDb.store (metronomeSubdivisionDb, rl);
    ts.quantize.store ((int) quantize, rl);
    ts.mode.store ((int) mode, rl);
    ts.countInBars.store (countInBars, rl);
    ts.freeBars.store (freeBars, rl);
    ts.countingIn.store (running && pos < countInEnd, rl);
    ts.latencySamples.store (latencySamples, rl);
    ts.deviceInputLatency.store (latency.inputSamples, rl);
    ts.deviceOutputLatency.store (latency.outputSamples, rl);
    ts.calibrationMs.store (latency.calibrationMs, rl);
    ts.feedback.store (feedbackTarget.load (rl), rl);
    ts.masterVolume.store (masterVolumeTarget.load (rl), rl);
    ts.inputMonitorLevel.store (inputMonitorTarget.load (rl), rl);
    ts.expressionTarget.store ((int) exprTarget, rl);
    ts.poolStarved.store (starved, rl);
    ts.blocksProcessed.fetch_add (1, std::memory_order_release);
}
} // namespace lm
