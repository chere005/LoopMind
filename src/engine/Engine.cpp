#include "Engine.h"
#include "MixerFx.h"
#include "SoftLimit.h"
#include "VolumeLaw.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <new>

namespace lm
{
namespace
{
    static_assert (kMaxSongTracks <= SongRecChunk::kBins);

    int songChunkStride (int binSamples, uint32_t mask) noexcept
    {
        return binSamples * (SongRecChunk::kBins / std::max (1, std::popcount (mask)));
    }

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
    sceneMaster.fill (-1);
    setStompAssignments (BoardStomps::appFromVar ({}));
    for (size_t t = 0; t < tracks.size(); ++t)
    {
        monitorFrom[t].store (kNoTrack);
        monitorLoan[t].store (kNoTrack);
    }
    retiredChains.reserve (64);
    pendingFree.reserve (2048);
    pendingUndo.reserve (256);
    pendingWrap.reserve (256);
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
    freeAllFrozen();

    Command c;
    while (commands.pop (c))
    {
        if (c.type == Command::Type::Install || c.type == Command::Type::SwapBuffers
             || c.type == Command::Type::RegionEdit || c.type == Command::Type::FadeSwap)
        {
            delete c.a;
            delete c.b;
        }
        else if (c.type == Command::Type::UndoInstall)
        {
            delete c.a;
        }
        else if (c.type == Command::Type::WrapInstall)
        {
            delete c.a;
            delete c.b;
        }
    }

    Retired g;
    while (garbage.pop (g))
        delete g.buffer;
    for (auto& r : pendingFree)
        delete r.buffer;
    pendingFree.clear();

    for (int i = 0; i < region.count; ++i)
    {
        delete region.entries[(size_t) i].heldAudio;
        delete region.entries[(size_t) i].heldUndo;
    }
    region = {};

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
    muteStep = (float) (1.0 / (kMuteFadeSeconds * sampleRate));           // 10 ms linear mute fade
    tentativeMutes.fill ({});

    // instrument tracks: click-free loop edges, instrument fades and tails (allocated here)
    declickSamples = std::max (1, (int) std::lround (kLoopDeclickSeconds * sampleRate));
    // (a restart of the device under something that is being recorded: renderTrack)
    for (int t = 0; t < kMaxTracks; ++t)
    {
        auto& bridge = inputBridges[(size_t) t];
        bridge.left = 0;
        for (int s = 0; s < kMaxScenes; ++s)
            if (const auto& c = slot (t, s); c.audio != nullptr && capturing (c))
            {
                bridge.left = declickSamples;
                bridge.armed = true;
            }
    }
    declickStep = 1.0f / (float) declickSamples;
    boardDrainSamples = (int64_t) std::llround (kBoardDrainSeconds * sampleRate);
    boardQuietSamples = (int64_t) std::llround (kBoardQuietSeconds * sampleRate);
    wrapTailFade = std::max<int64_t> (1, (int64_t) std::llround (kTailFadeSeconds * sampleRate));
    instrumentFadeTotal = std::max (1, (int) std::lround (kInstrumentFadeSeconds * sampleRate));
    tailQuietSamples = std::max<int64_t> (1, std::llround (kTailQuietSeconds * sampleRate));
    tailMaxSamples = std::max<int64_t> (1, std::llround (kTailMaxSeconds * sampleRate));
    const auto ringSize = (size_t) std::max (1L, std::lround (kTailReleaseSeconds * sampleRate));
    for (auto& ring : tailRings)
    {
        ring.index.assign (ringSize, -1);
        ring.left.assign (ringSize, 0.0f);
        ring.right.assign (ringSize, 0.0f);
        ring.head = ring.count = 0;
        ring.owner = nullptr;
        ring.audio = nullptr;
    }
    for (auto& row : loopTraces)
        row.fill ({});
    for (auto& row : loopTails)
        row.fill ({});
    for (auto& envelope : loopEnvelope)
        envelope.current = 0.0f;
    loopFading.fill (false);
    for (int t = 0; t < kMaxTracks; ++t)
    {
        seenInstrument[(size_t) t] = nullptr;
        fadingInstrument[(size_t) t].fill (nullptr);
        for (auto& published : fadingPublished[(size_t) t])
            published.store (nullptr);
        fxHeld[(size_t) t].fill (nullptr);
        for (auto& published : fxHeldPublished[(size_t) t])
            published.store (nullptr);
        fxHolds[(size_t) t] = 0;
        fxLeaves[(size_t) t] = false;
        fxDraining[(size_t) t] = true;   // (what may still ring in the plugins: below)
        panReseeds[(size_t) t] = false;
        fadePans[(size_t) t].apart = false;
        playPanL[(size_t) t].current = playPanGain (tracks[(size_t) t].playPan.load(), -1.0f);
        playPanR[(size_t) t].current = playPanGain (tracks[(size_t) t].playPan.load(), 1.0f);
        playbackPublished[(size_t) t].store (nullptr);
        playbackFx[(size_t) t].active = nullptr;
        fadeTrim[(size_t) t] = 1.0f;
        instrumentFadeLeft[(size_t) t].fill (0);
        instrumentOnGain[(size_t) t].current = tracks[(size_t) t].instrumentOn.load() ? 1.0f : 0.0f;
        instrumentOnTarget[(size_t) t] = instrumentOnGain[(size_t) t].current;
        noteOnsOf[(size_t) t] = nullptr;
        noteOnsSeen[(size_t) t] = 0;
        lastNoteOnPos[(size_t) t] = std::numeric_limits<int64_t>::min() / 4;
    }
    metronome.prepare (sampleRate);
    ticksPerSecond = (double) juce::Time::getHighResolutionTicksPerSecond();
    load.overloads.store (0);
    load.peak.store (0.0f);

    // Several switches can be down at once. Each press needs its own rollback
    // window, allocated before the audio callback runs.
    const auto tentativeCapacity = (size_t) std::llround (kHoldSeconds * sampleRate) + (size_t) maxBlock;
    for (auto& dub : tentativeDubs)
    {
        dub.slot = nullptr;
        dub.saved.resize (tentativeCapacity);
    }

    std::vector<int> ins, outs;
    for (int i = 0; i < numActiveInputs; ++i)  ins.push_back (i);
    for (int i = 0; i < numActiveOutputs; ++i) outs.push_back (i);
    setChannelMaps (ins, outs);

    // snap smoothers to their targets so a fresh engine starts exactly at unity
    masterSm.current = masterVolumeTarget.load();
    feedbackSm.current = feedbackTarget.load();
    metroSm.current = metronomeLevelTarget.load();
    metroPanL.current = std::min (1.0f, 1.0f - click.pan.load());
    metroPanR.current = std::min (1.0f, 1.0f + click.pan.load());
    metroAccentSm.current = metronomeAccentGain;
    metroDivisionSm.current = metronomeSubdivisionGain;
    for (size_t i = 0; i < metroRouteSm.size(); ++i)
        metroRouteSm[i].current = metronomeRouteGains[i];
    inputMonitorSm.current = inputMonitorTarget.load();
    inputPedalSm.current = inputPedalTarget.load();
    boardTrimSm.current = mixerGain (boardTrimTarget.load(), 4.0f);
    boardValid = false;
    pedalCoeff = (float) (1.0 - std::exp (-1.0 / (0.010 * sampleRate)));   // ~10 ms: click-free swells
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto& tp = tracks[(size_t) t];
        const auto vol = VolumeLaw::clampTrackGain (tp.volume.load());
        const auto pan = tp.pan.load();
        panLSm[(size_t) t].current = vol * std::min (1.0f, 1.0f - pan);
        panRSm[(size_t) t].current = vol * std::min (1.0f, 1.0f + pan);
        inputTrimSm[(size_t) t].current = mixerGain (tp.inputTrim.load(), 4.0f);
        sendSm[(size_t) t].current = mixerGain (tp.sendLevel.load(), 1.0f);
        muteGain[(size_t) t].current = tp.mute.load() ? 0.0f : 1.0f;
    }
    for (size_t i = 0; i < buses.size(); ++i)
        busGainSm[i].current = mixerFader (buses[i]);
    for (size_t i = 0; i < outputPairs.size(); ++i)
        outputGainSm[i].current = mixerFader (outputPairs[i]);

    for (int st = 0; st < kMaxSongTracks; ++st)
    {
        const auto& tp = songTracks[(size_t) st];
        auto& strip = songStrips[(size_t) st];
        const auto vol = VolumeLaw::clampTrackGain (tp.volume.load());
        const auto pan = tp.pan.load();
        strip.panL.current = vol * std::min (1.0f, 1.0f - pan);
        strip.panR.current = vol * std::min (1.0f, 1.0f + pan);
        strip.trim.current = mixerGain (tp.inputTrim.load(), 4.0f);
        strip.send.current = mixerGain (tp.sendLevel.load(), 1.0f);
        strip.mute.current = tp.mute.load() ? 0.0f : 1.0f;
        strip.monL.current = strip.monR.current = 0.0f;
        strip.tailLeft = 0;
    }
    resetSongRecorder();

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
    if (inputChain.owned != nullptr)
        inputChain.owned->prepare (sampleRate, kChunk);
    if (inputInserts.owned != nullptr)
        inputInserts.owned->prepare (sampleRate, kChunk);
    prepareChains (trackChains);
    for (auto& chain : trackChains)
        if (chain.owned != nullptr)
            chain.owned->drain = {};   // (started again: nothing rings)
    prepareChains (songMonitorChains);
    prepareChains (songPlaybackChains);
    prepareChains (replayChains);
    prepareChains (busChains);
    prepareChains (outputChains);
    prepareChains (songInstruments);
    // every scene's instruments, plugins and playback stacks (one shared by scenes of its track: once)
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s <= kKeptScene; ++s)
            for (auto part : { &SceneCell::instrument, &SceneCell::inserts, &SceneCell::replayInserts, &SceneCell::playback })
            {
                auto* chain = (cell (t, s).*part).owned.get();
                bool done = chain == nullptr;
                for (int before = 0; before < s && ! done; ++before)
                    done = (cell (t, before).*part).owned.get() == chain;
                if (done)
                    continue;
                chain->prepare (sampleRate, kChunk);
                // A hosted plugin whose rate has not changed is not started again: it still holds
                // the reverb it held when the device stopped, and so does a set that got the same
                // plugins meanwhile. Unheard, it rings out (drainTrackFx).
                if (part == &SceneCell::inserts && chain->drain.left <= 0)
                    chain->drain = { boardDrainSamples, 1, -1 };
            }
    prepareChains (busInserts);
    prepareChains (outputInserts);
    freeAllFrozen();   // renders are at the old rate (the audio thread is stopped here)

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
    if (c.type != Command::Type::ResetAll)
        return commands.push (c);
    // from here on the tracks show (and take) scene 0's state: the reset makes it the active scene
    resetsPosted.fetch_add (1);
    if (commands.push (c))
        return true;
    resetsPosted.fetch_sub (1);
    return false;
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

void Engine::setPlaybackFx (int track, const FxStackConfig& stack)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    auto& first = cell (track, 0);
    bool one = true;   // one stack serves every scene
    for (int s = 0; s < kMaxScenes; ++s)
    {
        const auto& c = cell (track, s);
        one = one && c.playback.owned == first.playback.owned && c.playbackOn.load();
    }
    auto* current = static_cast<MixerFxStack*> (first.playback.owned.get());
    if (one && ! stack.empty() && current != nullptr && current->updateConfig (stack))
        return;
    std::shared_ptr<InputProcessor> fresh;
    if (! stack.empty())
        fresh = std::make_shared<MixerFxStack> (stack);
    for (int s = 0; s < kMaxScenes; ++s)
    {
        auto& c = cell (track, s);
        if (fresh != nullptr)
            setPart (track, c.playback, fresh);
        c.playbackOn.store (fresh != nullptr);
    }
}

void Engine::setScenePlaybackFx (int track, int scene, const FxStackConfig& stack)
{
    if (! isCell (track, scene))
        return;
    auto& c = cell (track, scene);
    if (stack.empty())
    {
        // Let the callback fade back to the original playback. The next edit starts
        // with fresh history, even if this track number has since been reused.
        c.playbackOn.store (false);
        return;
    }
    bool shared = false;
    for (int s = 0; s < kMaxScenes; ++s)
        shared = shared || (s != scene && cell (track, s).playback.owned == c.playback.owned);
    auto* current = static_cast<MixerFxStack*> (c.playback.owned.get());
    if (shared || ! c.playbackOn.load() || current == nullptr || ! current->updateConfig (stack))
        setPart (track, c.playback, std::make_shared<MixerFxStack> (stack));
    c.playbackOn.store (true);
}

void Engine::setInputChain (std::unique_ptr<InputProcessor> chain)
{
    setChain (inputChain, std::move (chain));
}

InputProcessor* Engine::getInputChain() const noexcept
{
    return inputChain.current.load();
}

void Engine::setInputInserts (std::unique_ptr<FxInserts> inserts)
{
    setChain (inputInserts, std::move (inserts));
}

FxInserts* Engine::getInputInserts() const noexcept
{
    return static_cast<FxInserts*> (inputInserts.current.load());
}

bool Engine::recordsBoardInput (int track) const noexcept
{
    if (track < 0 || track >= kMaxTracks || getTrackInstrument (track) != nullptr)
        return false;
    const auto& params = tracks[(size_t) track];
    return TrackInput { params.inputChannel.load (std::memory_order_relaxed), params.stereoInput.load (std::memory_order_relaxed) } == boardInput();
}

int Engine::countBoardTracks (int count) const noexcept
{
    int found = 0;
    for (int t = 0, n = std::clamp (count, 0, kMaxTracks); t < n; ++t)
        found += trackUsed (t) && recordsBoardInput (t) ? 1 : 0;
    return found;
}

void Engine::chooseTrackInput (int track, int channel, bool stereo) noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return;
    // the board follows its only track: one guitar track moved to the other jack keeps its sound.
    // With another track still on the board input the board stays, and this track records its
    // new input dry (a microphone beside the guitar).
    const TrackInput next { channel, stereo };
    if (next.valid() && recordsBoardInput (track) && countBoardTracks (transport().numTracks.load()) == 1)
        retargetBoardInput (next);
    setTrackInput (track, channel, stereo);
}

void Engine::retargetBoardInput (TrackInput next, int count) noexcept
{
    if (! next.valid())
        return;
    keysFollowBoard (next, count);
    setBoardInput (next);
}

void Engine::keysFollowBoard (TrackInput next, int count) noexcept
{
    // An instrument track that was on the board input (a guitar track given an instrument, or a
    // keys track added beside it) moves with the board, so "Back to an audio input" brings it
    // back to the input chain, not to the socket the chain has left.
    const auto board = boardInput();
    for (int t = 0, n = std::clamp (count < 0 ? transport().numTracks.load() : count, 0, kMaxTracks); t < n; ++t)
    {
        auto& params = tracks[(size_t) t];
        if (getTrackInstrument (t) != nullptr
            && TrackInput { params.inputChannel.load(), params.stereoInput.load() } == board)
        {
            params.inputChannel.store (next.channel);
            params.stereoInput.store (next.stereo);
        }
    }
}

void Engine::moveBoardInput (TrackInput next) noexcept
{
    if (! next.valid() || next == boardInput())
        return;
    const auto count = std::clamp (transport().numTracks.load(), 0, kMaxTracks);
    std::array<bool, kMaxTracks> follows {};
    for (int t = 0; t < count; ++t)
        follows[(size_t) t] = recordsBoardInput (t);
    retargetBoardInput (next, count);
    for (int t = 0; t < count; ++t)
    {
        if (! follows[(size_t) t])
            continue;
        // the same tracks on another socket: every MON stays as the player has it ...
        tracks[(size_t) t].inputChannel.store (next.channel);
        tracks[(size_t) t].stereoInput.store (next.stereo);
    }
    // ... but an input is heard once: a track that was on that socket already and is heard keeps
    // its MON, the one that arrives gives way
    for (int t = 0; t < count; ++t)
        if (follows[(size_t) t] && tracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            for (int o = 0; o < count; ++o)
                if (! follows[(size_t) o] && sharesMonitorInput (o, t) && tracks[(size_t) o].monitor.load (std::memory_order_relaxed))
                    tracks[(size_t) t].monitor.store (false, std::memory_order_relaxed);
}

void Engine::ensureReplayChain (int track)
{
    auto& replay = replayChains[(size_t) track];
    if (replay.owned == nullptr)
        setChain (replay, std::make_unique<MixerFxPlayback>());
}

void Engine::setSongTrackChain (int st, std::unique_ptr<InputProcessor> chain)
{
    if (st < 0 || st >= kMaxSongTracks)
        return;
    const bool isStack = dynamic_cast<MixerFxStack*> (chain.get()) != nullptr;
    auto& playback = songPlaybackChains[(size_t) st];
    if (isStack && playback.owned == nullptr)
        setChain (playback, std::make_unique<MixerFxPlayback>());
    else if (chain == nullptr && dynamic_cast<MixerFxPlayback*> (playback.owned.get()) != nullptr)
        setChain (playback, nullptr);
    setChain (songMonitorChains[(size_t) st], std::move (chain));
}

void Engine::setSongTrackPlaybackChain (int st, std::unique_ptr<InputProcessor> chain)
{
    if (st >= 0 && st < kMaxSongTracks)
        setChain (songPlaybackChains[(size_t) st], std::move (chain));
}

InputProcessor* Engine::getSongTrackChain (int st) const noexcept
{
    return st >= 0 && st < kMaxSongTracks ? songMonitorChains[(size_t) st].current.load() : nullptr;
}

InputProcessor* Engine::getSongTrackPlaybackChain (int st) const noexcept
{
    return st >= 0 && st < kMaxSongTracks ? songPlaybackChains[(size_t) st].current.load() : nullptr;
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

void Engine::setPart (int track, ScenePart& part, std::shared_ptr<InputProcessor> chain)
{
    if (part.owned == chain)
    {
        part.current.store (chain.get());   // (a pedalboard press may have taken it out: it is back)
        return;
    }
    bool known = chain == nullptr;   // it plays in another scene of the track: prepared, perhaps running
    for (int s = 0; s <= kKeptScene && ! known; ++s)
    {
        const auto& c = cell (track, s);
        known = c.instrument.owned == chain || c.inserts.owned == chain || c.replayInserts.owned == chain || c.playback.owned == chain;
    }
    if (! known)
        chain->prepare (sampleRateAtomic.load(), kChunk);
    if (part.owned != nullptr)
        retiredChains.push_back ({ nullptr, 0 });
    part.current.exchange (chain.get());
    if (part.owned != nullptr)
        retiredChains.back() = { std::move (part.owned), transportStatus.blocksProcessed.load() + 2 };
    part.owned = std::move (chain);
}

void Engine::setTrackInstrument (int track, std::unique_ptr<Instrument> instrument)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    const std::shared_ptr<InputProcessor> shared (std::move (instrument));
    for (int s = 0; s < kMaxScenes; ++s)
        setSceneInstrument (track, s, shared);
}

Instrument* Engine::getTrackInstrument (int track) const noexcept
{
    return getSceneInstrument (track, stateScene());
}

int Engine::stateScene() const noexcept
{
    if (resetsPosted.load (std::memory_order_acquire) != resetsApplied.load (std::memory_order_acquire))
        return 0;
    return std::clamp (transportStatus.activeScene.load (std::memory_order_acquire), 0, kMaxScenes - 1);
}

Instrument* Engine::getSceneInstrument (int track, int scene) const noexcept
{
    return isCell (track, scene) ? static_cast<Instrument*> (cell (track, scene).instrument.current.load (std::memory_order_acquire)) : nullptr;
}

std::shared_ptr<InputProcessor> Engine::sceneInstrument (int track, int scene) const
{
    return isCell (track, scene) ? cell (track, scene).instrument.owned : nullptr;
}

void Engine::setSceneInstrument (int track, int scene, std::shared_ptr<InputProcessor> instrument)
{
    if (! isCell (track, scene))
        return;
    auto& c = cell (track, scene);
    if (const auto* fresh = dynamic_cast<const Instrument*> (instrument.get()))
    {
        for (int i = 0; i < kInstrumentMacros; ++i)
            c.macros[(size_t) i].store (fresh->getMacro (i), std::memory_order_relaxed);
        c.preset.store (fresh->getPresetIndex(), std::memory_order_relaxed);
    }
    setPart (track, c.instrument, std::move (instrument));
}

bool Engine::playsInstrumentAnywhere (int track) const noexcept
{
    for (int s = 0; s < kMaxScenes; ++s)
        if (getSceneInstrument (track, s) != nullptr)
            return true;
    return false;
}

bool Engine::monitorOfKind (int track, bool instrument) const noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return false;
    if (instrument == (getTrackInstrument (track) != nullptr))
        return tracks[(size_t) track].monitor.load();
    return ! kindMonitorOff[(size_t) track][instrument ? 1 : 0].load();
}

void Engine::setMonitorOfKind (int track, bool instrument, bool on) noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return;
    kindMonitorOff[(size_t) track][instrument ? 1 : 0].store (! on);
    if (instrument == (getTrackInstrument (track) != nullptr))
        tracks[(size_t) track].monitor.store (on);
}

SceneValues Engine::storedValues (const SceneCell& c) noexcept
{
    SceneValues v;
    v.on = c.on.load();
    v.liveFx = c.liveFx.load();
    v.replayFx = c.replayFx.load();
    v.replayFxChanges = c.replayFxChanges.load();
    v.captureFxChanges = c.captureFxChanges.load();
    v.midiInput = c.midiInput.load();
    v.preset = c.preset.load();
    v.pan = c.pan.load();
    for (size_t i = 0; i < v.macros.size(); ++i)
        v.macros[i] = c.macros[i].load();
    if (c.fxSet.load())
        v.fx = c.fx.load();
    return v;
}

void Engine::storeValues (SceneCell& c, const SceneValues& v) noexcept
{
    c.on.store (v.on);
    c.liveFx.store (v.liveFx);
    c.replayFx.store (v.replayFx);
    c.replayFxChanges.store (v.replayFxChanges);
    c.captureFxChanges.store (v.captureFxChanges);
    c.midiInput.store (v.midiInput);
    c.preset.store (v.preset);
    c.pan.store (v.pan);
    for (size_t i = 0; i < v.macros.size(); ++i)
        c.macros[i].store (v.macros[i]);
    c.fx.store (v.fx);
    c.fxSet.store (v.fx.count > 0);
}

bool Engine::sameSceneProcessors (int track, int a, int b) const noexcept
{
    if (! isCell (track, a) || ! isCell (track, b))
        return false;
    const auto& x = cell (track, a);
    const auto& y = cell (track, b);
    return x.instrument.current.load() == y.instrument.current.load() && x.inserts.current.load() == y.inserts.current.load()
        && x.replayInserts.current.load() == y.replayInserts.current.load();
}

void Engine::keepSceneState (int track, int scene)
{
    if (! isCell (track, scene))
        return;
    const auto& from = cell (track, scene);
    auto& kept = cell (track, kKeptScene);
    // (owned: a pedalboard press has taken the instrument out of `current`, and stored its values)
    const bool taken = from.instrument.owned != nullptr && from.instrument.current.load() == nullptr;
    setPart (track, kept.instrument, from.instrument.owned);
    setPart (track, kept.inserts, from.inserts.owned);
    setPart (track, kept.replayInserts, from.replayInserts.owned);
    storeValues (kept, taken ? storedValues (from) : sceneValues (track, scene));
}

void Engine::restoreSceneState (int track, int scene)
{
    if (! isCell (track, scene))
        return;
    const auto& kept = cell (track, kKeptScene);
    auto& to = cell (track, scene);
    setPart (track, to.instrument, kept.instrument.owned);
    setPart (track, to.inserts, kept.inserts.owned);
    setPart (track, to.replayInserts, kept.replayInserts.owned);
    setSceneValues (track, scene, storedValues (kept));
    dropKeptState (track);
}

void Engine::dropKeptState (int track)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    auto& kept = cell (track, kKeptScene);
    setPart (track, kept.instrument, nullptr);
    setPart (track, kept.inserts, nullptr);
    setPart (track, kept.replayInserts, nullptr);
}

SceneValues Engine::sceneValues (int track, int scene) const
{
    SceneValues v;
    if (! isCell (track, scene))
        return v;
    const auto& c = cell (track, scene);
    const auto* chain = dynamic_cast<const MixerFxStack*> (trackChains[(size_t) track].owned.get());
    if (scene == stateScene() && ! soundWaitsFor (track))
    {
        const auto& tp = tracks[(size_t) track];
        v.on = tp.instrumentOn.load();
        v.liveFx = tp.liveFx.load();
        v.replayFx = tp.replayFx.load();
        v.replayFxChanges = tp.replayFxChanges.load();
        v.captureFxChanges = tp.captureFxChanges.load();
        v.midiInput = trackMidiInputs[(size_t) track].load();
        v.pan = tp.playPan.load();
        if (const auto* instrument = getSceneInstrument (track, scene))
        {
            for (int i = 0; i < kInstrumentMacros; ++i)
                v.macros[(size_t) i] = instrument->getMacro (i);
            v.preset = instrument->getPresetIndex();
            if (chain != nullptr)
                v.fx = chain->snapshot();
        }
        return v;
    }
    v = storedValues (c);
    if (! c.fxSet.load() && chain != nullptr && c.instrument.current.load() != nullptr)
        v.fx = chain->snapshot();
    return v;
}

void Engine::setSceneValues (int track, int scene, const SceneValues& v)
{
    if (! isCell (track, scene))
        return;
    storeValues (cell (track, scene), v);
    if (scene != stateScene())
        return;
    // (the track still sounds as the scene it leaves: loadTrackState takes these from the cell. It
    // clears the flag before it reads the cell, so one of the two always sees the other's store)
    std::atomic_thread_fence (std::memory_order_seq_cst);
    if (soundWaitsFor (track))
        return;
    auto& tp = tracks[(size_t) track];
    tp.instrumentOn.store (v.on);
    tp.liveFx.store (v.liveFx);
    tp.replayFx.store (v.replayFx);
    tp.replayFxChanges.store (v.replayFxChanges);
    tp.captureFxChanges.store (v.captureFxChanges);
    trackMidiInputs[(size_t) track].store (v.midiInput);
    tp.playPan.store (v.pan);
    // (the chain also for an instrument still to come: it is heard and recorded through these
    // settings from its first sample)
    if (auto* chain = dynamic_cast<MixerFxStack*> (trackChains[(size_t) track].owned.get()); chain != nullptr && v.fx.count > 0)
        for (int i = 0; i < std::min (v.fx.count, kMaxFxSlots); ++i)
            chain->updateSlot (i, v.fx.slots[(size_t) i]);
    if (auto* instrument = getSceneInstrument (track, scene))
    {
        if (v.preset >= 0 && ! instrument->isPlugin() && instrument->getPresetIndex() != v.preset)
            instrument->selectVariant (v.preset);
        for (int i = 0; i < kInstrumentMacros; ++i)
            instrument->setMacro (i, v.macros[(size_t) i]);
    }
}

void Engine::shareSceneState (int track, int from, int to)
{
    if (! isCell (track, from) || ! isCell (track, to) || from == to)
        return;
    auto& a = cell (track, from);
    auto& b = cell (track, to);
    // (what `from` has when a press just took its instrument out is an audio track)
    setPart (track, b.instrument, a.instrument.current.load() != nullptr ? a.instrument.owned : nullptr);
    setPart (track, b.inserts, a.inserts.owned);
    setPart (track, b.replayInserts, a.replayInserts.owned);
    if (a.playbackOn.load())
        setPart (track, b.playback, a.playback.owned);
    b.playbackOn.store (a.playbackOn.load());
    setSceneValues (track, to, sceneValues (track, from));
}

void Engine::clearSceneState (int track, int scene)
{
    if (! isCell (track, scene))
        return;
    auto& c = cell (track, scene);
    setPart (track, c.instrument, nullptr);
    setPart (track, c.inserts, nullptr);
    setPart (track, c.replayInserts, nullptr);
    c.playbackOn.store (false);
    setSceneValues (track, scene, {});
}

void Engine::setSongInstrumentPreset (int st, int preset)
{
    if (st < 0 || st >= kMaxSongTracks || preset < -1 || preset >= InstrumentPresets::count())
        return;
    const auto* current = getSongInstrument (st);
    if ((current != nullptr ? current->getPresetIndex() : -1) != preset)
        setChain (songInstruments[(size_t) st], preset >= 0 ? createInstrument (preset) : nullptr);
}

Instrument* Engine::getSongInstrument (int st) const noexcept
{
    return st >= 0 && st < kMaxSongTracks
               ? static_cast<Instrument*> (songInstruments[(size_t) st].current.load()) : nullptr;
}

uint32_t Engine::songKeysMask() const noexcept
{
    uint32_t instruments = 0;
    for (int st = 0, n = getNumSongTracks(); st < n; ++st)
        if (getSongInstrument (st) != nullptr)
            instruments |= songTrackBit (st);
    return songKeysMask (instruments);
}

bool Engine::songInputIsStereo (int st) const noexcept
{
    return st >= 0 && st < kMaxSongTracks && (getSongInstrument (st) != nullptr || songTracks[(size_t) st].stereoInput.load());
}

void Engine::setTrackMidiInput (int track, uint32_t device) noexcept
{
    if (track >= 0 && track < kMaxTracks)
        trackMidiInputs[(size_t) track].store (device);
}

uint32_t Engine::getTrackMidiInput (int track) const noexcept
{
    return track >= 0 && track < kMaxTracks ? trackMidiInputs[(size_t) track].load() : 0u;
}

void Engine::setTrackInserts (int track, std::unique_ptr<FxInserts> live, std::unique_ptr<FxInserts> replay)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    const std::shared_ptr<InputProcessor> sharedLive (std::move (live)), sharedReplay (std::move (replay));
    for (int s = 0; s < kMaxScenes; ++s)
        setSceneInserts (track, s, sharedLive, sharedReplay);
}

void Engine::setSceneInserts (int track, int scene, std::shared_ptr<InputProcessor> live, std::shared_ptr<InputProcessor> replay)
{
    if (! isCell (track, scene))
        return;
    if (replay != nullptr)
        ensureReplayChain (track);   // loop playback runs the inserts inside the replay rack
    setPart (track, cell (track, scene).inserts, std::move (live));
    setPart (track, cell (track, scene).replayInserts, std::move (replay));
}

FxInserts* Engine::getSceneInserts (int track, int scene) const noexcept
{
    return isCell (track, scene) ? static_cast<FxInserts*> (cell (track, scene).inserts.current.load()) : nullptr;
}

FxInserts* Engine::getSceneReplayInserts (int track, int scene) const noexcept
{
    return isCell (track, scene) ? static_cast<FxInserts*> (cell (track, scene).replayInserts.current.load()) : nullptr;
}

void Engine::setBusInserts (int bus, std::unique_ptr<FxInserts> inserts)
{
    if (isMixerBus (bus))
        setChain (busInserts[(size_t) bus], std::move (inserts));
}

void Engine::setOutputInserts (int pair, std::unique_ptr<FxInserts> inserts)
{
    if (pair >= 0 && pair < kMixerOutputCount)
        setChain (outputInserts[(size_t) pair], std::move (inserts));
}

FxInserts* Engine::getTrackInserts (int track) const noexcept
{
    return getSceneInserts (track, stateScene());
}

FxInserts* Engine::getReplayInserts (int track) const noexcept
{
    return getSceneReplayInserts (track, stateScene());
}

FxInserts* Engine::getBusInserts (int bus) const noexcept
{
    return isMixerBus (bus) ? static_cast<FxInserts*> (busInserts[(size_t) bus].current.load()) : nullptr;
}

FxInserts* Engine::getOutputInserts (int pair) const noexcept
{
    return pair >= 0 && pair < kMixerOutputCount ? static_cast<FxInserts*> (outputInserts[(size_t) pair].current.load()) : nullptr;
}

void Engine::runFx (InputProcessor* chain, FxInserts* inserts, float* const* channels, int numChannels, int numSamples) noexcept
{
    if (chain != nullptr)
        chain->processWithInserts (channels, numChannels, numSamples, inserts);
    else if (inserts != nullptr)
        inserts->process (channels, numChannels, numSamples);
}

int64_t Engine::recordLatencyFor (int track) const noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return latencySamples;
    // An instrument is rendered right here: what the player heard while playing it was only
    // delayed by MIDI collection, the output, the instrument and its live FX. No device audio
    // input is involved.
    int64_t lat = latencySamples;
    if (liveInstrument (track) != nullptr)
        return keyboardBuffer + std::max<int64_t> (0, latency.outputSamples) + soundLatencyFor (track);
    // A board take is the input chain's output: what was played comes out of the chain and its
    // plugins that much later, so it is written that much earlier and lands where it was played.
    if (recordsBoard (track))
        lat += boardLatencyNow();
    return lat;
}

int Engine::soundLatencyFor (int track) const noexcept
{
    const auto* instrument = track >= 0 && track < kMaxTracks ? liveInstrument (track) : nullptr;
    if (instrument == nullptr)
        return 0;
    // (The FX that are set, not the ones a change is still fading out of: a take that starts now
    // is heard through these. A scene that waits for the last one's take to end has its own in its cell.)
    int samples = std::max (0, instrument->latencySamples());
    const auto& c = cell (track, activeScene);
    const bool waits = soundWaits[(size_t) track].load (std::memory_order_relaxed);
    if (! (waits ? c.liveFx : tracks[(size_t) track].liveFx).load (std::memory_order_relaxed))
        return samples;
    const auto* chain = trackChains[(size_t) track].current.load (std::memory_order_acquire);
    if (const auto* stack = waits && c.fxSet.load (std::memory_order_relaxed) ? dynamic_cast<const MixerFxStack*> (chain) : nullptr)
        samples += std::max (0, stack->signalLatencyWith (c.fx.load()));
    else if (chain != nullptr)
        samples += std::max (0, chain->signalLatencySamples());   // an Amp that is off delays nothing
    if (const auto* plugins = c.inserts.current.load (std::memory_order_acquire))
        samples += std::max (0, plugins->latencySamples());
    return samples;
}

int Engine::trackOfSlot (const Slot& c) const noexcept
{
    const auto index = &c - &slots[0][0];
    return index >= 0 && index < (std::ptrdiff_t) (kMaxTracks * kMaxScenes) ? (int) (index / kMaxScenes) : -1;
}

bool Engine::KeysHost::songPerformance (const uint8_t* data, int size, bool pad) noexcept
{
    const auto type = data[0] & 0xf0;
    const bool release = type == 0x80 || (type == 0x90 && size >= 3 && data[2] == 0)
                      || (type == 0xe0 && size >= 3 && data[1] == 0 && data[2] == 64)
                      || (type == 0xb0 && size >= 3 && (data[1] >= 120 || (data[1] == 64 && data[2] < 64)
                                                         || (data[1] == 1 && data[2] == 0)));
    const auto songMode = e.appMode() == AppMode::Song;
    if (! songMode && ! release)
        return false;

    uint32_t instruments = 0;
    for (int st = 0, n = e.getNumSongTracks(); st < n; ++st)
        if (e.songInstruments[(size_t) st].active != nullptr)
            instruments |= songTrackBit (st);
    const auto targets = e.songKeysMask (instruments);
    bool routed = false;
    for (int st = 0, n = e.getNumSongTracks(); st < n; ++st)
    {
        auto* inst = static_cast<Instrument*> (e.songInstruments[(size_t) st].active);
        if (inst == nullptr || (pad && ! inst->isPads()))
            continue;
        const bool target = songMode && (targets & songTrackBit (st)) != 0;
        if (release || target)
        {
            inst->handleMidi (data, size);
            e.captureSongMidi (st, data, size);
        }
        routed = routed || target;
    }
    return routed;
}

int Engine::KeysHost::numTracks() const noexcept { return e.numTracks; }
int Engine::KeysHost::selectedTrack() const noexcept { return e.selTrack; }
Instrument* Engine::KeysHost::instrument (int track) const noexcept
{
    return track >= 0 && track < kMaxTracks ? e.liveInstrument (track) : nullptr;
}
uint32_t Engine::KeysHost::trackMidiInput (int track) const noexcept
{
    return track >= 0 && track < kMaxTracks ? e.trackMidiInputs[(size_t) track].load (std::memory_order_relaxed) : 0u;
}
float Engine::KeysHost::getValue (KeyTarget target, int param) const noexcept
{
    const auto trackVolume = [this] (int t)
    {
        return t >= 0 && t < kMaxTracks ? (float) VolumeLaw::gainToFader (e.tracks[(size_t) t].volume.load (std::memory_order_relaxed)) : 0.0f;
    };
    switch (target)
    {
        case KeyTarget::TrackVolume:         return trackVolume (param);
        case KeyTarget::SelectedTrackVolume: return trackVolume (e.selTrack);
        case KeyTarget::MasterVolume:        return (float) VolumeLaw::gainToFader (e.masterVolumeTarget.load (std::memory_order_relaxed));
        case KeyTarget::InputMonitor:        return e.inputMonitorTarget.load (std::memory_order_relaxed);
        case KeyTarget::SelectedTrackPan:    return 0.5f * (e.keysPan().load (std::memory_order_relaxed) + 1.0f);
        default:                             return 0.0f;
    }
}
std::atomic<float>& Engine::keysPan() noexcept
{
    // what the keyboard plays, as its macro knobs: the selected track's instrument, else the one
    // the keys play while an audio track is selected. With neither, the selected track's loops.
    if (appMode() == AppMode::Loop)
        for (const auto t : { selTrack, keyboard.getFocusTrack() })
            if (t >= 0 && t < numTracks && getTrackInstrument (t) != nullptr)
                return tracks[(size_t) t].playPan;
    return tracks[(size_t) selTrack].pan;
}

float Engine::getKeyTargetValue (KeyTarget target, int param) const noexcept
{
    switch (target)
    {
        case KeyTarget::Macro:
        {
            const auto* inst = getTrackInstrument (keyboard.getFocusTrack());
            return inst != nullptr && param >= 0 && param < kInstrumentMacros ? inst->getMacro (param) : -1.0f;
        }
        case KeyTarget::TrackVolume:
            return param >= 0 && param < numTracks ? keysHost.getValue (target, param) : -1.0f;
        case KeyTarget::MasterVolume:
        case KeyTarget::InputMonitor:
        case KeyTarget::SelectedTrackVolume:
        case KeyTarget::SelectedTrackPan:
            return keysHost.getValue (target, param);
        default:
            return -1.0f;
    }
}

void Engine::KeysHost::setValue (KeyTarget target, int param, float v) noexcept
{
    v = std::clamp (v, 0.0f, 1.0f);
    switch (target)
    {
        case KeyTarget::TrackVolume:
            if (param >= 0 && param < e.numTracks)
                e.tracks[(size_t) param].volume.store (VolumeLaw::faderToGain (v), std::memory_order_relaxed);
            break;
        case KeyTarget::SelectedTrackVolume:
            e.tracks[(size_t) e.selTrack].volume.store (VolumeLaw::faderToGain (v), std::memory_order_relaxed);
            break;
        case KeyTarget::MasterVolume: e.masterVolumeTarget.store (VolumeLaw::faderToGain (v), std::memory_order_relaxed); break;
        case KeyTarget::InputMonitor: e.inputMonitorTarget.store (v, std::memory_order_relaxed); break;
        case KeyTarget::SelectedTrackPan:
        {
            auto& pan = e.keysPan();
            const auto to = v * 2.0f - 1.0f;
            pan.store (&pan == &e.tracks[(size_t) e.selTrack].pan ? to : snapPlayPan (to), std::memory_order_relaxed);
            break;
        }
        default: break;
    }
}
void Engine::KeysHost::action (Action a) noexcept
{
    if (a >= Action::Count)
        return;
    // a track this adds (a track button on an unused slot, NextTrackOrNew) takes the keys' instrument
    const juce::ScopedValueSetter<int> source (e.keysSource, e.keysInstrumentTrack());
    const juce::ScopedValueSetter<PressSource> from (e.pressSource, PressSource::Keyboard);
    e.doAction (a);
}
bool Engine::KeysHost::requestPadsTrack() noexcept
{
    // The pads have a track, only not in this scene (it is an audio track, or other keys, here):
    // the hit is silent. Another pads track would be one per scene.
    for (int t = 0; t < e.numTracks; ++t)
        for (int s = 0; s < e.numScenes; ++s)
            if (const auto* instrument = e.getSceneInstrument (t, s); instrument != nullptr && instrument->isPads())
                return true;
    UiRequest request;
    request.action = Action::Count;
    request.effect = kPadsTrackEffect;
    request.scene = e.selScene;
    request.track = e.selTrack;
    if (e.slotsInUse().full())
    {
        if (! e.padsFullNoticed)
        {
            e.padsFullNoticed = true;
            e.uiRequests.push (request);   // done = false: the message thread says every track is in use
        }
        return false;
    }
    e.padsFullNoticed = false;
    request.done = true;
    return e.uiRequests.push (request);
}
void Engine::KeysHost::boardMidi (const uint8_t* data, int size) noexcept
{
    // only what the player learned (or is learning) - never the built-in FBV profile
    MidiBinding control;
    int value = 0;
    if (! MidiBinding::identify (data, size, control, value))
        return;
    if (e.learnEntry.load() >= 0 || e.mapping().isControlUsed (control, -1))
    {
        // it came in on a keyboard's port (MidiInputRouter): a press here is a keyboard's
        const juce::ScopedValueSetter<int> source (e.keysSource, e.keysInstrumentTrack());
        const juce::ScopedValueSetter<PressSource> from (e.pressSource, PressSource::Keyboard);
        e.handleMidi (data, size);
    }
}

InputProcessor* Engine::getTrackChain (int track) const noexcept
{
    // an audio track has none (the one its instrument uses in another scene stays in the engine)
    return getTrackInstrument (track) != nullptr ? trackChains[(size_t) track].current.load() : nullptr;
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
    const auto playedTo = publishedClock.load (std::memory_order_acquire);
    for (auto it = pendingFree.begin(); it != pendingFree.end();)
    {
        if (! live || ((int32_t) (done - it->block) >= 1 && playedTo >= it->untilClock))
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
    const auto fading = [this] (const InputProcessor* chain)
    {
        for (const auto& track : fadingPublished)
            for (const auto& f : track)
                if (f.load (std::memory_order_acquire) == chain)
                    return true;
        for (const auto& held : boardPublished)   // the input chain plays on until it has faded out
            if (held.load (std::memory_order_acquire) == chain)
                return true;
        for (const auto& track : fxHeldPublished)   // an instrument's FX play on until they have faded out
            for (const auto& held : track)
                if (held.load (std::memory_order_acquire) == chain)
                    return true;
        for (const auto& held : playbackPublished)   // a scene's playback stack fades out after it
            if (held.load (std::memory_order_acquire) == chain)
                return true;
        return false;
    };
    for (auto it = retiredChains.begin(); it != retiredChains.end();)
    {
        // a replaced instrument still fading out (kInstrumentFadeSeconds) stays until it is silent
        if (! live || ((int32_t) (done - it->afterBlock) >= 0 && ! fading (it->chain.get())))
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
        na->printedFx = it->audio->printedFx.load();
        na->midiTag = it->audio->midiTag;   // the same take, one layer more or less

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

void Engine::serviceWrap()
{
    WrapRequest req;
    while (wrapRequests.pop (req))
        pendingWrap.push_back (req);

    for (auto it = pendingWrap.begin(); it != pendingWrap.end();)
    {
        const auto& st = slotStatus (it->track, it->scene);
        if (st.audio.load() != it->audio || st.undo.load() != it->undo || ! st.wrapPending.load())
        {
            it = pendingWrap.erase (it);   // slot changed meanwhile (cleared, replaced...)
            continue;
        }
        if (st.capturing.load())
        {
            ++it;                          // the overshoot's latency tail is still arriving
            continue;
        }

        const auto gen = st.gen.load (std::memory_order_acquire);
        const auto len = it->length;
        const auto ch = it->channels;
        const auto over = it->over;
        if (len <= 0 || over <= 0 || len + over > it->audio->capacity || ch > it->audio->numChannels)
        {
            it = pendingWrap.erase (it);
            continue;
        }

        // new exact-length buffers with the overshoot folded in; the audio thread only swaps
        // pointers. The undo copy gets the same fold, so an overdub made meanwhile undoes cleanly.
        ClipBuffer* na = nullptr;
        ClipBuffer* nu = nullptr;
        try
        {
            na = new ClipBuffer (ch, len);
            nu = new ClipBuffer (ch, len);
        }
        catch (const std::bad_alloc&)
        {
            delete na;
            ++it;
            continue;
        }
        copyFxPoints (na->fxAutomation, it->audio->fxAutomation, len);
        na->printedFx = it->audio->printedFx.load();
        na->midiTag = nu->midiTag = it->audio->midiTag;   // the take, its overshoot folded in
        const auto* u = it->undo;
        if (u != nullptr)
        {
            copyFxPoints (nu->fxAutomation, u->fxAutomation, len);
            nu->printedFx = u->printedFx.load();
        }

        // (with the gains playback reads the overshoot with until this is installed: pendingFold)
        const auto fold = WrapFold::of (len, over, it->seam, declickSamples, wrapTailFade, it->additive, it->ends);
        for (int c = 0; c < ch; ++c)
        {
            const auto* a = it->audio->channel (c);
            std::memcpy (na->channel (c), a, sizeof (float) * (size_t) len);
            foldOvershoot (na->channel (c), a + len, fold);
            if (u != nullptr && u->capacity >= len && c < u->numChannels)
            {
                std::memcpy (nu->channel (c), u->channel (c), sizeof (float) * (size_t) len);
                foldOvershoot (nu->channel (c), a + len, fold);
            }
        }

        Command cmd;
        cmd.type = Command::Type::WrapInstall;
        cmd.track = it->track;
        cmd.scene = it->scene;
        cmd.a = na;
        cmd.b = nu;
        cmd.expected = it->audio;
        cmd.gen = gen;
        if (post (cmd))
        {
            it = pendingWrap.erase (it);
        }
        else
        {
            delete na;
            delete nu;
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
            if (st.capturing.load() || st.undoPending.load() || st.wrapPending.load())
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
            na->printedFx = nu->printedFx = a->printedFx.load();
            na->stackTag = a->stackTag;   // the same audio, shorter buffer
            na->midiTag = nu->midiTag = a->midiTag;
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

bool Engine::serviceMonoClips()
{
    for (int t = 0; t < transportStatus.numTracks.load(); ++t)
        for (int s = 0; s < transportStatus.numScenes.load(); ++s)
        {
            const auto& st = slotStatus (t, s);
            if (st.channels.load() != 1 || st.length.load() <= 0 || getSceneInstrument (t, s) == nullptr
                || st.capturing.load() || st.canUndo.load() || st.canRedo.load() || st.undoPending.load() || st.wrapPending.load())
                continue;
            ClipSnapshot snap;
            if (! readClip (t, s, snap) || snap.channels != 1
                || (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
                || widenRequested[(size_t) t][(size_t) s] == snap.gen)
                continue;   // (asked for and refused: not until it changes again)
            widenRequested[(size_t) t][(size_t) s] = snap.gen;
            const float* both[] { snap.audio->channel (0), snap.audio->channel (0) };
            const bool posted = postFadeSwap (t, s, snap, both, 2, snap.audio->stackTag, snap.audio->midiTag, true);
            if (! posted)
                widenRequested[(size_t) t][(size_t) s] = 0;
            return posted;   // one a tick
        }
    return false;
}

void Engine::service()
{
    // free first: every status read below then sees only buffers that stay alive until the
    // next service() call
    serviceRetired();
    serviceUndo();
    serviceWrap();

    if (poolThread != nullptr)
        poolThread->notify();
    else
        refillPool();

    // (a loop that gets its second channel gets a buffer of its exact length with it)
    if (! serviceMonoClips())
        serviceCompaction();
    serviceFreeze();
    serviceSongRecorder();
    serviceMonitorRule();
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
                          double exactLength, int layerCount, const FxAutomation* automation, bool printedFx,
                          uint32_t stackTag, const ClipBuffer** posted, uint32_t midiTag)
{
    return postClip (prepareClip (track, scene, data, numChannels, length, exactLength, layerCount, automation),
                     printedFx, stackTag, posted, midiTag);
}

Engine::PreparedClip Engine::prepareClip (int track, int scene, const float* const* data, int numChannels,
                                          int64_t length, double exactLength, int layerCount, const FxAutomation* automation)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes || length <= 0 || numChannels <= 0)
        return {};

    // (two where an instrument plays: an overdub is recorded in its stereo, at its pan)
    const auto ch = getSceneInstrument (track, scene) != nullptr ? 2 : std::clamp (numChannels, 1, 2);
    PreparedClip clip;
    try
    {
        clip.audio = std::make_unique<ClipBuffer> (ch, length);
       #if LOOPMIND_TEST_SEAMS
        if (track == failClipUndoAllocationOnTrack) throw std::bad_alloc();
       #endif
        clip.undo = std::make_unique<ClipBuffer> (ch, length);
        if (automation != nullptr)
        {
            copyFxPoints (clip.audio->fxAutomation, *automation, length);
            if (clip.audio->fxAutomation.count > 0)
                ensureReplayChain (track);
            clip.undo->fxAutomation = clip.audio->fxAutomation;
        }
    }
    catch (const std::bad_alloc&)
    {
        return {};
    }
    for (int c = 0; c < ch; ++c)
        std::memcpy (clip.audio->channel (c), data[std::min (c, numChannels - 1)], sizeof (float) * (size_t) length);

    auto& cmd = clip.command;
    cmd.type = Command::Type::Install;
    cmd.track = track;
    cmd.scene = scene;
    cmd.i64 = length;
    cmd.value = exactLength > 0.0 && std::abs (exactLength - (double) length) < 1.0 ? exactLength : 0.0;
    cmd.channels = ch;
    cmd.layerCount = layerCount;
    return clip;
}

bool Engine::postClip (PreparedClip clip, bool printedFx, uint32_t stackTag, const ClipBuffer** posted, uint32_t midiTag)
{
    if (! clip) return false;
    auto& cmd = clip.command;
    cmd.a = clip.audio.get();
    cmd.b = clip.undo.get();
    // A loop is finished audio on every track: an older project's dry ones were rendered before they came here.
    juce::ignoreUnused (printedFx);
    cmd.a->printedFx = cmd.b->printedFx = true;
   #if LOOPMIND_TEST_SEAMS
    if (installsDryClips)
        cmd.a->printedFx = cmd.b->printedFx = printedFx || getSceneInstrument (cmd.track, cmd.scene) == nullptr;
   #endif
    cmd.a->stackTag = stackTag;
    cmd.a->midiTag = cmd.b->midiTag = midiTag;
    if (! post (cmd))
        return false;
    clip.audio.release();
    clip.undo.release();
    installed = true;
    lastInstallBlock = transportStatus.blocksProcessed.load();
    if (posted != nullptr)
        *posted = cmd.a;
    return true;
}

bool Engine::copyClip (int st, int ss, int dt, int ds, const ClipBuffer** posted)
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
                        &snap.audio->fxAutomation, snap.audio->printedFx, snap.audio->stackTag, posted,
                        snap.audio->midiTag);
}

bool Engine::fadeSwapClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                           uint32_t stackTag, uint32_t midiTag)
{
    ClipSnapshot snap;
    if (! readClip (track, scene, snap) || numChannels <= 0 || length != snap.length)
        return false;
    if (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
        return false;
    return postFadeSwap (track, scene, snap, data, numChannels, stackTag, midiTag, false);
}

bool Engine::postFadeSwap (int track, int scene, const ClipSnapshot& snap, const float* const* data, int numChannels,
                           uint32_t stackTag, uint32_t midiTag, bool sameAudio)
{
    const auto length = snap.length;
    const auto ch = std::clamp (numChannels, 1, 2);
    ClipBuffer* a = nullptr;
    ClipBuffer* u = nullptr;
    try
    {
        a = new ClipBuffer (ch, length);
        u = new ClipBuffer (ch, length);
    }
    catch (const std::bad_alloc&)
    {
        delete a;
        delete u;
        return false;
    }
    a->printedFx = u->printedFx = snap.audio->printedFx.load();
    copyFxPoints (a->fxAutomation, snap.audio->fxAutomation, length);
    u->fxAutomation = a->fxAutomation;
    a->stackTag = stackTag;
    a->midiTag = u->midiTag = midiTag;
    for (int c = 0; c < ch; ++c)
        std::memcpy (a->channel (c), data[std::min (c, numChannels - 1)], sizeof (float) * (size_t) length);

    Command cmd;
    cmd.type = Command::Type::FadeSwap;
    cmd.flag = sameAudio;
    cmd.track = track;
    cmd.scene = scene;
    cmd.a = a;
    cmd.b = u;
    cmd.expected = snap.audio;
    cmd.gen = snap.gen;
    cmd.i64 = length;
    cmd.channels = ch;
    if (! post (cmd))
    {
        delete a;
        delete u;
        return false;
    }
    return true;
}

bool Engine::moveClip (int st, int ss, int dt, int ds)
{
    if (st < 0 || st >= kMaxTracks || ss < 0 || ss >= kMaxScenes)
        return false;
    // read before the copy: a change after it (an overdub, an edit) keeps the source
    const auto version = slotStatus (st, ss).contentVersion.load (std::memory_order_acquire);
    ClipSnapshot snap;
    const ClipBuffer* copy = nullptr;
    if (! readClip (st, ss, snap) || ! copyClip (st, ss, dt, ds, &copy))
        return false;
    return clearMovedClip (st, ss, snap.audio, version, dt, ds, copy);
}

bool Engine::clearMovedClip (int track, int scene, ClipBuffer* audio, uint32_t contentVersion, int dstTrack,
                             int dstScene, const ClipBuffer* copy)
{
    if (audio == nullptr || copy == nullptr)
        return false;
    Command c;
    c.type = Command::Type::ClearMoved;
    c.track = track;
    c.scene = scene;
    c.expected = audio;
    c.gen = contentVersion;
    c.i64 = dstTrack;
    c.layerCount = dstScene;
    c.installed = copy;
    return post (c);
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
    na->printedFx = nu->printedFx = snap.audio->printedFx.load();
    na->midiTag = nu->midiTag = snap.audio->midiTag;   // two passes of the take: its MIDI doubles with it
    for (int c = 0; c < snap.channels; ++c)
    {
        const auto* src = snap.audio->channel (c);
        auto* dst = na->channel (c);
        std::memcpy (dst, src, sizeof (float) * (size_t) std::min (len, newLen));
        if (second < newLen)
            std::memcpy (dst + second, src, sizeof (float) * (size_t) std::min (len, newLen - second));
        // (a fractional length can round to a sample more than two passes hold: never a silent one)
        for (auto i = std::max (len, second + len); i < newLen; ++i)
            dst[i] = src[(i - second) % len];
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
    // Free mode never waits for a grid: recordings start on the press and are phase-locked
    // to their scene's loop instead (startRecord / requestEndRecord).
    if (quantize == Quantize::Off || mode == LoopMode::Free)
        return earliest;

    const auto g = grid();
    const double bar = g.barLength();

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
    // a note struck on the old timeline came before anything on the new one (its position
    // would read as a new note at the end of every shorter take: no tail)
    lastNoteOnPos.fill (std::numeric_limits<int64_t>::min() / 4);
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            closeCaptureWindow (t, s);
}
void Engine::closeCaptureWindow (int t, int s) noexcept
{
    auto& c = slot (t, s);
    c.recStart = c.recEnd = 0;
    c.dubStart = c.dubEnd = 0;
    c.seamFold = 0;
    c.dubFadeOut = 0;
    // an instrument tail or an undecided overshoot of the old timeline: its positions
    // mean nothing in the new one (the slot would read as capturing until they pass)
    if (c.wrapDeferred)
    {
        c.wrapDeferred = false;
        c.wrapAdditive = false;
        requestWrap (t, s);
    }
    if (c.tailOpen())
        endTail (c, c.tailFrom, false);
    c.tailFrom = c.tailEnd = 0;
    c.tailDecided = false;
    if (tailRings[(size_t) t].owner == &c)
        tailRings[(size_t) t].owner = nullptr;
}

void Engine::keepCaptureWindows (int64_t shift) noexcept
{
    // The timeline restarts at 0 while takes stopped by Stop All still record their ends (the
    // record latency and the fade): their windows and loop phases move to the new timeline,
    // so the ends are recorded on where they belong.
    for (auto& at : lastNoteOnPos)
        if (at > std::numeric_limits<int64_t>::min() / 8)
            at -= shift;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.recEnd <= shift && c.dubEnd <= shift && ! (c.tailOpen() && c.tailEnd > shift))
            {
                closeCaptureWindow (t, s);   // over: it does not open again on the new timeline
                continue;
            }
            for (auto* p : { &c.recStart, &c.recEnd, &c.dubStart, &c.dubEnd, &c.dubFadeFrom, &c.tailFrom, &c.tailEnd,
                             &c.tailNotesFrom, &c.anchor })
                if (*p != kForever)
                    *p -= shift;
            c.phase -= (double) shift;
        }
}

int64_t Engine::ensureRunning (bool forRecord) noexcept
{
    const bool restart = stopping;
    if (restart)
    {
        // a start during the Stop All tail: the old timeline ends now
        const auto shift = pos;
        finishStop (true);
        keepCaptureWindows (shift);
    }

    if (running)
        return pos;

    running = true;
    pos = 0;
    origin = 0;
    sceneOrigin.fill (0);    // every scene's loop restarts with the new timeline
    metronome.reset();
    if (! restart)
        closeCaptureWindows();   // windows from an earlier run are on the old timeline

    if (forRecord && countInBars > 0 && mode == LoopMode::Tempo)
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
    // stamped with the block that retires it: freed once that block has published, and once
    // a loop tail (kLoopDeclickSeconds) that may still read it has played out
    if (b != nullptr)
        garbage.push ({ b, transportStatus.blocksProcessed.load (std::memory_order_relaxed),
                        clock + declickSamples + kChunk });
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
        bpm = TempoGrid::freeTempo (sampleRate, masterLength, requested, numerator, denominator);
    }
    else
    {
        bpm = requested;
    }
    if (mode == LoopMode::Free && sceneLen[(size_t) activeScene] > 0)
        sceneTempo[(size_t) activeScene] = bpm;
}

//==============================================================================
// Free mode: every scene has its own loop length L (see docs/DESIGN.md, "Scene loops")
double Engine::takeUnitFor (const Slot& c, int s) const noexcept
{
    const auto unit = snapUnitFor (s);
    return c.audio != nullptr && (int64_t) std::llround (unit) > c.audio->capacity ? 0.0 : unit;
}

double Engine::snapUnitFor (int s) const noexcept
{
    if (mode == LoopMode::Tempo)
        return grid().barLength();
    return (double) sceneLen[(size_t) s];
}

bool Engine::trackHasClips (int t) const noexcept
{
    for (int s = 0; s < kMaxScenes; ++s)
        if (slots[(size_t) t][(size_t) s].state != ClipState::Empty)
            return true;
    return false;
}

bool Engine::sceneHasClips (int s) const noexcept
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto st = slots[(size_t) t][(size_t) s].state;
        if (st != ClipState::Empty && st != ClipState::ArmedRecord)
            return true;
    }
    return false;
}

bool Engine::sceneRunning (int s, bool includeClick) const noexcept
{
    if (! running || stopping)
        return false;
    for (int t = 0; t < numTracks; ++t)
    {
        const auto st = slots[(size_t) t][(size_t) s].state;
        if (st == ClipState::Playing || st == ClipState::Overdubbing || st == ClipState::Recording)
            return true;
    }
    return includeClick && s == activeScene && clickOn();   // (heard here: a muted click holds no grid)
}

int64_t Engine::sceneBoundaryAtOrBefore (int s, int64_t p) const noexcept
{
    const auto len = sceneLen[(size_t) s];
    if (len <= 0)
        return p;
    const auto d = p - sceneOrigin[(size_t) s];
    auto k = d / len;
    if (d < 0 && k * len != d)
        --k;   // floor division
    return sceneOrigin[(size_t) s] + k * len;
}

void Engine::syncSceneMutes() noexcept
{
    if (activeScene < 0 || activeScene >= kMaxScenes)
        return;
    for (size_t t = 0; t < tracks.size(); ++t)
        sceneMutes[t][(size_t) activeScene].store (tracks[t].mute.load (std::memory_order_relaxed), std::memory_order_relaxed);
}

void Engine::setMuteIn (int t, int scene, bool muted) noexcept
{
    if (t < 0 || t >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return;
    sceneMutes[(size_t) t][(size_t) scene].store (muted, std::memory_order_relaxed);
    if (scene == activeScene)
        tracks[(size_t) t].mute.store (muted, std::memory_order_relaxed);
}

void Engine::initSceneMutes (int firstTrack, int endTrack, int firstScene, int endScene) noexcept
{
    for (int t = std::max (0, firstTrack); t < std::min (endTrack, kMaxTracks); ++t)
        for (int s = std::max (0, firstScene); s < std::min (endScene, kMaxScenes); ++s)
            sceneMutes[(size_t) t][(size_t) s].store (tracks[(size_t) t].mute.load (std::memory_order_relaxed), std::memory_order_relaxed);
}

bool Engine::sceneMuted (int track, int scene) const noexcept
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return false;
    if (scene == transportStatus.activeScene.load (std::memory_order_relaxed))
        return tracks[(size_t) track].mute.load (std::memory_order_relaxed);
    return sceneMutes[(size_t) track][(size_t) scene].load (std::memory_order_relaxed);
}

uint32_t Engine::sceneMuteMask (int scene) const noexcept
{
    uint32_t mask = 0;
    for (int t = 0; t < kMaxTracks; ++t)
        if (sceneMuted (t, scene))
            mask |= 1u << t;
    return mask;
}

void Engine::setSceneMute (int track, int scene, bool muted)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return;
    if (scene == transportStatus.activeScene.load (std::memory_order_relaxed))
        tracks[(size_t) track].mute.store (muted);   // seen at once (the audio thread sets it again)
    Command c;
    c.type = Command::Type::SetSceneMute;
    c.track = track;
    c.scene = scene;
    c.flag = muted;
    post (c);
}

void Engine::setSceneMutes (int scene, uint32_t mask)
{
    if (scene < 0 || scene >= kMaxScenes)
        return;
    if (scene == transportStatus.activeScene.load (std::memory_order_relaxed))
        for (int t = 0; t < kMaxTracks; ++t)
            tracks[(size_t) t].mute.store ((mask >> t & 1u) != 0);
    Command c;
    c.type = Command::Type::SetSceneMutes;
    c.scene = scene;
    c.i64 = (int64_t) mask;
    post (c);
}

void Engine::storeSceneState (int scene) noexcept
{
    constexpr auto rl = std::memory_order_relaxed;
    if (scene < 0 || scene >= kMaxScenes)
        return;
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto index = (size_t) t;
        const auto& tp = tracks[index];
        auto& c = cell (t, scene);
        const auto* instrument = static_cast<const Instrument*> (c.instrument.current.load (std::memory_order_acquire));
        kindMonitorOff[index][instrument != nullptr ? 1 : 0].store (! tp.monitor.load (rl), rl);
        if (soundWaits[index].load (rl))
            continue;   // it still sounds as the scene before: this one's settings are in the cell
        c.on.store (tp.instrumentOn.load (rl), rl);
        c.liveFx.store (tp.liveFx.load (rl), rl);
        c.replayFx.store (tp.replayFx.load (rl), rl);
        c.replayFxChanges.store (tp.replayFxChanges.load (rl), rl);
        c.captureFxChanges.store (tp.captureFxChanges.load (rl), rl);
        c.midiInput.store (trackMidiInputs[index].load (rl), rl);
        c.pan.store (tp.playPan.load (rl), rl);
        if (instrument == nullptr)
            continue;
        for (int i = 0; i < kInstrumentMacros; ++i)
            c.macros[(size_t) i].store (instrument->getMacro (i), rl);
        c.preset.store (instrument->getPresetIndex(), rl);
        if (const auto* chain = dynamic_cast<const MixerFxStack*> (trackChains[index].current.load (std::memory_order_acquire)))
        {
            c.fx.store (chain->snapshot());
            c.fxSet.store (true, rl);
        }
    }
}

void Engine::loadSceneState (int scene) noexcept
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto index = (size_t) t;
        if (printWhenDry[index] >= 0)
        {
            markTrackPrinted (t, printWhenDry[index]);   // its loops stop here: nothing left to fade out
            printWhenDry[index] = -1;
        }
        keysWait[index] = false;
        const auto* now = liveInstrument (t);
        if (now != nullptr && soundScene[index] != scene && closesTakeOutside (t, scene)
            && cell (t, scene).instrument.current.load (std::memory_order_acquire) == now)
        {
            // the take this launch closed still records its last samples: they are the instrument as
            // it was played (settleSceneSounds goes on from here)
            soundWaits[index].store (true);
            takePlaybackFx (t, true);
            continue;
        }
        loadTrackState (t, scene, true);
    }
}

bool Engine::closesTakeOutside (int t, int scene) const noexcept
{
    if (! running)
        return false;
    for (int s = 0; s < kMaxScenes; ++s)
        if (s != scene)
        {
            const auto& c = slots[(size_t) t][(size_t) s];
            if ((c.recEnd > pos && c.recEnd != kForever) || (c.dubEnd > pos && c.dubEnd != kForever))
                return true;
        }
    return false;
}

void Engine::settleSceneSounds (bool blockStart, bool wasRunning) noexcept
{
    if (resetsPosted.load (std::memory_order_acquire) != resetsApplied.load (std::memory_order_relaxed))
        return;   // (the message thread is writing the next project's settings)
    for (int t = 0; t < kMaxTracks; ++t)
        if (soundWaits[(size_t) t].load (std::memory_order_relaxed)
            && (! closesTakeOutside (t, activeScene)
                || (blockStart && cell (t, activeScene).instrument.current.load (std::memory_order_acquire) != liveInstrument (t))))
            loadTrackState (t, activeScene, wasRunning);
}

void Engine::loadTrackState (int t, int scene, bool wasRunning) noexcept
{
    constexpr auto rl = std::memory_order_relaxed;
    const auto index = (size_t) t;
    auto& tp = tracks[index];
    const auto& c = cell (t, scene);
    soundScene[index] = scene;
    if (soundWaits[index].load (rl))
    {
        soundWaits[index].store (false);
        std::atomic_thread_fence (std::memory_order_seq_cst);   // (setSceneValues)
    }
    auto* instrument = static_cast<Instrument*> (c.instrument.current.load (std::memory_order_acquire));
    tp.playPan.store (c.pan.load (rl), rl);
    tp.instrumentOn.store (c.on.load (rl), rl);
    tp.liveFx.store (c.liveFx.load (rl), rl);
    tp.replayFx.store (c.replayFx.load (rl), rl);
    tp.replayFxChanges.store (c.replayFxChanges.load (rl), rl);
    tp.captureFxChanges.store (c.captureFxChanges.load (rl), rl);
    trackMidiInputs[index].store (c.midiInput.load (rl), rl);
    if (instrument != nullptr)
    {
        if (const auto preset = c.preset.load (rl); preset >= 0 && ! instrument->isPlugin() && instrument->getPresetIndex() != preset)
            instrument->selectVariant (preset);
        for (int i = 0; i < kInstrumentMacros; ++i)
            instrument->setMacro (i, c.macros[(size_t) i].load (rl));
        if (auto* chain = dynamic_cast<MixerFxStack*> (trackChains[index].current.load (std::memory_order_acquire));
            chain != nullptr && c.fxSet.load (rl))
        {
            const auto fx = c.fx.load();
            for (int i = 0; i < std::min (fx.count, kMaxFxSlots); ++i)
                chain->updateSlot (i, fx.slots[(size_t) i]);
        }
    }
    takeSceneProcessors (t, wasRunning);
}

void Engine::takeSceneProcessors (int t, bool wasRunning) noexcept
{
    const auto index = (size_t) t;
    takeInstrument (t, static_cast<Instrument*> (cell (t, activeScene).instrument.current.load (std::memory_order_acquire)), wasRunning);
    takePlaybackFx (t, wasRunning);
    takeTrackFx (t, wasRunning);
    for (auto* chain : { instrumentSlots[index].active, playbackFx[index].active, trackInserts[index].active, replayInserts[index].active })
        if (chain != nullptr)
            chain->setHostTempo (bpm);
}

void Engine::takeInstrument (int track, Instrument* now, bool wasRunning) noexcept
{
    // A replaced or removed instrument fades out (kInstrumentFadeSeconds): it stays alive
    // (serviceRetired) while fadingPublished names it. After a device stop it may be gone.
    const auto t = (size_t) track;
    instrumentSlots[t].active = now;
    if (now != seenInstrument[t])
        panReseeds[t] = wasRunning && now != nullptr && seenInstrument[t] != nullptr;
    if (! wasRunning)
    {
        fadingInstrument[t].fill (nullptr);
        instrumentFadeLeft[t].fill (0);
        for (auto& published : fadingPublished[t])
            published.store (nullptr, std::memory_order_release);
    }
    else if (now != seenInstrument[t])
    {
        if (seenInstrument[t] != nullptr)
        {
            // a free place, else the one nearest its end (it is all but silent)
            size_t k = 0;
            for (size_t j = 0; j < fadingInstrument[t].size(); ++j)
                if (fadingInstrument[t][j] == nullptr || instrumentFadeLeft[t][j] < instrumentFadeLeft[t][k])
                {
                    k = j;
                    if (fadingInstrument[t][j] == nullptr)
                        break;
                }
            if (fadingInstrument[t][k] != nullptr)
                fadingInstrument[t][k]->panic();   // (it may play again in another scene: no note hangs)
            fadingInstrument[t][k] = seenInstrument[t];
            // (what records it now takes its fade-out; a take that starts after this does not)
            fadeIntoCapture[t] = false;
            for (int s = 0; s < kMaxScenes && ! fadeIntoCapture[t]; ++s)
                fadeIntoCapture[t] = capturing (slot (track, s));
            instrumentFadeLeft[t][k] = instrumentFadeTotal;
            // it fades from the level its On switch gave it (Off: silent), on the ramp it was on
            fadingOnGain[t][k] = instrumentOnGain[t];
            fadingOnTarget[t][k] = instrumentOnTarget[t];
            fadingPublished[t][k].store (seenInstrument[t], std::memory_order_release);
        }
        // back while it still fades out (a scene launched and left at once): it rises again from
        // the level it has reached
        for (size_t j = 0; now != nullptr && j < fadingInstrument[t].size(); ++j)
            if (fadingInstrument[t][j] == now)
            {
                instrumentOnGain[t].current = (float) instrumentFadeLeft[t][j] / (float) (instrumentFadeTotal + 1) * fadingOnGain[t][j].current;
                fadingInstrument[t][j] = nullptr;
                instrumentFadeLeft[t][j] = 0;
                fadingPublished[t][j].store (nullptr, std::memory_order_release);
            }
    }
    seenInstrument[t] = now;
}

void Engine::takePlaybackFx (int track, bool wasRunning) noexcept
{
    const auto t = (size_t) track;
    auto& c = cell (track, activeScene);
    auto* now = c.playback.current.load (std::memory_order_acquire);
    auto* was = playbackFx[t].active;
    // a scene with no stack of its own: the last scene's fades out with the loop it played
    const bool fadesOut = wasRunning && was != nullptr && was != now && ! c.playbackOn.load (std::memory_order_relaxed)
                          && playbackFxMix[t].current > 0.0f;
    playbackFx[t].active = fadesOut ? was : now;
    playbackPublished[t].store (fadesOut ? was : nullptr, std::memory_order_release);
}

void Engine::activateScene (int s) noexcept
{
    if (s != activeScene && s >= 0 && s < kMaxScenes)
    {
        // the scene that goes keeps its mutes; the one that comes brings its own, from this
        // sample (renderTrack fades each track's loops to it over kMuteFadeSeconds)
        syncSceneMutes();
        for (size_t t = 0; t < tracks.size(); ++t)
            tracks[t].mute.store (sceneMutes[t][(size_t) s].load (std::memory_order_relaxed), std::memory_order_relaxed);
        // ... and so does every track's instrument, plugins, FX and switches. (Not between a reset
        // being posted and applied: the message thread is writing the next project's.)
        const bool swap = resetsPosted.load (std::memory_order_acquire) == resetsApplied.load (std::memory_order_relaxed);
        if (swap)
        {
            monitorSwaps.fetch_add (1, std::memory_order_acq_rel);
            // (worked out before anything moves: the tracks that change kind there, and who
            // monitors their inputs then)
            const auto before = monitorState (activeScene, slotsInUse());
            const auto monitors = monitorsIn (s, before, selTrack);
            storeSceneState (activeScene);
            activeScene = s;
            loadSceneState (s);
            applyMonitors (before, monitors);
        }
        else
        {
            soundScene.fill (s);
            for (auto& waits : soundWaits)
                waits.store (false);
        }
        activeScene = s;
        transportStatus.activeScene.store (s, std::memory_order_release);   // whoever reads it finds the scene's values in place
        if (swap)
            monitorSwaps.fetch_add (1, std::memory_order_acq_rel);
    }
    activeScene = s;
    if (mode != LoopMode::Free)
        return;
    const auto len = sceneLen[(size_t) s];
    masterLength = len;
    if (len <= 0)
        return;
    origin = sceneOrigin[(size_t) s];
    setTempo (TempoGrid::freeTempo (sampleRate, len, sceneTempo[(size_t) s], numerator, denominator));   // whole bars of L at the current time signature
}

void Engine::setSceneFromClip (int s, const Slot& c) noexcept
{
    const auto bars = freeBars > 0 ? freeBars
                                   : TempoGrid::autoBarsForLength (sampleRate, c.length, numerator, denominator);
    sceneLen[(size_t) s] = c.length;
    sceneOrigin[(size_t) s] = c.anchor;
    sceneTempo[(size_t) s] = TempoGrid::bpmForLength (sampleRate, c.length, bars, numerator, denominator);
    for (int t = 0; t < kMaxTracks; ++t)
        if (&slot (t, s) == &c)
            sceneMaster[(size_t) s] = t;   // the loop-region editor lets only this clip trim L
    activateScene (s);
}

void Engine::setSceneLoop (int s, int64_t len, double tempo) noexcept
{
    sceneLen[(size_t) s] = std::max<int64_t> (0, len);
    sceneTempo[(size_t) s] = len > 0 ? std::max (0.0, tempo) : 0.0;
    if (s == activeScene)
        activateScene (s);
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
int64_t Engine::roundStart (double at) noexcept
{
    // (half a sample rounds up on both sides of zero: a timeline that starts again while a loop
    // still records its end moves the loop's phase below zero, and its rounds must begin on the
    // same samples as before)
    return (int64_t) std::floor (at + 0.5);
}
void Engine::initCursor (const Slot& c, int64_t p, LoopCursor& cur) noexcept
{
    auto k = std::floor (((double) p - c.phase) / c.exactLen);
    auto start = roundStart (c.phase + k * c.exactLen);
    if (start > p)
    {
        k -= 1.0;
        start = roundStart (c.phase + k * c.exactLen);
    }
    auto next = roundStart (c.phase + (k + 1.0) * c.exactLen);
    if (next <= p)
    {
        k += 1.0;
        start = next;
        next = roundStart (c.phase + (k + 1.0) * c.exactLen);
    }
    cur.k = k;
    cur.start = start;
    cur.next = next;
}

int Engine::roundWrites (const Slot& c, const LoopCursor& cur, int64_t p) noexcept
{
    // (after cursorIndex (c, cur, p)) a round one sample longer than the clip plays the last
    // sample twice: only the second of the two writes it, so that neither plays what this round
    // adds. A round one sample shorter leaves the last sample out: its last write goes there as well.
    if (p + 2 == cur.next && p - cur.start == c.length - 1)
        return 0;
    return c.length > 1 && p + 1 == cur.next && p - cur.start == c.length - 2 ? 2 : 1;
}
int64_t Engine::cursorIndex (const Slot& c, LoopCursor& cur, int64_t p) noexcept
{
    while (p >= cur.next)
    {
        cur.k += 1.0;
        cur.start = cur.next;
        cur.next = roundStart (c.phase + (cur.k + 1.0) * c.exactLen);
    }
    // a period of length+1 repeats the last sample once; nothing accumulates
    return std::clamp<int64_t> (p - cur.start, 0, c.length - 1);
}

//==============================================================================
void Engine::cycle (int t, int s) noexcept
{
    // The one-switch cycle: empty -> record -> close and play -> mute <-> unmute (press mode
    // MUTE) or overdub <-> play (OVERDUB). A press that records or launches a loop on a muted
    // track unmutes it when that loop starts, so the new loop is heard.
    auto& c = slot (t, s);
    const bool overdubMode = pressMode() == PressMode::Overdub;
    switch (c.state)
    {
        case ClipState::Empty:
            requestRecord (t, s);
            if (! overdubMode && (tracks[(size_t) t].mute.load (std::memory_order_relaxed) || muteAt[(size_t) t] >= 0))
                scheduleMute (t, s, false, c.state == ClipState::ArmedRecord && c.pending != Pending::None ? c.fireAt : pos);
            break;
        case ClipState::ArmedRecord:
            c.state = ClipState::Empty;
            c.pending = Pending::None;
            c.needsBuffers = false;
            undoPressKind (t, s, c);
            break;
        case ClipState::Recording:
            if (c.pending != Pending::EndRecord || c.pendingAuto)
                requestEndRecord (t, s, false);
            break;
        case ClipState::Playing:
            if (c.pending == Pending::Stop)
                c.pending = Pending::None;
            else if (overdubMode)
                startOverdub (c);
            else
                pressMute (t);
            break;
        case ClipState::Overdubbing: endOverdub (c); break;   // (an overdub started from the clip menu)
        case ClipState::Stopped:
            launchScene (s, t);
            if (! overdubMode && (tracks[(size_t) t].mute.load (std::memory_order_relaxed) || muteAt[(size_t) t] >= 0))
                scheduleMute (t, s, false, c.pending == Pending::Play ? c.fireAt : pos);
            break;
    }
}

void Engine::scheduleMute (int t, int scene, bool muted, int64_t at) noexcept
{
    const auto index = (size_t) t;
    if (! running || stopping || at <= pos)
    {
        if (scene >= 0 && scene < kMaxScenes && scene != activeScene)
            sceneMutes[index][(size_t) scene].store (muted, std::memory_order_relaxed);   // the scene that asked
        else
            tracks[index].mute.store (muted, std::memory_order_relaxed);
        muteAt[index] = -1;
        return;
    }
    muteAt[index] = at;
    muteTo[index] = muted;
    muteScene[index] = scene;
}

void Engine::pressMute (int t) noexcept
{
    const auto index = (size_t) t;
    if (muteAt[index] >= 0)
    {
        muteAt[index] = -1;   // pressed again before its beat / bar: the change is called off
        return;
    }
    const bool muted = ! tracks[index].mute.load (std::memory_order_relaxed);
    auto at = pos;
    if (const auto timing = muteTiming(); timing != MuteTiming::Instant && running && ! stopping)
    {
        const auto g = grid();
        const auto unit = timing == MuteTiming::NextBeat ? g.beatLength() : g.barLength();
        at = g.ceilToGrid (pos, unit);
    }
    scheduleMute (t, activeScene, muted, at);
}

void Engine::startOverdubCommand (int t, int s) noexcept
{
    auto& c = slot (t, s);
    if (c.state == ClipState::Playing)
    {
        if (c.pending == Pending::Stop)
            c.pending = Pending::None;
        startOverdub (c);
    }
    else if (c.state == ClipState::Overdubbing)
    {
        endOverdub (c);
    }
}

bool Engine::restoreTentativeMute (int t) noexcept
{
    const auto saved = tentativeMutes[(size_t) t];
    tentativeMutes[(size_t) t] = {};
    if (clock > saved.until)
        return false;
    tracks[(size_t) t].mute.store (saved.muted, std::memory_order_relaxed);
    muteAt[(size_t) t] = saved.at;
    muteTo[(size_t) t] = saved.to;
    muteScene[(size_t) t] = saved.scene;
    return true;
}

void Engine::requestRecord (int t, int s) noexcept
{
    auto& c = slot (t, s);
    const bool haveBuffers = c.audio != nullptr || takeFromPool (c.audio, c.undo);

    const auto earliest = ensureRunning (true);
    // Arming owns the scene immediately, even during a count-in or a wait for buffers.
    selScene = s;
    takeScene (s);
    applyPressKind (t, s);   // the scene is active: what its track is there follows the press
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

void Engine::applyPressKind (int t, int s) noexcept
{
    const auto index = (size_t) t;
    auto& c = slot (t, s);
    if (pressSource == PressSource::Board && (liveInstrument (t) != nullptr || keysWait[index]))
    {
        // The pedalboard records the input chain: the track is an audio track in this scene from
        // this sample. The instrument (it stays in its other scenes) fades out beside the take; the
        // message thread takes its FX and plugins out of the scene (kBecameAudio).
        UiRequest request;
        request.effect = kTrackKindEffect;
        request.instance = kBecameAudio;
        request.track = t;
        request.scene = s;
        request.done = true;
        if (! uiRequests.push (request))
            return;
        storeSceneState (s);   // what the scene had, for an undo
        monitorSwaps.fetch_add (1, std::memory_order_acq_rel);
        const auto before = monitorState (s, slotsInUse());
        cell (t, s).instrument.current.store (nullptr, std::memory_order_release);
        applyMonitors (before, monitorsIn (s, before, selTrack));   // it takes the input's MON (an undo gives it back)
        monitorSwaps.fetch_add (1, std::memory_order_acq_rel);
        keysWait[index] = false;
        if (soundWaits[index].load (std::memory_order_relaxed))
            loadTrackState (t, s, true);
        else
            takeSceneProcessors (t, true);
        c.kindChanged = true;
    }
    else if (pressSource == PressSource::Keyboard && liveInstrument (t) == nullptr && ! keysWait[index])
    {
        // A keyboard records an instrument: the message thread puts one in, and the take that
        // starts now reads silence until it is there (adoptKeysInstrument).
        UiRequest request;
        request.effect = kTrackKindEffect;
        request.instance = kWantsKeys;
        request.track = t;
        request.scene = s;
        request.keysTrack = keysSource;
        request.keys = true;
        if (! uiRequests.push (request))
            return;
        keysWait[index] = true;
        c.kindChanged = true;
    }
}

void Engine::undoPressKind (int t, int s, Slot& c) noexcept
{
    if (! c.kindChanged)
        return;
    c.kindChanged = false;
    keysWait[(size_t) t] = false;
    UiRequest request;
    request.effect = kTrackKindEffect;
    request.instance = kKindUndone;
    request.track = t;
    request.scene = s;
    uiRequests.push (request);
}

uint32_t Engine::newMidiTag() noexcept
{
    midiTagCounter = (midiTagCounter + 1) & ~kMidiTagEngine;
    if (midiTagCounter == 0)
        midiTagCounter = 1;
    return kMidiTagEngine | midiTagCounter;
}

void Engine::beginTakeMidi (int t, int s, Slot& c) noexcept
{
    c.midiHeld.fill (0);
    c.midiSustain = false;
    c.midiStateSent = false;
    c.midiLastDub = false;
    c.midiLatency = c.recLatency - c.recSound;
    c.midiGaps = 0;
    if (c.undo != nullptr)
        c.undo->midiTag = c.audio->midiTag;
    if (c.audio->midiTag == 0)
        return;
    MidiCaptureEvent e;
    e.kind = MidiCaptureEvent::Kind::TakeBegin;
    e.track = (int16_t) t;
    e.scene = (int16_t) s;
    e.tag = c.audio->midiTag;
    pushMidiCapture (e);
}

void Engine::startRecord (int t, int s) noexcept
{
    auto& c = slot (t, s);
    const auto lat = recordLatencyFor (t);
    const bool instrumentTake = liveInstrument (t) != nullptr;
    // the input chain's output is stereo (a mono guitar leaves its chorus or reverb in stereo);
    // a board input with no chain and no plugins is the input as it is
    const bool boardFx = recordsBoard (t) && (inputChain.active != nullptr || boardInserts() != nullptr);
    const auto stereo = tracks[(size_t) t].stereoInput.load() || instrumentTake || boardFx;

    // Free mode with a scene loop L: start now, phase-locked. The clip's phase 0 is the
    // scene's last loop boundary, so audio played at loop position p is stored at p (the
    // part of the first cycle before the press stays silent).
    auto anchor = pos;
    if (mode == LoopMode::Free && sceneLen[(size_t) s] > 0)
    {
        if (sceneRunning (s, true))
            anchor = sceneBoundaryAtOrBefore (s, pos);
        else
            sceneOrigin[(size_t) s] = pos;   // nothing of the scene is playing: it starts here
        activateScene (s);
    }

    c.state = ClipState::Recording;
    c.needsBuffers = false;
    c.anchor = anchor;
    c.phase = mode == LoopMode::Free ? (double) anchor : gridPhase (pos);
    c.wrapPending = false;
    c.wrapDeferred = false;
    c.wrapAdditive = false;
    c.wrapLen = 0;
    c.wrapSeam = 0;
    c.fromInstrument = liveInstrument (t) != nullptr;
    c.seamFold = 0;
    c.dubFadeOut = 0;
    c.dubFadeFrom = 0;
    c.tailFrom = c.tailEnd = 0;
    c.tailDecided = c.tailLayer = c.dubSmooth = false;
    c.length = 0;
    c.exactLen = 0.0;
    c.channels = std::min (stereo ? 2 : 1, c.audio->numChannels);
    c.recStart = pos + lat;
    c.recEnd = kForever;
    c.recLatency = lat;
    c.recSound = instrumentTake ? soundLatencyFor (t) : 0;
    // A take is final: it holds what was heard (the input chain's output on the board input, an
    // instrument through its own FX and pan) and plays back as recorded.
    c.audio->fxAutomation.count = 0;
    c.audio->printedFx = true;
    // An instrument take keeps its MIDI (MidiCaptureEvent): a fresh tag names it.
    c.audio->midiTag = instrumentTake ? newMidiTag() : 0;
    if (c.undo != nullptr)
    {
        c.undo->fxAutomation.count = 0;
        c.undo->printedFx = true;
    }
    beginTakeMidi (t, s, c);
    c.capturingFx = false;   // (the moves are in the audio)
    c.dubStart = c.dubEnd = 0;
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    c.canUndo = c.canRedo = false;
    c.undoPending = 0;
    c.undoAfterDub = false;
    c.pending = Pending::EndRecord;
    c.pendingAuto = true;
    c.stopAfterEnd = false;
    c.fireAt = anchor + std::max<int64_t> (1, c.audio->capacity - lat);
    ++c.gen;
    ++c.contentVersion;
}

void Engine::requestEndRecord (int t, int s, bool stopAfter) noexcept
{
    auto& c = slot (t, s);
    const auto elapsed = pos - c.anchor;

    if (pos <= c.recStart - c.recLatency)
    {
        // pressed again on the very first sample: cancel
        c.state = ClipState::Empty;
        c.pending = Pending::None;
        c.recEnd = pos;
        undoPressKind (t, s, c);
        return;
    }

    // (a bar or scene loop longer than the buffer: the take cannot be one, it ends as it is)
    const auto unit = takeUnitFor (c, s);
    if (mode == LoopMode::Free && unit > 0.0)
    {
        // Scene loop L: the clip is k * L long from its phase 0, k = the recorded span (start
        // press to close press) in loops, rounded half up, at least 1: under 1.5 L -> 1 loop,
        // 1.5 L to under 2.5 L -> 2 loops ... A close before the k * L end keeps recording to
        // it; a close past it ends the clip there now and the overshoot is folded into the
        // clip start (message thread, see foldOvershoot).
        const auto len = (int64_t) unit;
        const auto limitUnits = std::max<int64_t> (1, (c.audio->capacity - c.recLatency) / len);
        const auto pressedAt = c.recStart - c.recLatency;
        const auto span = std::max<int64_t> (0, pos - pressedAt);
        auto k = std::max<int64_t> (1, (2 * span + len) / (2 * len));
        k = std::min (k, limitUnits);
        const auto end = c.anchor + k * len;
        if (end > pos)
        {
            c.pending = Pending::EndRecord;
            c.pendingAuto = false;
            c.stopAfterEnd = stopAfter;
            c.fireAt = end;
            c.pendingLen = k * len;
            c.pendingExact = (double) (k * len);
            return;
        }
        if (pos > end && c.audio->capacity > k * len)
            c.seamFold = -1;   // closed late: the overshoot is wrapped into the start, which makes the seam
        endRecord (t, s, k * len, (double) (k * len));
        const auto over = std::min (pos - end, c.audio->capacity - c.length);
        if (over > 0)
        {
            // the latency tail still lands in [length, length + over); folded in once it has
            c.wrapLen = over;
            c.wrapSeam = std::clamp<int64_t> (pressedAt - c.anchor, 0, c.length);
            // An overshoot that reaches the take fades out under the take's fade-in there
            // (foldOvershoot). One that ends inside that fade is recorded on until it is
            // over, as a take closed on its end is (armSeamFold): the start never dips.
            const auto need = std::min ({ c.wrapSeam + declickSamples, c.length, c.audio->capacity - c.length });
            if (over >= c.wrapSeam && over < need)
            {
                c.recEnd += need - over;
                c.wrapLen = need;
            }
            // (Whether it is one is known once the overshoot has all arrived, the record latency
            // from now. A loop that wraps before that plays its start at once: its overshoot is
            // folded like an audio take's.)
            if (c.fromInstrument && liveInstrument (t) != nullptr && c.wrapLen < c.length && c.length - c.wrapLen > c.recLatency)
            {
                // An instrument rings on past the loop end: unless a new note was struck there,
                // the overshoot is the start of the take's tail (decided once it has all arrived)
                armTail (c, t, c.recEnd, c.recLatency, false);
                c.tailNotesFrom = c.anchor + c.length + c.recLatency - c.recSound;
                c.tailMax = std::max<int64_t> (0, std::min (c.tailMax, c.length - c.wrapLen - 1));
                c.wrapPending = true;
                c.wrapDeferred = true;
            }
            else
            {
                requestWrap (t, s);
            }
        }
        if (stopAfter)
            stopClip (c);
        return;
    }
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
    if (pos <= c.recStart - c.recLatency)
    {
        c.state = ClipState::Empty;
        c.pending = Pending::None;
        c.recEnd = pos;
        undoPressKind (t, s, c);
        return;
    }

    auto len = elapsed;
    auto exact = (double) elapsed;
    const auto unit = takeUnitFor (c, s);
    if (unit > 0.0)
    {
        // the take ends now: round down to whole units (never past what was recorded,
        // which would leave an unrecorded hole at the loop seam), at least one unit (a take
        // shorter than that ends on a fade inside it: armSeamFold)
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
    // an instrument's take closing on its own end records what still rings into the loop start
    // (an overshoot close arms it in requestEndRecord, a capacity cut has no tail)
    if (c.fromInstrument && liveInstrument (t) != nullptr && std::abs ((pos - c.anchor) - c.length) <= 1)
        armTail (c, t, c.recEnd, c.recLatency, false);
    else
        armSeamFold (c);   // an audio take, or one closed past its end: its end runs into its start without a jump

    if (mode == LoopMode::Free)
    {
        if (sceneLen[(size_t) s] == 0)
            setSceneFromClip (s, c);   // the scene's first loop sets its length and tempo
    }
    else if (masterLength == 0)
    {
        setMasterFromClip (c);
    }
}

void Engine::requestPlay (int t, int s) noexcept
{
    auto& c = slot (t, s);
    if (c.state != ClipState::Stopped || c.length <= 0)
        return;

    const auto earliest = ensureRunning (false);
    auto at = quantizedStart (earliest);
    if (mode == LoopMode::Free && activeScene != s && sceneLen[(size_t) activeScene] > 0
         && sceneRunning (activeScene, false) && ! sceneRunning (s, false))
    {
        // switching scenes: the playing scene finishes its loop first, or (SceneSwitch::
        // Immediate) the new scene takes over on the press
        if (sceneSwitch() == SceneSwitch::Immediate)
            at = earliest;
        else
        {
            const auto b = sceneBoundaryAtOrBefore (activeScene, earliest);
            at = b == earliest ? b : b + sceneLen[(size_t) activeScene];
        }
    }
    // A loop stopped a moment ago still records its end (the record latency and the fade), at
    // the phase it had: it starts again once that has arrived.
    for (const auto end : { c.recEnd, c.dubEnd, c.tailOpen() ? c.tailEnd : (int64_t) 0 })
        if (end != kForever)
            at = std::max (at, end);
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
    if (s != activeScene)
        takeScene (s);
    auto anchor = pos;
    auto phase = gridPhase (pos);
    if (mode == LoopMode::Free)
    {
        phase = (double) pos;
        if (sceneLen[(size_t) s] > 0)
        {
            if (sceneRunning (s, true))
                anchor = sceneBoundaryAtOrBefore (s, pos);   // join the scene in phase
            else
                sceneOrigin[(size_t) s] = pos;
            phase = (double) anchor;
            activateScene (s);
        }
    }
    auto& c = slot (t, s);
    c.state = ClipState::Playing;
    c.playbackGain.current = c.averageLevel();
    c.anchor = anchor;
    c.phase = phase;
    c.pending = Pending::None;
}

void Engine::startOverdub (Slot& c) noexcept
{
    if (c.length <= 0 || c.undoPending != 0 || c.undoAfterDub)
        return;   // an undo/redo is being installed: the buffers must stay as they are

    c.state = ClipState::Overdubbing;

    // (an instrument's layer whose last sample arrives now, its tail not yet begun: the same)
    const bool justEnded = c.dubEnd == pos && c.tailLayer && c.tailOpen() && ! c.tailDecided && c.tailFrom == pos;
    if ((c.dubEnd > pos || justEnded) && c.dubEnd != kForever)
    {
        // previous layer's latency tail still open: continue that layer (its tail never starts)
        if (c.tailLayer)
            endTail (c, pos, false);
        if (c.dubFadeOut > 0 && c.dubEnd - pos <= c.dubFadeOut)
        {
            // already fading out: it rises again from the gain it has reached
            c.dubFadeFrom = pos + 1 - (c.dubEnd - pos);
            c.dubSmooth = false;
        }
        c.dubFadeOut = 0;
        c.dubEnd = kForever;
        return;
    }

    const auto lat = recordLatencyFor (trackOfSlot (c));
    c.dubStart = pos + lat;
    c.dubEnd = kForever;
    c.dubLatency = lat;
    c.dubSound = soundLatencyFor (trackOfSlot (c));
    if (c.audio != nullptr && c.audio->midiTag != 0)
    {
        // a new layer: the MIDI of a layer undone before it is gone for good
        MidiCaptureEvent e;
        e.kind = MidiCaptureEvent::Kind::LayerBegin;
        e.tag = c.audio->midiTag;
        const auto t = trackOfSlot (c);
        e.track = (int16_t) t;
        e.scene = (int16_t) ((&c - &slots[0][0]) % kMaxScenes);
        e.layer = c.layerCount + 1;
        pushMidiCapture (e);
        c.midiStateSent = false;   // the layer starts with the controllers as they are then
        c.midiGaps = 0;
        for (auto& note : lastNotes[(size_t) t])
            if (note.tag == e.tag && note.layer >= e.layer)
                note = {};   // (it may still ring)
    }
    c.dubFadeFrom = c.dubStart;
    c.dubFadeOut = 0;
    // An instrument tail still recording runs on under the overdub's first samples, fading out as
    // the overdub fades in: the overdub goes on recording the same sound without a dip, and
    // undoing it leaves the tail with an end that is faded, not cut.
    c.dubSmooth = false;
    const bool crossfade = c.tailOpen() && c.tailDecided && c.tailEnd > pos && c.tailFrom <= c.dubStart;
    if (c.tailOpen())
    {
        if (crossfade)
        {
            if (const auto end = c.dubStart + declickSamples; end < c.tailEnd)
            {
                c.tailEnd = end;
                c.tailFadeOut = declickSamples;
            }
            if (! c.wrapDeferred)
                endTail (c, c.tailEnd, false);
        }
        else
        {
            if (! c.tailDecided)
                fadeEndWithoutTail (c);   // the take's end fades out as this overdub fades in
            endTail (c, pos, true);
        }
    }
    c.tailLayer = false;   // what the previous layer's tail still writes lies under the new layer
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    c.canUndo = false;
    c.canRedo = false;
}

void Engine::endOverdub (Slot& c) noexcept
{
    cancelTentativeDub (c);
    c.state = ClipState::Playing;
    if (c.dubEnd == kForever)
    {
        c.dubEnd = pos + c.dubLatency;
        // what the instrument still sounds goes on into the loop, as part of this layer
        // (not while the tail of what lies under it still fades out under its first samples:
        // that fade runs to its end, and this layer ends on a fade of its own)
        const auto t = trackOfSlot (c);
        const bool under = c.tailOpen() && c.tailEnd > pos;
        if (t >= 0 && liveInstrument (t) != nullptr && ! c.wrapDeferred && ! under)
            armTail (c, t, c.dubEnd, c.dubLatency, true);
        else
            fadeOutDub (c);   // an audio overdub: the layer ends on a fade, never on a cut
    }
    ++c.contentVersion;
}

void Engine::stopClip (Slot& c) noexcept
{
    if (c.state == ClipState::Overdubbing)
        endOverdub (c);
    if (c.state == ClipState::Playing)
        c.state = ClipState::Stopped;
    c.pending = Pending::None;
    if (c.tailOpen())
    {
        if (! c.tailDecided)
            fadeEndWithoutTail (c);   // stopped before its tail began: the end still fades
        endTail (c, pos, true);
    }
}

void Engine::takeScene (int s) noexcept
{
    stopClipsExcept (s);
    if (s != activeScene)
    {
        sceneOrigin[(size_t) s] = pos;
        if (mode == LoopMode::Free)
            origin = pos;
        activateScene (s);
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
            case ClipState::ArmedRecord:
                c.state = ClipState::Empty;
                c.pending = Pending::None;
                c.needsBuffers = false;
                undoPressKind (t, s, c);
                break;
            case ClipState::Stopped:     c.pending = Pending::None; break;
            case ClipState::Empty:       break;
        }
    }
}

void Engine::stopClipsExcept (int scene) noexcept
{
    // Close takes with their latency tails, keeping the transport and the destination intact.
    if (scene != activeScene)
        tentativeMutes.fill ({});
    for (int t = 0; t < kMaxTracks; ++t)
    {
        if (muteScene[(size_t) t] != scene)
            muteAt[(size_t) t] = -1;
        for (int s = 0; s < kMaxScenes; ++s)
        {
            if (s == scene)
                continue;
            auto& c = slot (t, s);
            switch (c.state)
            {
                case ClipState::Recording:   forceEndRecord (t, s); break;   // opens the rec latency tail
                case ClipState::Playing:
                case ClipState::Overdubbing: stopClip (c); break;           // opens the dub latency tail
                case ClipState::ArmedRecord:
                    c.state = ClipState::Empty;
                    c.needsBuffers = false;
                    undoPressKind (t, s, c);
                    break;
                case ClipState::Stopped:
                case ClipState::Empty:       break;
            }
            c.pending = Pending::None;
        }
    }
}

void Engine::stopAll() noexcept
{
    stopClipsExcept (-1);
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

void Engine::finishStop (bool keepWindows) noexcept
{
    stopping = false;
    stopAt = 0;
    running = false;
    pos = 0;
    countInEnd = 0;
    metronome.reset();
    if (! keepWindows)   // (ensureRunning: the takes' ends still arrive, on the new timeline)
        closeCaptureWindows();   // pos is back at 0: no window from the old timeline may reopen
}

void Engine::launchScene (int s, int onlyTrack) noexcept
{
    if (s < 0 || s >= numScenes || (onlyTrack >= 0 && ! slotsInUse().used (onlyTrack)))
        return;
    // The latest launch wins, including selecting an empty scene for the next recording.
    // The old scene keeps playing until the first destination clip actually starts.
    selScene = s;
    for (int t = 0; t < numTracks; ++t)
    {
        for (int other = 0; other < numScenes; ++other)
        {
            auto& c = slot (t, other);
            if (other != s && c.pending == Pending::Play)
            {
                c.pending = Pending::None;
                if (muteScene[(size_t) t] == other)
                    muteAt[(size_t) t] = -1;
            }
        }
        if (onlyTrack < 0 || t == onlyTrack)
            requestPlay (t, s);
    }
}

void Engine::undoLayer (int t, int s, bool redo) noexcept
{
    auto& c = slot (t, s);
    cancelTentativeDub (c);
    if (regionUndo (t, s, redo))
        return;   // the last change to this clip was a loop-region edit
    if ((redo ? ! c.canRedo : ! c.canUndo) || c.undo == nullptr || c.length <= 0 || c.undoPending != 0
         || c.wrapPending)
        return;

    if (! redo && c.dubEnd > pos)
    {
        // Its layer is still being written (the overdub itself, its latency tail, its fade-out):
        // the layer ends on its fade like any other, then it goes (fireDeferredUndo). A redo then
        // brings back a layer with an end, not one cut off at this press.
        if (c.state == ClipState::Overdubbing)
        {
            c.state = ClipState::Playing;
            c.dubEnd = pos + c.dubLatency;
            fadeOutDub (c);
        }
        if (c.dubEnd > pos)
        {
            c.undoAfterDub = true;
            return;
        }
    }

    if (c.tailOpen())
        endTail (c, pos, true);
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

void Engine::undoOrClear (int t, int s) noexcept
{
    if (t < 0 || t >= numTracks || s < 0 || s >= numScenes)
        return;

    // the press of this very hold may have started an overdub or muted the loop: take it back first
    restoreTentativeDub (t, s);
    restoreTentativeMute (t);

    auto& c = slot (t, s);
    switch (c.state)
    {
        case ClipState::Empty: return;
        case ClipState::ArmedRecord:
        case ClipState::Recording:
            clearSlot (t, s);   // the first layer is not finished: drop it
            return;
        case ClipState::Playing:
        case ClipState::Overdubbing:
        case ClipState::Stopped:
            break;
    }

    if (regionUndo (t, s, false))
        return;   // a loop-region edit is undone before anything is cleared
    // One level of undo: a second hold clears. So does the first on layers that cannot be taken apart
    // (an edit of the MIDI recorded the loop again, a loop with overdubs was opened).
    const bool changing = c.undoPending != 0 || c.wrapPending || capturing (c);
    if (c.layerCount <= 1 || (! c.canUndo && ! changing))
        clearSlot (t, s);
    else
        undoLayer (t, s, false);
}

void Engine::playStopAll() noexcept
{
    bool active = false;
    for (int t = 0; t < numTracks && ! active; ++t)
        for (int s = 0; s < numScenes && ! active; ++s)
        {
            const auto state = slots[(size_t) t][(size_t) s].state;
            active = state == ClipState::ArmedRecord || state == ClipState::Recording
                  || state == ClipState::Playing || state == ClipState::Overdubbing;
        }

    if (active && ! stopping)
        stopAll();
    else
        launchScene (selScene);
}

void Engine::beginTentativeDub (int t, int s, const Slot& before) noexcept
{
    auto& c = slot (t, s);
    auto& tentative = tentativeDubs[(size_t) t];
    if (tentative.saved.empty() || c.state != ClipState::Overdubbing || before.state != ClipState::Playing)
        return;

    tentative.slot = &c;
    tentative.until = clock + (int64_t) std::llround (kHoldSeconds * sampleRate) + maxBlock;
    tentative.count = 0;
    tentative.before = before;
}

void Engine::cancelTentativeDub (const Slot& c) noexcept
{
    for (auto& dub : tentativeDubs)
        if (dub.slot == &c) dub.slot = nullptr;
}

void Engine::finishTrackPress (int track) noexcept
{
    if (track < 0 || track >= kMaxTracks) return;
    tentativeDubs[(size_t) track].slot = nullptr;
    tentativeMutes[(size_t) track] = {};
}

bool Engine::restoreTentativeDub (int t, int s) noexcept
{
    auto& c = slot (t, s);
    auto& tentative = tentativeDubs[(size_t) t];
    const auto& before = tentative.before;
    const bool mine = tentative.slot == &c;
    tentative.slot = nullptr;
    if (! mine || c.state != ClipState::Overdubbing || c.undoPending != 0
         || c.audio != before.audio || c.undo != before.undo || c.length != before.length)
        return false;

    auto* a0 = c.audio->channel (0);
    auto* a1 = c.channels > 1 ? c.audio->channel (1) : nullptr;
    auto* u0 = c.undo != nullptr ? c.undo->channel (0) : nullptr;
    auto* u1 = c.undo != nullptr && c.channels > 1 ? c.undo->channel (1) : nullptr;
    for (size_t i = tentative.count; i > 0; --i)
    {
        const auto& write = tentative.saved[i - 1];
        a0[write.index] = write.audio0;
        if (a1 != nullptr) a1[write.index] = write.audio1;
        if (u0 != nullptr) u0[write.index] = write.undo0;
        if (u1 != nullptr) u1[write.index] = write.undo1;
    }

    c.state = ClipState::Playing;
    c.dubStart = before.dubStart;
    c.dubEnd = std::min (before.dubEnd, pos);
    c.dubLatency = before.dubLatency;
    c.dubSound = before.dubSound;
    c.layerStartIdx = before.layerStartIdx;
    c.layerWritten = before.layerWritten;
    c.layerCount = before.layerCount;
    c.undoLayerCount = before.undoLayerCount;
    c.canUndo = before.canUndo;
    c.canRedo = before.canRedo;
    // (the notes of a layer that can still be redone went when this overdub began: startOverdub)
    if (c.canRedo && c.audio->midiTag != 0)
        pushMidiGap (t, s, c.audio->midiTag, c.layerCount + 1, MidiGap::kOtherAudio);
    ++c.gen;
    ++c.contentVersion;
    return true;
}

void Engine::installUndo (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    if (c.undoPending == 0 || c.audio != cmd.expected || c.undo == nullptr)
    {
        retire (cmd.a);
        return;
    }

    const bool capturing = this->capturing (c);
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

void Engine::requestWrap (int t, int s) noexcept
{
    auto& c = slot (t, s);
    WrapRequest req;
    req.track = t;
    req.scene = s;
    req.audio = c.audio;
    req.undo = c.undo;
    req.length = c.length;
    req.over = c.wrapLen;
    req.seam = c.wrapSeam;
    req.channels = c.channels;
    req.additive = c.wrapAdditive;
    req.ends = c.wrapEnds;
    c.wrapPending = c.wrapLen > 0 && c.audio != nullptr && wrapRequests.push (req);
    if (! c.wrapPending)
        c.wrapLen = 0;   // queue full: the clip simply ends at its boundary
}

Engine::WrapFold Engine::pendingFold (const Slot& c) const noexcept
{
    // (an instrument's overshoot is not read before it is decided whether it is added as it is)
    if (! c.wrapPending || c.wrapDeferred || c.audio == nullptr || c.length <= 0 || c.wrapLen <= 0
         || c.length + c.wrapLen > c.audio->capacity)
        return {};
    return WrapFold::of (c.length, c.wrapLen, c.wrapSeam, declickSamples, wrapTailFade, c.wrapAdditive, c.wrapEnds);
}

void Engine::installWrap (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    if (! c.wrapPending || c.audio != cmd.expected || cmd.a == nullptr || cmd.a->capacity < c.length)
    {
        retire (cmd.a);
        retire (cmd.b);
        return;
    }

    const bool capturing = this->capturing (c);
    if (c.gen != cmd.gen || capturing || garbage.getFreeSpace() < 4)
    {
        // something was written after the copy was made: build it again
        retire (cmd.a);
        retire (cmd.b);
        requestWrap (cmd.track, cmd.scene);
        return;
    }

    // The loop played the overshoot from past its end with the fold's own gains (pendingFold):
    // the new buffer holds the same samples, so what plays goes on in it, with no crossfade.
    if (auto& trace = loopTraces[(size_t) cmd.track][(size_t) cmd.scene]; trace.audio == c.audio && trace.fold.end > 0)
    {
        trace.audio = cmd.a;
        trace.fold = {};
    }
    retire (c.audio);
    retire (c.undo);
    c.audio = cmd.a;
    c.undo = cmd.b;
    c.wrapPending = false;
    c.wrapAdditive = false;
    c.wrapLen = 0;
    ++c.gen;
    ++c.contentVersion;
}

//==============================================================================
// Instrument tails (kTailReleaseSeconds): what an instrument still sounds when a take or an
// overdub ends is recorded on, added at its loop index, until a new note, silence or a stop.

void Engine::armSeamFold (Slot& c) noexcept
{
    // The take's loop is closed (length set, recEnd = the end of its latency tail). The input
    // that arrives for the next seamFold samples past the loop end is added, fading out, at the
    // loop start, where the take itself fades in: the loop's end runs into its start.
    if (c.seamFold < 0)
        return;   // (the overshoot wrap owns this seam)
    const auto fold = (int) std::min<int64_t> (declickSamples, c.length / 2);
    if (c.audio == nullptr || fold <= 0 || c.recEnd == kForever)
        return;
    c.seamFold = fold;
    // (A take ended before its first unit is full ends inside the loop: it fades out there.)
    c.seamAt = std::clamp<int64_t> (c.recEnd - c.recLatency - c.anchor, 1, c.length);
    c.recEnd += fold;
    // a late close: the first of those samples are already in the buffer, past the loop end
    const auto arrived = std::min (pos - c.recLatency - c.anchor, c.audio->capacity) - c.length;
    for (int ch = 0; ch < std::min (c.channels, c.audio->numChannels); ++ch)
    {
        auto* a = c.audio->channel (ch);
        for (int64_t k = 0; k < std::min<int64_t> (fold, arrived); ++k)
        {
            const auto out = (float) (fold - k) / (float) (fold + 1);
            a[k] += a[c.length + k] * out;
            a[c.length + k] *= 1.0f - out;   // the rest of it is folded with the overshoot
        }
    }
}

void Engine::fadeOutDub (Slot& c) noexcept
{
    // the overdub window stays open a little longer, its input fading out (renderTrack)
    const auto fade = (int) std::min<int64_t> (declickSamples, c.length / 2);
    if (fade <= 0 || c.dubEnd == kForever)
        return;
    c.dubFadeOut = fade;
    c.dubEnd += fade;
}

void Engine::fadeEndWithoutTail (Slot& c) noexcept
{
    // An instrument's take or overdub whose tail is not recorded on (a new note, a stop, another
    // overdub): its end fades like an audio one's, over the samples that arrive next.
    if (! c.tailOpen() || c.tailDecided)
        return;
    if (c.tailLayer)
    {
        // (also while the take's overshoot still waits to be folded: the layer's end is its own)
        if (c.dubEnd == c.tailFrom && c.dubFadeOut == 0)
            fadeOutDub (c);
    }
    else if (! c.wrapDeferred && ! c.wrapPending && c.recEnd == c.tailFrom && c.seamFold == 0)
    {
        armSeamFold (c);
    }
}

void Engine::armTail (Slot& c, int t, int64_t from, int64_t tailLatency, bool layer) noexcept
{
    auto* instrument = liveInstrument (t);
    if (instrument == nullptr || c.audio == nullptr || c.length <= 1)
        return;
    c.tailFrom = from;
    c.tailEnd = kForever;
    c.tailLatency = tailLatency;
    c.tailLayer = layer;
    c.tailDecided = false;
    c.tailBarred = false;
    // (a note struck its own latency before the tail begins is the first one heard in it)
    c.tailNotesFrom = from - (layer ? c.dubSound : c.recSound);
    c.tailWritten = 0;
    c.tailQuiet = 0;
    c.tailFadeOut = 0;
    c.tailMax = std::min (c.length - 1, tailMaxSamples);
    // A delay is silent between two repeats and a plugin may be: they get the longer wait. Without
    // them a take is whole a moment after its last note.
    c.tailQuietMax = quietWait (t);
    tailSounds[(size_t) t] = tailSoundNow (t);
    c.tailInstrument = instrument;
    auto& ring = tailRings[(size_t) t];
    ring.owner = &c;
    ring.audio = c.audio;
    ring.head = ring.count = 0;
}

int64_t Engine::quietWait (int t) const noexcept
{
    const auto* stack = dynamic_cast<const MixerFxStack*> (trackChains[(size_t) t].active);
    const bool rings = tracks[(size_t) t].liveFx.load (std::memory_order_relaxed)
                       && (activeInserts (trackInserts[(size_t) t]) != nullptr || (stack != nullptr && stack->mayRing()));
    return rings ? boardQuietSamples : tailQuietSamples;
}

Engine::TailSound Engine::tailSoundNow (int t) const noexcept
{
    constexpr auto rl = std::memory_order_relaxed;
    TailSound now;
    const auto& tp = tracks[(size_t) t];
    now.on = tp.instrumentOn.load (rl);
    now.pan = tp.playPan.load (rl);
    now.liveFx = tp.liveFx.load (rl);
    if (const auto* instrument = liveInstrument (t))
    {
        now.preset = instrument->getPresetIndex();
        for (int i = 0; i < kInstrumentMacros; ++i)
            now.macros[(size_t) i] = instrument->getMacro (i);
    }
    if (! now.liveFx)
        return now;   // (what the FX are set to is not heard)
    if (const auto* stack = dynamic_cast<const MixerFxStack*> (trackChains[(size_t) t].current.load (std::memory_order_acquire)))
        now.fx = stack->snapshot();
    if (const auto* plugins = static_cast<const FxInserts*> (cell (t, soundScene[(size_t) t]).inserts.current.load (std::memory_order_acquire)))
    {
        now.inserts = plugins;
        for (size_t i = 0; i < now.plugins.size(); ++i)
            now.plugins[i] = plugins->slotState ((int) i);
    }
    return now;
}

void Engine::decideTail (Slot& c, int t, int s, const Instrument* instrument) noexcept
{
    // Every note-on up to the end of this chunk has been dispatched: a note struck at or after
    // tailNotesFrom is not part of the take, so its sound must not be folded into the loop.
    const bool newNote = instrument == nullptr || instrument != c.tailInstrument
                         || lastNoteOnPos[(size_t) t] >= c.tailNotesFrom;
    const bool keep = c.tailOpen() && ! c.tailDecided && ! newNote && ! c.tailBarred && running && ! stopping
                      && (c.state == ClipState::Playing || c.state == ClipState::Overdubbing)
                      && ! (c.state == ClipState::Overdubbing && c.dubStart <= c.tailFrom);
    if (c.wrapDeferred)
    {
        c.wrapDeferred = false;
        c.wrapAdditive = ! newNote;
        c.wrapEnds = ! keep;   // (no tail goes on from it: the fold fades its end)
        requestWrap (t, s);
    }
    if (keep)
    {
        c.tailDecided = true;
        c.tailNotes = instrument->noteOnCount();
        return;
    }
    // no tail: an overshoot that is added as it is still fades out at its end, and a take or an
    // overdub that closed on its own end fades out over the loop seam
    fadeEndWithoutTail (c);
    if (c.tailOpen())
        c.tailEnd = c.tailFrom;
    endTail (c, c.tailFrom, false);
}

void Engine::endTail (Slot& c, int64_t at, bool fade) noexcept
{
    const auto t = trackOfSlot (c);
    // (a tail already fading out to a set end, with no record left of what it wrote to fade it
    // back by, under an overdub that began over it: it runs to that end, a stop does not cut it)
    const bool fadesOut = fade && c.tailFadeOut > 0 && c.tailEnd != kForever
                          && ! (t >= 0 && tailRings[(size_t) t].owner == &c);
    if (c.tailOpen() && ! fadesOut)
        c.tailEnd = std::clamp (at, c.tailFrom, c.tailEnd);
    if (t < 0)
        return;
    auto& ring = tailRings[(size_t) t];
    if (ring.owner != &c || c.wrapDeferred)
        return;   // nothing written, or an overshoot that is still to be decided keeps its record
    const auto size = (int) ring.index.size();
    if (fade && ring.count > 0 && size > 0 && c.audio != nullptr && c.audio == ring.audio)
    {
        // Fade the end of what was added (newest first): the loop then runs on from its own
        // audio exactly where the tail stopped. Only audio behind the playhead changes.
        float* a0 = c.audio->channel (0);
        float* a1 = c.channels > 1 && c.audio->numChannels > 1 ? c.audio->channel (1) : nullptr;
        for (int j = 0; j < ring.count; ++j)
        {
            const auto k = (ring.head - 1 - j + 2 * size) % size;
            const auto index = ring.index[(size_t) k];
            if (index < 0 || index >= c.audio->capacity)
                continue;
            const auto x = (float) j / (float) ring.count;
            const auto keep = x * x * (3.0f - 2.0f * x);
            a0[index] -= ring.left[(size_t) k] * (1.0f - keep);
            if (a1 != nullptr)
                a1[index] -= ring.right[(size_t) k] * (1.0f - keep);
        }
        ++c.gen;
    }
    ring.owner = nullptr;
    ring.head = ring.count = 0;
}

void Engine::pushTail (int t, const Slot& c, int64_t index, float l, float r) noexcept
{
    auto& ring = tailRings[(size_t) t];
    const auto size = (int) ring.index.size();
    if (ring.owner != &c || ring.audio != c.audio || size == 0)
        return;
    ring.index[(size_t) ring.head] = index;
    ring.left[(size_t) ring.head] = l;
    ring.right[(size_t) ring.head] = r;
    ring.head = (ring.head + 1) % size;
    ring.count = std::min (ring.count + 1, size);
}

bool Engine::trackFading (int t) const noexcept
{
    const auto index = (size_t) t;
    for (const auto* fading : fadingInstrument[index])
        if (fading != nullptr)
            return true;
    for (const auto& tail : loopTails[index])
        if (tail.left > 0)
            return true;
    for (const auto& trace : loopTraces[index])
        if (trace.audio != nullptr)
            return true;
    if (holdsFx (index))
        return true;   // its FX fading out
    // a removed instrument track's live sound rides its monitor fade down
    return liveInstrument (t) != nullptr && (monLSm[index].current > 0.0f || monRSm[index].current > 0.0f);
}

void Engine::clearSlot (int t, int s) noexcept
{
    cancelTentativeDub (slot (t, s));
    if (tailRings[(size_t) t].owner == &slot (t, s))
        tailRings[(size_t) t].owner = nullptr;   // the tail goes with the clip
    if (const auto state = slot (t, s).state; state == ClipState::Recording || state == ClipState::ArmedRecord)
        undoPressKind (t, s, slot (t, s));   // the take that changed the track's kind here is dropped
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

    if (! sceneHasClips (s))
    {
        sceneLen[(size_t) s] = 0;   // an empty scene is free again: its next loop sets L
        sceneTempo[(size_t) s] = 0.0;
        sceneMaster[(size_t) s] = -1;
        if (s == activeScene && mode == LoopMode::Free)
            masterLength = 0;
    }
    if (! anyClips())
        masterLength = 0;
}

void Engine::halve (Slot& c) noexcept
{
    c.halveWanted = false;
    if ((c.state != ClipState::Playing && c.state != ClipState::Stopped) || c.length < 2 || c.audio == nullptr)
        return;
    if (c.undoPending != 0 || c.wrapPending || capturing (c))
    {
        // the take's or an overdub's end still arrives (or a fold, an undo is being installed):
        // the loop is halved once it is whole (firePending)
        c.halveWanted = true;
        return;
    }
    if (c.tailOpen())
        endTail (c, pos, true);
    const auto old = c.length;
    c.exactLen = c.exactLen / 2.0;
    c.length = std::clamp<int64_t> ((int64_t) std::llround (c.exactLen), 1, c.length);
    if (std::abs (c.exactLen - (double) c.length) >= 1.0)
        c.exactLen = (double) c.length;

    // The new end runs into the start without a jump: the loop's first samples fade over from
    // what came after the new end, or (where the loop plays or fades out through its start
    // right now) its last samples fade over to what came before the old start. Bounded: 5 ms.
    const auto fold = std::min ({ (int64_t) declickSamples, c.length / 2, old - c.length });
    const auto t = trackOfSlot (c);
    if (fold > 0 && t >= 0)
    {
        const auto s = (int) (&c - &slots[(size_t) t][0]);
        auto& trace = loopTraces[(size_t) t][(size_t) s];
        bool atEnd = false;
        if (trace.audio == c.audio && trace.length == old)
        {
            // (a loop that plays in the half that goes fades over to where it plays now: renderTrack)
            atEnd = trace.next < fold || trace.next + declickSamples > old;
            if (trace.next < c.length)
                trace.length = c.length;
        }
        for (const auto& tail : loopTails[(size_t) t])
            if (tail.left > 0 && tail.audio == c.audio)
                atEnd = atEnd || tail.index < fold || tail.index + tail.left > tail.length;
        for (int ch = 0; ch < c.audio->numChannels; ++ch)
        {
            auto* a = c.audio->channel (ch);
            for (int64_t k = 0; k < fold; ++k)
            {
                const auto g = (float) (k + 1) / (float) (fold + 1);
                if (atEnd)
                {
                    auto& v = a[c.length - fold + k];
                    v += (a[old - fold + k] - v) * g;
                }
                else
                {
                    a[k] = a[c.length + k] + (a[k] - a[c.length + k]) * g;
                }
            }
        }
    }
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
                            || this->capturing (c);
    if (capturing)
    {
        retire (cmd.a);
        retire (cmd.b);
        return;
    }

    retire (c.audio);
    retire (c.undo);
    if (tailRings[(size_t) cmd.track].owner == &c)
        tailRings[(size_t) cmd.track].owner = nullptr;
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

    if (mode == LoopMode::Free)
    {
        if (sceneLen[(size_t) cmd.scene] == 0)
        {
            sceneLen[(size_t) cmd.scene] = c.length;   // a loaded project posts SetSceneLoop after this
            sceneTempo[(size_t) cmd.scene] = 0.0;
            sceneMaster[(size_t) cmd.scene] = cmd.track;   // ... and SetSceneMaster
            if (cmd.scene == activeScene)
                activateScene (cmd.scene);
        }
    }
    else if (masterLength == 0)
    {
        setMasterFromClip (c);
    }
}

void Engine::swapBuffers (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    const bool capturing = this->capturing (c);
    const bool ok = c.audio == cmd.expected && c.gen == cmd.gen
                     && (c.state == ClipState::Playing || c.state == ClipState::Stopped)
                     && ! capturing && c.undoPending == 0 && ! c.wrapPending && garbage.getFreeSpace() >= 2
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

void Engine::clearMoved (const Command& cmd) noexcept
{
    const auto dt = cmd.i64;
    const auto ds = cmd.layerCount;
    if (dt < 0 || dt >= kMaxTracks || ds < 0 || ds >= kMaxScenes || (dt == cmd.track && ds == cmd.scene))
        return;
    const auto& to = slot ((int) dt, ds);
    const auto& c = slot (cmd.track, cmd.scene);
    const bool copied = cmd.installed != nullptr && to.audio == cmd.installed;
    const bool asCopied = c.audio == cmd.expected && (uint64_t) c.contentVersion == cmd.gen
                           && (c.state == ClipState::Playing || c.state == ClipState::Stopped)
                           && ! capturing (c) && c.undoPending == 0 && ! c.wrapPending;
    if (copied && asCopied)
        clearSlot (cmd.track, cmd.scene);
}

void Engine::fadeSwap (const Command& cmd) noexcept
{
    auto& c = slot (cmd.track, cmd.scene);
    const bool capturing = this->capturing (c);
    const bool same = cmd.flag;   // the same audio on two channels (serviceMonoClips): not a new version of the loop
    // (an edit of its MIDI replaces every layer of the loop: MidiTakes keeps what was there, and
    // asks first when the notes do not hold all of it)
    const bool edit = cmd.a != nullptr && cmd.a->midiTag != 0;
    const bool ok = c.audio == cmd.expected && c.gen == cmd.gen && c.length == cmd.i64
                     && (same ? ! c.canUndo && ! c.canRedo && c.regionFadeLeft == 0 : c.layerWritten == 0 || edit)
                     && (c.state == ClipState::Playing || c.state == ClipState::Stopped)
                     && ! capturing && c.undoPending == 0 && ! c.wrapPending && garbage.getFreeSpace() >= 4
                     && cmd.a != nullptr && cmd.b != nullptr && cmd.a->capacity >= cmd.i64 && cmd.b->capacity >= cmd.i64
                     && cmd.a->numChannels >= cmd.channels && cmd.b->numChannels >= cmd.channels;
    bool regionUndoes = false;   // (its undo puts back the clip it edited)
    for (int i = 0; same && region.active && i < region.count; ++i)
        regionUndoes = regionUndoes || region.entries[(size_t) i].current == c.audio;
    if (! ok || regionUndoes)
    {
        retire (cmd.a);
        retire (cmd.b);
        return;
    }

    // the old audio stays readable for the 10 ms crossfade (the loop-region fade), then goes
    cancelTentativeDub (c);
    startRegionFade (c);
    retireAfterRegionFade (c.audio);
    retireAfterRegionFade (c.undo);
    c.audio = cmd.a;
    c.undo = cmd.b;
    c.channels = cmd.channels;
    c.canUndo = c.canRedo = false;
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    ++c.gen;
    if (! same)
        ++c.contentVersion;
}

void Engine::resetAll() noexcept
{
    trackButtons.fill ({});
    stopAll();
    if (stopping)
        finishStop();
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            slot (t, s).kindChanged = false;   // (the project goes with the take: nothing to give back)
            clearSlot (t, s);
        }
    masterLength = 0;
    origin = 0;
    selTrack = selScene = 0;
    sceneLen.fill (0);
    sceneOrigin.fill (0);
    sceneTempo.fill (0.0);
    sceneMaster.fill (-1);
    activeScene = 0;
    soundScene.fill (0);
    for (auto& waits : soundWaits)
        waits.store (false);   // (scene 0's settings are in place: the message thread wrote them)
    for (auto& row : sceneMutes)   // a new or loaded project: its own mutes (Project.cpp posts a loaded one's)
        for (auto& m : row)
            m.store (false, std::memory_order_relaxed);
    discardRegion();
    printWhenDry = kNoScenes;
    keysWait.fill (false);
    for (size_t t = 0; t < tracks.size(); ++t)
    {
        monitorFrom[t].store (kNoTrack, std::memory_order_relaxed);
        monitorLoan[t].store (kNoTrack, std::memory_order_relaxed);
    }
    transportStatus.activeScene.store (0, std::memory_order_release);
    if (resetsApplied.load (std::memory_order_relaxed) != resetsPosted.load (std::memory_order_acquire))
        resetsApplied.fetch_add (1, std::memory_order_release);
    for (int t = 0; t < kMaxTracks; ++t)
        takeSceneProcessors (t, true);   // scene 0's
}

void Engine::markTrackPrinted (int t, int s) noexcept
{
    if (! isCell (t, s))
        return;
    auto& c = slot (t, s);
    if (c.audio != nullptr) c.audio->printedFx = true;
    if (c.undo != nullptr)  c.undo->printedFx = true;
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
MixerFxStack* Engine::boardStack() const noexcept
{
    return dynamic_cast<MixerFxStack*> (inputChain.active);
}

void Engine::stepBoardBank (int step) noexcept
{
    const auto banks = std::max (1, boardBankCount.load (std::memory_order_relaxed));
    boardBank = ((boardBank + step) % banks + banks) % banks;
}

void Engine::useSlot (int t) noexcept
{
    onBoardInput (t, t + 1);
    const auto next = slotsInUse().with (t);
    // silent until the message thread turns its MON on (AddTrack), as are the gaps it opens
    for (int u = 0; u < next.count; ++u)
        if (u == t || ! next.used (u))
            tracks[(size_t) u].monitor.store (false, std::memory_order_relaxed);
    numTracks = next.count;
    unusedTracks = next.unused;
}

void Engine::setTrackSlots (TrackSlots next, int scenes) noexcept
{
    for (int t = 0; t < next.count; ++t)
        if (! next.used (t))
            tracks[(size_t) t].monitor.store (false);   // a gap holds no MON
    Command c;
    c.type = Command::Type::SetGridSize;
    c.track = next.count;
    c.scene = scenes;
    c.i64 = next.unused;
    post (c);
}

void Engine::onBoardInput (int first, int end) noexcept
{
    // A track the board adds records the input chain, whatever input it was left on while unused
    // (the remembered input, an opened project's other socket): adding a track never changes the sound.
    const auto board = boardInput();
    for (int t = std::max (0, first); t < std::min (end, kMaxTracks); ++t)
    {
        tracks[(size_t) t].inputChannel.store (board.channel, std::memory_order_relaxed);
        tracks[(size_t) t].stereoInput.store (board.stereo, std::memory_order_relaxed);
        // a fresh start: its first render takes the board input at once, never fading out an
        // input it read before it was removed (an empty switch records from that render on)
        trackSource[(size_t) t].kind = InputSource::Kind::None;
        printWhenDry[(size_t) t] = -1;   // (a MarkPrinted for the loops it had before is void)
        keysWait[(size_t) t] = false;
    }
    syncSceneMutes();
    initSceneMutes (first, end, 0, kMaxScenes);   // every scene: the new track's mute as it is now
}

void Engine::cycleTrack (int t) noexcept
{
    const bool added = t >= 0 && t < kMaxTracks && ! slotsInUse().used (t);
    if (added)
        useSlot (t);   // B with no track 2: it appears (before its take starts below: it records the input chain)
    if (t >= 0 && t < numTracks)
    {
        selTrack = t;   // the highlight follows the feet
        if (added)
        {
            // the same new track as addTrack(): the message thread turns its MON on (instance 1:
            // it starts recording at once). No sound moves: it records the input chain like
            // every track on the board input.
            UiRequest request;
            request.action = Action::AddTrack;
            request.track = t;
            request.scene = selScene;
            request.bank = boardBank;
            request.instance = 1;
            request.done = true;
            // a keyboard's track button: the track takes the keys' instrument (silent until it is
            // there; the take starts at the press all the same)
            request.keysTrack = keysSource;
            request.keys = pressSource == PressSource::Keyboard;
            if (uiRequests.push (request))
                keysWait[(size_t) t] = request.keys;
        }
        cycle (t, selScene);
    }
}

static_assert (KeyboardHub::kHoldMs == (uint32_t) (Engine::kHoldSeconds * 1000.0), "keyboard buttons hold as long as the FBV's");
static_assert (kMinRecordHoldSeconds >= Engine::kHoldSeconds, "a press that starts a recording never holds shorter than the others");
static_assert (kDefaultRecordHoldSeconds >= kMinRecordHoldSeconds && kDefaultRecordHoldSeconds <= kMaxRecordHoldSeconds, "the default record hold is in range");

void Engine::addTrack (int added, bool keys) noexcept
{
    // a new empty track, selected: it is on the board input, so it records the input chain, and
    // the message thread turns its MON on. Nothing else changes: no sound is copied, the input
    // chain plays on, nothing records and the transport is untouched. Every "Add audio track" comes
    // here: FUNCTION 1, a mapped control and the Loops pane's button.
    UiRequest request;
    request.action = Action::AddTrack;
    request.scene = selScene;
    request.bank = boardBank;
    if (added >= 0)
    {
        useSlot (added);
        selTrack = added;
        request.done = true;
        // added from a keyboard (NextTrackOrNew): the keys' instrument, or the default sound when
        // the keys play none, as a keyboard's track button
        request.keysTrack = keys ? keysSource : -1;
        request.keys = keys;
        keysWait[(size_t) selTrack] = keys;
    }
    request.track = selTrack;
    uiRequests.push (request);
}

void Engine::pageSwitches (int step) noexcept
{
    auto value = boardSwitches();
    const auto tracks = boardTracks();
    const auto page = switchPage (value, tracks, numScenes);
    auto next = value;
    (value.scenes ? next.scenePage : next.trackPage) = page + step;
    (value.scenes ? next.scenePage : next.trackPage) = switchPage (next, tracks, numScenes);
    setBoardSwitches (next);
}

bool Engine::togglePluginSwitch (int bankSlot, Action source) noexcept
{
    // The input chain's plugin slot assigned to this effects-bank switch flips its bypass.
    // Nothing to build: the message thread only reports.
    auto* live = boardInserts();
    if (live == nullptr)
        return false;
    const auto slot = live->toggleBoardSwitch (boardBank, bankSlot);
    if (slot < 0)
        return false;
    UiRequest request;
    request.action = source;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = kPluginEffect;
    request.instance = slot;
    request.done = true;
    request.bypassed = live->boardSwitchState (boardBank, bankSlot) == 0;
    uiRequests.push (request);
    return true;
}

bool Engine::togglePluginSlot (int pluginSlot, Action source) noexcept
{
    // the input chain's user plugin in strip slot `pluginSlot` flips its bypass; the message
    // thread only reports
    auto* live = boardInserts();
    if (live == nullptr || live->toggleSlot (pluginSlot) < 0)
        return false;
    UiRequest request;
    request.action = source;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = kPluginEffect;
    request.instance = pluginSlot;
    request.done = true;
    request.bypassed = live->slotState (pluginSlot) == 0;
    uiRequests.push (request);
    return true;
}

void Engine::requestPresetSwitch (int pageSlot) noexcept
{
    // building a stack allocates: the message thread recalls the preset on the input chain
    UiRequest request;
    request.action = Action::StompSwitch;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = kPresetSwitchEffect;
    request.instance = pageSlot;
    uiRequests.push (request);
}

void Engine::toggleStomp (BoardMode boardMode, BoardSlot boardSlot) noexcept
{
    const auto code = stompAssignment (boardMode, boardSlot);
    if (BoardStomps::isScene (code))
    {
        launchScene (BoardStomps::sceneIndex (code));
        return;
    }
    if (BoardStomps::isPedal (code))
    {
        aimPedal (BoardStomps::pedalAim (code));   // GAIN / WHAMMY / DLY TIME / WAH
        return;
    }
    if (BoardStomps::isPlugin (code))
    {
        if (! togglePluginSlot (code - BoardStomps::kPluginBase, Action::StompSwitch))
        {
            UiRequest request;   // no such plugin on the input chain: the message thread says so
            request.action = Action::StompSwitch;
            request.track = selTrack;
            request.scene = selScene;
            request.effect = kPluginEffect;
            request.instance = code - BoardStomps::kPluginBase;
            request.done = false;
            uiRequests.push (request);
        }
        return;
    }
    if (BoardStomps::isPreset (code))
    {
        requestPresetSwitch (BoardStomps::presetSlot (code));
        return;
    }
    if (! BoardStomps::isChain (code))
        return;
    const auto type = BoardStomps::chainType (code);
    // the wah on a switch is the latched wah: the pedal drives it without the toe switch
    toggleBankEffect (type, type == FxType::Wah ? kWahLatch : BoardStomps::chainInstance (code), Action::StompSwitch);
}

void Engine::toggleBankEffect (FxType type, int instance, Action source) noexcept
{
    // The input chain carries every slot: the switch flips the slot's bypass at once (settings
    // kept). Only with no chain installed yet does it fall back to the message thread.
    UiRequest request;
    request.action = source;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = (int) type;
    request.instance = instance;
    if (type == FxType::Wah && instance == kWahLatch)
    {
        wahLatch = ! wahLatch;
        if (wahLatch)
            engageWah (true);
        else if (! fbvPerformance.pedalWah())
            engageWah (false);
        request.done = true;   // engageWah asks the message thread only if there is no live stack
        request.bypassed = ! wahLatch;
        uiRequests.push (request);
        return;
    }
    auto* stack = boardStack();
    request.done = stack != nullptr && stack->toggleEffect (type, instance);
    if (request.done && type == FxType::Whammy && stack->effectState (FxType::Whammy) == 1)
        stack->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, fbvPerformance.pedalPosition());
    request.value = type == FxType::Whammy ? fbvPerformance.pedalPosition() : -1.0f;
    uiRequests.push (request);
}

void Engine::tapDelay() noexcept
{
    // TAP: two taps set the input chain's delay time. Never turns the delay on or off (with no
    // chain installed yet, the message thread stores the time in the project's copy).
    const auto previous = lastDelayTapClock;
    lastDelayTapClock = clock;
    if (previous < 0)
        return;
    const auto interval = clock - previous;
    if (interval <= 0 || interval > (int64_t) (2.0 * sampleRate))
        return;
    const auto& spec = fxTypeInfo (FxType::Delay).parameters[DelayParam::Time];
    const auto ms = std::clamp ((float) ((double) interval * 1000.0 / sampleRate), spec.minimum, spec.maximum);
    auto* stack = boardStack();
    if (stack != nullptr && stack->setEffectParameter (FxType::Delay, DelayParam::Time, ms))
        return;
    UiRequest request;
    request.action = Action::TapDelay;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = (int) FxType::Delay;
    request.bypassed = true;
    request.value = ms;
    uiRequests.push (request);
}

void Engine::setPedalWah (bool wah) noexcept
{
    pedalModeClock = clock;
    if (fbvPerformance.pedalWah() == wah)
        return;
    fbvPerformance.setPedalWah (wah);
    syncPedalEffects();
}

void Engine::aimPedal (PedalAim target) noexcept
{
    const auto next = target == fbvPerformance.pedalAim() ? PedalAim::Wah : target;
    fbvPerformance.setPedalAim (next);
    if (next != PedalAim::Wah)
        wahLatch = false;
    syncPedalEffects();
}

void Engine::syncPedalEffects() noexcept
{
    const auto next = fbvPerformance.pedalAim();
    const bool active = fbvPerformance.pedalWah();
    const bool bend = active && next == PedalAim::Whammy;
    engageWah (active && next == PedalAim::Wah);
    auto* stack = boardStack();
    UiRequest request;
    request.action = aimAction (next);
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = kPedalAimEffect;
    request.instance = (int) next;
    request.done = true;
    request.value = fbvPerformance.pedalPosition();
    request.bypassed = ! bend;
    if (stack != nullptr && stack->setEffectBypassed (FxType::Whammy, ! bend))
    {
        if (bend)
            stack->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, request.value);
    }
    else if (bend)
        request.done = false;
    uiRequests.push (request);
}

void Engine::engageWah (bool on) noexcept
{
    if (! on && wahLatch)
        return;   // the latched wah stays on until its switch releases it
    auto* stack = boardStack();
    if (! on)
    {
        if (wahEngaged && stack != nullptr)
            stack->setEffectBypassed (FxType::Wah, true);
        wahEngaged = false;
        return;
    }

    wahEngaged = true;
    if (stack != nullptr && stack->setEffectBypassed (FxType::Wah, false))
    {
        stack->setWahPosition (fbvPerformance.pedalPosition());
        return;
    }
    UiRequest request;   // no chain installed yet: the message thread switches the chain's wah on
    request.action = Action::TogglePedalMode;
    request.track = selTrack;
    request.scene = selScene;
    request.bank = boardBank;
    request.effect = (int) FxType::Wah;
    request.value = fbvPerformance.pedalPosition();
    uiRequests.push (request);
}

void Engine::doAction (Action a) noexcept
{
    switch (a)
    {
        case Action::Cycle:           cycle (selTrack, selScene); break;
        case Action::StopTrack:       stopTrack (selTrack); break;
        case Action::StopAll:         stopAll(); break;
        case Action::Undo:            undoLayer (selTrack, selScene, false); break;
        case Action::Redo:            undoLayer (selTrack, selScene, true); break;
        case Action::PrevTrack:       selTrack = std::max (slotsInUse().previous (selTrack), slotsInUse().nearest (0)); break;
        case Action::NextTrack:       if (const auto next = slotsInUse().next (selTrack); next >= 0) selTrack = next; break;
        case Action::PrevScene:       selScene = std::max (0, selScene - 1); break;
        case Action::NextTrackOrNew:
            if (const auto next = slotsInUse().next (selTrack); next >= 0)
                selTrack = next;
            else if (numTracks < kMaxTracks && trackHasClips (selTrack))
                // at most one: the new last track is empty, so the next press wraps
                addTrack (slotsInUse().free (pressSource == PressSource::Keyboard ? std::max (numTracks, kFirstInstrumentSlot) : numTracks),
                          pressSource == PressSource::Keyboard);
            else
                selTrack = slotsInUse().nearest (0);
            break;
        case Action::NextScene:       selScene = std::min (numScenes - 1, selScene + 1); break;
        case Action::LaunchScene:     launchScene (selScene); break;
        case Action::ToggleMetronome:
            if (appMode() == AppMode::Song)
                setSongClickOn (! songClickOn());
            else if (! running || stopping)
            {
                setClickOn (true);
                ensureRunning (false);
            }
            else
            {
                setClickOn (! clickOn());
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
            cycleTrack ((int) a - (int) Action::CycleTrack1);
            break;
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
            fbvPerformance.setToeActive (BoardMode::Pedalboard, ! fbvPerformance.toeActive (BoardMode::Pedalboard));
            break;
        case Action::RecallPreset1:
        case Action::RecallPreset2:
        case Action::RecallPreset3:
        case Action::RecallPreset4:
        {
            const auto bankSlot = (int) a - (int) Action::RecallPreset1;
            if (isEffectsBank (boardBank))
            {
                if (togglePluginSwitch (bankSlot, a))   // a plugin slot assigned to this switch
                    break;
                const auto effect = bankEffect (boardBank, bankSlot);
                toggleBankEffect (effect.type, effect.instance, a);
                break;
            }
            // Building a stack allocates: the message thread installs the preset on the input
            // chain. The loops keep playing untouched: they carry their own sound.
            UiRequest request;
            request.action = a;
            request.track = selTrack;
            request.scene = selScene;
            request.bank = boardBank;
            uiRequests.push (request);
            break;
        }
        case Action::PrevPresetBank:
        case Action::NextPresetBank:
        {
            stepBoardBank (a == Action::NextPresetBank ? 1 : -1);
            UiRequest request;
            request.action = a;
            request.track = selTrack;
            request.scene = selScene;
            request.bank = boardBank;
            uiRequests.push (request);
            break;
        }
        case Action::DuplicateTrack:
            uiRequests.push ({ a, selTrack, selScene });
            break;
        case Action::TapDelay: tapDelay(); break;
        case Action::ToggleDrive:
        case Action::ToggleChorus:
        case Action::ToggleDelay:
        case Action::ToggleReverb:
        {
            constexpr std::array types { FxType::Drive, FxType::Chorus, FxType::Delay, FxType::Reverb };
            toggleBankEffect (types[(size_t) ((int) a - (int) Action::ToggleDrive)], 0, a);
            break;
        }
        case Action::UndoTrack1:
        case Action::UndoTrack2:
        case Action::UndoTrack3:
        case Action::UndoTrack4:
            undoOrClear ((int) a - (int) Action::UndoTrack1, selScene);
            break;
        case Action::PlayStopAll: playStopAll(); break;
        case Action::TogglePedalMode:
            // The toe switch (CC33) is only a hint: the CC the pedal then sends (34 = wah,
            // 35 = volume) decides. If a pedal CC just switched the mode, this press caused it.
            if (pedalModeClock >= 0 && clock - pedalModeClock < (int64_t) std::llround (kToeHintSeconds * sampleRate))
                break;
            setPedalWah (! fbvPerformance.pedalWah());
            break;
        case Action::AddTrack: addTrack (slotsInUse().free()); break;
        case Action::ToggleSwitchMode:
        {
            auto value = boardSwitches();
            value.scenes = ! value.scenes;
            setBoardSwitches (value);
            break;
        }
        case Action::PageSwitchesUp:   pageSwitches (1); break;
        case Action::PageSwitchesDown: pageSwitches (-1); break;
        case Action::StompSwitch: break;   // needs the board switch it came from (handleMidi)
        case Action::PagePreset1:
        case Action::PagePreset2:
        case Action::PagePreset3:
        case Action::PagePreset4:
            requestPresetSwitch (pagePresetIndex (a));
            break;
        case Action::UndoLive: undoOrClear (selTrack, selScene); break;
        case Action::AimPedalWah:
        case Action::AimPedalWhammy:
        case Action::AimPedalGain:
        case Action::AimPedalDelayTime:
            aimPedal (aimOf (a));
            break;
        case Action::NextPreset:
        case Action::PrevPreset:
        {
            // building a stack allocates: the message thread steps the input chain's preset
            UiRequest request;
            request.action = a;
            request.track = selTrack;
            request.scene = selScene;
            request.bank = boardBank;
            uiRequests.push (request);
            break;
        }
        case Action::TogglePressMode:
            setPressMode (pressMode() == PressMode::Mute ? PressMode::Overdub : PressMode::Mute);
            break;
        case Action::NextInstrument:
        case Action::PrevInstrument:
        {
            // a new instrument is built on the message thread: it steps the keys' track (the
            // keyboard's focus track, else the selected one) and swaps the instrument in
            const auto focus = keyboard.getFocusTrack();
            uiRequests.push ({ a, focus >= 0 ? focus : selTrack, selScene });
            break;
        }
        case Action::FcbTrack1:
        case Action::FcbTrack2:
        case Action::FcbTrack3:
        case Action::FcbTrack4:
        {
            // the FCB1010's switch is an FBV A-D press in TRACKS, on its own page of four
            const auto track = Fcb1010Profile::kPageSize * fcbPages().trackPage + (int) a - (int) Action::FcbTrack1;
            if (appMode() == AppMode::Song)
                songPadEvents.push ({ SongPadEvent::Kind::Press, track });   // Song mode: the SONG tracks, as A-D
            else
                cycleTrack (track);
            break;
        }
        case Action::FcbScene1:
        case Action::FcbScene2:
        case Action::FcbScene3:
        case Action::FcbScene4:
            launchScene (Fcb1010Profile::kPageSize * fcbPages().scenePage + (int) a - (int) Action::FcbScene1);
            break;
        case Action::ToggleFcbTrackPage:
        case Action::ToggleFcbScenePage:
        {
            auto pages = fcbPages();
            auto& page = a == Action::ToggleFcbTrackPage ? pages.trackPage : pages.scenePage;
            page ^= 1;
            setFcbPages (pages);
            UiRequest request;   // the status bar names the page
            request.action = a;
            request.track = selTrack;
            request.scene = selScene;
            request.value = (float) page;
            request.done = true;
            uiRequests.push (request);
            break;
        }
        case Action::ToggleSceneSwitch:
        {
            const auto next = sceneSwitch() == SceneSwitch::LoopEnd ? SceneSwitch::Immediate : SceneSwitch::LoopEnd;
            setSceneSwitch (next);
            UiRequest request;
            request.action = a;
            request.track = selTrack;
            request.scene = selScene;
            request.value = (float) (int) next;
            request.done = true;
            uiRequests.push (request);
            break;
        }
        case Action::ToggleSongLoop:
            uiRequests.push ({ a, selTrack, selScene });
            break;
        case Action::Count: break;
    }
}

void Engine::applyContinuous (Continuous c, float v) noexcept
{
    // audio taper, full travel = unity: a pedal or knob never boosts a track (VolumeLaw.h)
    const auto vol = VolumeLaw::pedalToGain (v);
    switch (c)
    {
        case Continuous::SelectedTrackVolume:
            if (appMode() == AppMode::Song && selectedSongTrack() < getNumSongTracks())
                songTrackParams (selectedSongTrack()).volume.store (vol);   // Song mode: the selected song track
            else
                tracks[(size_t) selTrack].volume.store (vol);
            break;
        case Continuous::MasterVolume:        masterVolumeTarget.store (vol); break;
        case Continuous::MasterFader:         masterVolumeTarget.store (VolumeLaw::faderToGain (v)); break;   // the FCB's pedal B: the master fader's own law
        case Continuous::LiveTrackFader:
            if (appMode() == AppMode::Song && selectedSongTrack() < getNumSongTracks())
                songTrackParams (selectedSongTrack()).volume.store (VolumeLaw::faderToGain (v));
            else
                tracks[(size_t) selTrack].volume.store (VolumeLaw::faderToGain (v));   // the FCB's pedal A: the track fader's own law
            break;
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
            if (fbvPerformance.toeActive (BoardMode::Pedalboard))
                inputMonitorTarget.store (vol);
            else
            {
                auto* stack = boardStack();
                if (stack == nullptr || ! stack->setWahPosition (v))
                    fbvPerformance.requestFx();
            }
            break;
        }
        case Continuous::LivePedal:
        {
            auto* stack = boardStack();
            const auto aim = fbvPerformance.pedalAim();
            const bool aimedAtParameter = aim == PedalAim::Gain || aim == PedalAim::DelayTime;
            if (aim == PedalAim::Whammy && fbvPerformance.pedalWah() && stack != nullptr)
            {
                stack->setEffectBypassed (FxType::Whammy, false);
                stack->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, v);
                break;
            }
            if (aimedAtParameter && fbvPerformance.pedalWah())
            {
                if (stack != nullptr && aim == PedalAim::Gain)
                {
                    const auto& spec = fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive];
                    stack->setEffectParameter (FxType::Drive, DriveParam::Drive, spec.minimum + v * (spec.maximum - spec.minimum), 0);
                }
                else if (stack != nullptr)
                {
                    stack->setEffectParameter (FxType::Delay, DelayParam::Time,
                                               kPedalDelayMinMs + v * (kPedalDelayMaxMs - kPedalDelayMinMs));
                }
                break;
            }
            if (! fbvPerformance.pedalWah() && ! wahLatch)
            {
                inputPedalTarget.store (vol);
                break;
            }
            if (aim == PedalAim::Whammy)
                break;   // WHAMMY aimed but the chain's Whammy is off: the wah stays out
            if (! wahEngaged)
                engageWah (true);   // a preset replaced the chain while in wah mode
            if (stack != nullptr)
                stack->setWahPosition (v);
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

// A tap must act on its press for tight recording. If the same press becomes
// a hold, undoOrClear first takes back its provisional mute or overdub.
template <class Press>
void Engine::watchTrackPress (int track, Press press) noexcept
{
    const auto index = (size_t) track;
    const auto before = slot (track, selScene);
    const TentativeMute muteBefore { clock + (int64_t) std::llround (kHoldSeconds * sampleRate) + maxBlock,
                                     tracks[index].mute.load (std::memory_order_relaxed), muteAt[index], muteTo[index], muteScene[index] };
    press();
    beginTentativeDub (track, selScene, before);
    if (tracks[index].mute.load (std::memory_order_relaxed) != muteBefore.muted
         || muteAt[index] != muteBefore.at || muteTo[index] != muteBefore.to)
        tentativeMutes[index] = muteBefore;
}

void Engine::trackButton (int track, bool down) noexcept
{
    if (track < 0 || track >= kNumDirectCycleTracks) return;
    auto& button = trackButtons[(size_t) track];
    if (! down)
    {
        if (button.at != kForever)
            finishTrackPress (track);
        button = {};
        return;
    }
    if (button.at != kForever) return;
    button = { clock + (int64_t) std::llround (kHoldSeconds * sampleRate), selScene, appMode() == AppMode::Song };
    const auto before = track < numTracks ? slot (track, selScene).state : ClipState::Empty;
    if (button.song)
    {
        songPadEvents.push ({ SongPadEvent::Kind::Press, track });
    }
    else
    {
        // a keyboard's track button (or the computer keyboard's 1-8): a track it adds takes the
        // keys' instrument
        const juce::ScopedValueSetter<int> source (keysSource, keysInstrumentTrack());
        const juce::ScopedValueSetter<PressSource> from (pressSource, PressSource::Keyboard);
        watchTrackPress (track, [this, track] { cycleTrack (track); });
    }
    // a press that started a recording undoes on a longer hold (the take starts on the press all the same)
    if (pressStartedRecording (track, button.scene, before, button.song))
        button.at = recordHoldAt();
}

bool Engine::pressStartedRecording (int track, int scene, ClipState before, bool song) const noexcept
{
    if (song)
    {
        // the message thread punches in on this press unless a take runs (then it punches out)
        const auto take = songRecordStatus();
        return ! take.active && ! take.requested;
    }
    if (track < 0 || track >= numTracks || scene < 0 || scene >= numScenes)
        return false;
    const auto now = slots[(size_t) track][(size_t) scene].state;
    return before == ClipState::Empty && (now == ClipState::ArmedRecord || now == ClipState::Recording);
}

int Engine::keysInstrumentTrack() const noexcept
{
    // the track the keys play (the selected instrument track, kept while an audio track is selected)
    const auto focus = keyboard.getFocusTrack();
    return focus >= 0 && focus < numTracks && liveInstrument (focus) != nullptr ? focus : -1;
}

void Engine::adoptKeysInstrument (int t) noexcept
{
    // The keys' instrument reached a track a keyboard added. A take it started meanwhile (it read
    // silence) becomes that instrument's take, as if the instrument had been there at the press:
    // the same start, the instrument's latency, stereo.
    for (int s = 0; s < numScenes; ++s)
    {
        auto& c = slot (t, s);
        if (c.state != ClipState::Recording || c.audio == nullptr || c.fromInstrument || c.recEnd != kForever)
            continue;
        // (what it wrote so far is the silence it read, into a buffer that starts silent on both
        // channels: nothing to clear)
        const auto lat = recordLatencyFor (t);
        const auto pressedAt = c.recStart - c.recLatency;
        c.recStart = pressedAt + lat;
        c.recLatency = lat;
        c.recSound = soundLatencyFor (t);
        c.fireAt = c.anchor + std::max<int64_t> (1, c.audio->capacity - lat);
        c.fromInstrument = true;
        c.channels = std::min (2, c.audio->numChannels);
        c.audio->midiTag = newMidiTag();   // its notes are kept from here on, as any instrument take's
        beginTakeMidi (t, s, c);
    }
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

    // everything that comes here is a foot controller's, but what boardMidi hands on
    const juce::ScopedValueSetter<PressSource> from (pressSource, pressSource == PressSource::Keyboard ? pressSource : PressSource::Board);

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

    // the former layouts (Expression / FxExpression targets) only trust a learned second pedal CC
    const auto learnedPedal2 = [this]
    {
        const auto other = midiMapping.findBoardEntry (BoardSlot::ExpressionPedal2);
        return other >= 0 && midiMapping.getEntry (other).valid;
    };
    const auto modeAtPress = fbvPerformance.mode();
    MidiMatch matches[16];
    const auto n = midiMapping.match (data, size, matches, 16, modeAtPress);
    for (int i = 0; i < n; ++i)
    {
        const auto& hit = matches[i];
        const auto slot = hit.mapping.boardSlot;
        if (hit.released)
        {
            const auto tap = fbvPerformance.release (slot, hit.mapping.binding);
            // released before the hold: an overdub this press started is kept
            if (slot != BoardSlot::None)
                finishTrackPress (switchTrack[(size_t) slot]);
            if (tap == Action::StompSwitch)
                toggleStomp (fbvPerformance.mode(), slot);   // a stompbox whose hold steps the preset
            else if (tap != Action::Count)
                doAction (tap);   // a tap that waited for the release: the hold did not fire
            continue;
        }

        const bool dismissTuner = slot == BoardSlot::Tap && fbvPerformance.tunerActive();
        // A-D follow the TRACKS / SCENES mode and its page: A = track (or scene) 4 * page + 1
        const auto abIndex = modeAtPress == BoardMode::Loop ? switchIndex (slot, hit.target) : -1;
        const auto switches = boardSwitches();
        const auto abBase = 4 * switchPage (switches, boardTracks(), numScenes);
        // Song mode: the TRACKS switches belong to the SONG tracks (the message thread punches them)
        const bool songPads = appMode() == AppMode::Song && abIndex >= 0 && ! switches.scenes;
        auto hold = dismissTuner || slot == BoardSlot::None ? Action::Count : hit.mapping.holdFor (modeAtPress);
        int holdTrack = hold >= Action::UndoTrack1 && hold <= Action::UndoTrack4 ? (int) hold - (int) Action::UndoTrack1 : -1;
        if (abIndex >= 0 && holdTrack >= 0)
        {
            if (switches.scenes)
                hold = Action::Count, holdTrack = -1;   // SCENES: a hold does nothing
            else
                holdTrack += abBase;
        }
        if (hold == Action::UndoLive)
            holdTrack = selTrack;   // PEDALBOARD A (or a user mapping): undo on the live track
        bool tapOnRelease = false;
        if (slot != BoardSlot::None && ! hit.target.isContinuous())
        {
            const auto deadline = clock + (int64_t) std::llround (kHoldSeconds * sampleRate);
            // a stompbox with a hold (STOMP-REVERB and PEDALBOARD BANK DOWN: presets,
            // TAP: tuner) switches on the release, so holding never flips the effect as well; a
            // LOOPER STOMP-REVERB scene launches on the release (toggleStomp -> launchScene). LOOPER
            // TAP (stop / play all, or the scene switch on a 3.7.0 mapping) waits too: holding it for
            // the tuner never stops or plays all
            tapOnRelease = hit.mapping.supportsHold()
                        && (tapWaitsForRelease (hold) || (hold != Action::Count && (hit.target.getAction() == Action::StompSwitch
                                                      || hit.target.getAction() == Action::ToggleSceneSwitch
                                                      || hit.target.getAction() == Action::PlayStopAll)));
            if (! fbvPerformance.press (hit, hold, deadline, selScene, holdTrack,
                                        tapOnRelease ? hit.target.getAction() : Action::Count))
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
                if (hit.target.getContinuous() == Continuous::LivePedal)
                {
                    // the board's toe switch is hard-wired: in wah mode the pedal sends CC34
                    // (wah position), in volume mode CC35. The CC itself says the mode.
                    setPedalWah (slot == BoardSlot::ExpressionPedal);
                }
                else if (hit.target.getContinuous() == Continuous::Expression)
                {
                    // The two physical pedal modes may send distinct CCs.
                    if (slot == BoardSlot::ExpressionPedal2)
                        exprTarget = ExpressionTarget::Feedback;
                    else if (learnedPedal2())
                        exprTarget = ExpressionTarget::TrackVolume;
                    fbvPerformance.setToeActive (BoardMode::Loop, exprTarget == ExpressionTarget::Feedback);
                }
                else if (hit.target.getContinuous() == Continuous::FxExpression)
                {
                    if (slot == BoardSlot::ExpressionPedal2)
                        fbvPerformance.setToeActive (BoardMode::Pedalboard, true);
                    else if (learnedPedal2())
                        fbvPerformance.setToeActive (BoardMode::Pedalboard, false);
                }
            }
            applyContinuous (hit.target.getContinuous(), hit.value);
        }
        else if (slot == BoardSlot::Tap && hit.target.getAction() == Action::TapTempo)
        {
            tapDelay();   // a TAP binding learned with the former tap-tempo target: TAP is delay time now
        }
        else if (tapOnRelease)
        {
            // fires on the release, unless the hold fires first
        }
        else if (abIndex >= 0 && switches.scenes)
        {
            launchScene (abBase + abIndex);
        }
        else
        {
            // A-D (or a switch mapped to Cycle + UndoLive) whose hold undoes: remember the loop as it was, in case
            // this press starts an overdub that the hold must take back
            const bool watch = ! songPads && holdTrack >= 0 && holdTrack < numTracks && hit.mapping.supportsHold();
            if (slot != BoardSlot::None)
                switchTrack[(size_t) slot] = holdTrack;
            const auto pressScene = selScene;
            const auto before = holdTrack >= 0 && holdTrack < numTracks ? this->slot (holdTrack, pressScene).state : ClipState::Empty;
            const bool songTake = songPads && pressStartedRecording (-1, 0, ClipState::Empty, true);
            const auto press = [&]
            {
                if (songPads)
                    songPadEvents.push ({ SongPadEvent::Kind::Press, abBase + abIndex });
                else if (abIndex >= 0)
                    cycleTrack (abBase + abIndex);
                else if (hit.target.getAction() == Action::StompSwitch)
                    toggleStomp (modeAtPress, slot);
                else
                    doAction (hit.target.getAction());
            };
            if (watch) watchTrackPress (holdTrack, press);
            else press();
            // a press that started a recording (an empty slot: a take; SONG: a punch-in) undoes on a
            // longer hold; its take started on the press all the same
            if (slot != BoardSlot::None && holdTrack >= 0
                && (songPads ? songTake : pressStartedRecording (holdTrack, pressScene, before, false)))
                fbvPerformance.delayHold (slot, recordHoldAt());
        }
    }
}

void Engine::fireFbvHolds() noexcept
{
    for (auto& dub : tentativeDubs)
        if (dub.slot != nullptr && clock > dub.until)
            dub.slot = nullptr;   // the hold can no longer come: the overdub stays

    for (int track = 0; track < kNumDirectCycleTracks; ++track)
    {
        auto& button = trackButtons[(size_t) track];
        if (clock < button.at) continue;
        if (button.song) songPadEvents.push ({ SongPadEvent::Kind::HoldUndo, track });
        else undoOrClear (track, button.scene);
        button.at = kForever;
    }

    fbvPerformance.fireDue (clock, midiMapping, [this] (Action action, int scene, int pressTrack)
    {
        if (action >= Action::UndoTrack1 && action <= Action::UndoTrack4)
        {
            if (appMode() == AppMode::Song && pressTrack >= 0)
            {
                songPadEvents.push ({ SongPadEvent::Kind::HoldUndo, pressTrack });   // a paged A-D hold: that SONG track's last take
                return;
            }
            // the track the press acted on (A-D paged), else the action's own track
            undoOrClear (pressTrack >= 0 ? pressTrack : (int) action - (int) Action::UndoTrack1, scene);
            return;
        }
        if (action == Action::UndoLive)
        {
            undoOrClear (pressTrack >= 0 ? pressTrack : selTrack, scene);
            return;
        }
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
        case Command::Type::TrackButton: trackButton (c.track, c.flag); break;
        case Command::Type::Cycle:       if (validSlot && slotsInUse().used (c.track) && c.scene < numScenes) cycle (c.track, c.scene); break;
        case Command::Type::Overdub:     if (validSlot) startOverdubCommand (c.track, c.scene); break;
        case Command::Type::Launch:      if (validSlot) launchScene (c.scene, c.track); break;
        case Command::Type::StopTrack:   if (validSlot) stopTrack (c.track); break;
        case Command::Type::StopAll:     stopAll(); break;
        case Command::Type::LaunchScene: if (validSlot) launchScene (c.scene); break;
        case Command::Type::Undo:        if (validSlot) undoLayer (c.track, c.scene, false); break;
        case Command::Type::Redo:        if (validSlot) undoLayer (c.track, c.scene, true); break;
        case Command::Type::Select:
            selTrack = slotsInUse().nearest (std::clamp (c.track, 0, numTracks - 1));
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
        case Command::Type::FadeSwap:
            if (validSlot) fadeSwap (c);
            else { retire (c.a); retire (c.b); }
            break;
        case Command::Type::ClearMoved: if (validSlot) clearMoved (c); break;
        case Command::Type::UndoInstall:
            if (validSlot) installUndo (c);
            else retire (c.a);
            break;
        case Command::Type::WrapInstall:
            if (validSlot) installWrap (c);
            else { retire (c.a); retire (c.b); }
            break;
        case Command::Type::RegionEdit:
            if (validSlot) regionEdit (c);
            else { retire (c.a); retire (c.b); }
            break;
        case Command::Type::RegionScene:  if (validSlot) regionScene (c); break;
        case Command::Type::RegionRevert: regionRevert (c); break;
        case Command::Type::SetSceneMaster:
            if (c.scene >= 0 && c.scene < kMaxScenes)
                sceneMaster[(size_t) c.scene] = c.track >= 0 && c.track < kMaxTracks ? c.track : -1;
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
        case Command::Type::SetMetronome:  if (c.channels == 0) metronomeOn = c.i64 != 0; else setClickOn (c.i64 != 0); break;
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
            keyboardBuffer = std::clamp ((int) c.value, 0, maxBlock);
            latency.outputSamples = c.channels;
            latencySamples = latency.totalSamples (sampleRate);
            break;
        case Command::Type::SetCalibration:
            latency.calibrationMs = c.value;
            latencySamples = latency.totalSamples (sampleRate);
            break;
        case Command::Type::SetGridSize:
        {
            // a track that goes, or comes back, leaves no MarkPrinted waiting for its old loops
            const auto before = slotsInUse();
            const auto scenesBefore = numScenes;
            const auto now = TrackSlots { c.track, (uint16_t) c.i64 }.trimmed();
            numTracks = now.count;
            unusedTracks = now.unused;
            for (int t = 0; t < kMaxTracks; ++t)
                if (! now.used (t) || ! before.used (t))
                {
                    printWhenDry[(size_t) t] = -1;
                    keysWait[(size_t) t] = false;
                }
            numScenes = std::clamp (c.scene, 1, kMaxScenes);
            // a track or scene that comes (back) starts with each track's mute as it is now
            syncSceneMutes();
            for (int t = 0; t < numTracks; ++t)
                if (now.used (t) && ! before.used (t))
                    initSceneMutes (t, t + 1, 0, kMaxScenes);
            initSceneMutes (0, kMaxTracks, scenesBefore, numScenes);
            for (int t = 0; t < kMaxTracks; ++t)
                for (int s = 0; s < kMaxScenes; ++s)
                    if ((! now.used (t) || s >= numScenes) && slot (t, s).state != ClipState::Empty)
                        clearSlot (t, s);
            selTrack = now.nearest (selTrack);
            selScene = std::min (selScene, numScenes - 1);
            break;
        }
        case Command::Type::SetMasterLength:
            masterLength = std::max<int64_t> (0, c.i64);
            setTempo (bpm);
            break;
        case Command::Type::ResetAll:        resetAll(); break;
        case Command::Type::MarkPrinted:
            if (validSlot)
            {
                const bool wait = ! c.flag && c.scene == activeScene;   // (a scene that does not play has nothing to fade)
                printWhenDry[(size_t) c.track] = wait ? c.scene : -1;
                if (! wait)
                    markTrackPrinted (c.track, c.scene);
            }
            break;
        case Command::Type::SongRecordStart:
            if (c.gen == songRecEpoch)
                startSongRecordNow ((uint32_t) c.i64);
            break;
        case Command::Type::SongRecordStop:
            if (c.gen != songRecEpoch)
                break;
            if (songRec.state == SongRecAudio::State::Armed)
                endSongRecord (SongRecordEnd::Cancelled);
            else if (songRec.state == SongRecAudio::State::Recording)
                songRec.stopPending = true;
            break;
        case Command::Type::SetSceneLoop:
            if (c.scene >= 0 && c.scene < kMaxScenes)
                setSceneLoop (c.scene, c.i64, c.value);
            break;
        case Command::Type::SetSceneMute:
            if (validSlot)
                setMuteIn (c.track, c.scene, c.flag);
            break;
        case Command::Type::SetSceneMutes:
            if (c.scene >= 0 && c.scene < kMaxScenes)
                for (int t = 0; t < kMaxTracks; ++t)
                    setMuteIn (t, c.scene, ((uint64_t) c.i64 >> t & 1u) != 0);
            break;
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
            if (c.halveWanted)
                halve (c);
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
                            // The buffer is full: the take closes as a press here would close it,
                            // in whole units (what was recorded past them folded into its start).
                            c.pendingAuto = false;
                            requestEndRecord (t, s, stop);
                            break;
                        }
                        endRecord (t, s, c.pendingLen, c.pendingExact);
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

void Engine::fireDeferredUndo() noexcept
{
    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.undoAfterDub && (! running || c.dubEnd <= pos))
            {
                c.undoAfterDub = false;   // the layer has its end now
                undoLayer (t, s, false);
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
            if (c.undoAfterDub)
                best = std::min (best, c.dubEnd);
            // a tail is decided on its first sample, when all of the take before it has arrived
            if (c.wrapDeferred || (c.tailOpen() && ! c.tailDecided))
                best = std::min (best, c.tailFrom);
            // the last sample of a take whose sound the next scene waits for (settleSceneSounds)
            if (s != activeScene && soundWaits[(size_t) t].load (std::memory_order_relaxed))
                for (const auto end : { c.recEnd, c.dubEnd })
                    if (end > pos)
                        best = std::min (best, end);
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

bool Engine::sharesMonitorInput (int a, int b) const noexcept
{
    if (a == b || getTrackInstrument (a) != nullptr || getTrackInstrument (b) != nullptr)
        return false;   // an instrument records no input: it monitors alongside any audio track
    const auto& x = tracks[(size_t) a];
    const auto& y = tracks[(size_t) b];
    return x.inputChannel.load (std::memory_order_relaxed) == y.inputChannel.load (std::memory_order_relaxed)
        && x.stereoInput.load (std::memory_order_relaxed) == y.stereoInput.load (std::memory_order_relaxed);
}

bool Engine::songSharesMonitorInput (int a, int b) const noexcept
{
    if (getSongInstrument (a) != nullptr || getSongInstrument (b) != nullptr)
        return false;
    const auto& x = songTracks[(size_t) a];
    const auto& y = songTracks[(size_t) b];
    // A mono channel can be either half of another lane's stereo pair. A
    // physical input is heard once, regardless of how many dry takes use it.
    const int leftA = x.inputChannel.load (std::memory_order_relaxed);
    const int leftB = y.inputChannel.load (std::memory_order_relaxed);
    return a != b && leftA <= leftB + (int) y.stereoInput.load (std::memory_order_relaxed)
                  && leftB <= leftA + (int) x.stereoInput.load (std::memory_order_relaxed);
}

void Engine::setTrackMonitor (int track, bool on) noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return;
    const bool was = tracks[(size_t) track].monitor.exchange (on, std::memory_order_relaxed);
    monitorLoan[(size_t) track].store (kNoTrack, std::memory_order_relaxed);   // the player's now
    if (! on)
        return;
    int from = kNoTrack;
    for (int t = 0; t < kMaxTracks; ++t)
        if (sharesMonitorInput (t, track) && tracks[(size_t) t].monitor.exchange (false, std::memory_order_relaxed) && trackUsed (t))
            from = t;
    if (from != kNoTrack || ! was)
        monitorFrom[(size_t) track].store ((int8_t) from, std::memory_order_relaxed);
}

bool Engine::sameTrackInput (int a, int b) const noexcept
{
    const auto& x = tracks[(size_t) a];
    const auto& y = tracks[(size_t) b];
    return x.inputChannel.load (std::memory_order_relaxed) == y.inputChannel.load (std::memory_order_relaxed)
        && x.stereoInput.load (std::memory_order_relaxed) == y.stereoInput.load (std::memory_order_relaxed);
}

Engine::MonitorState Engine::monitorState (int scene, TrackSlots inUse) const noexcept
{
    MonitorState m;
    m.swaps = monitorSwaps.load (std::memory_order_acquire);
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto bit = 1u << t;
        if (inUse.used (t))
            m.used |= bit;
        if (cell (t, scene).instrument.current.load (std::memory_order_acquire) == nullptr)
            m.audio |= bit;
        if (tracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            m.on |= bit;
        m.from[(size_t) t] = monitorFrom[(size_t) t].load (std::memory_order_relaxed);
        m.loan[(size_t) t] = monitorLoan[(size_t) t].load (std::memory_order_relaxed);
    }
    return m;
}

Engine::MonitorState Engine::monitorsIn (int scene, const MonitorState& now, int selected) const noexcept
{
    auto next = now;
    next.audio = 0;
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto bit = 1u << t;
        const bool audio = cell (t, scene).instrument.current.load (std::memory_order_acquire) == nullptr;
        if (audio)
            next.audio |= bit;
        if (audio != ((now.audio & bit) != 0))   // another kind there: the MON it had as that kind
            next.on = kindMonitorOff[(size_t) t][audio ? 0 : 1].load (std::memory_order_relaxed) ? next.on & ~bit : next.on | bit;
    }
    settleMonitors (now, next, selected);
    return next;
}

void Engine::settleMonitors (const MonitorState& was, MonitorState& now, int selected) const noexcept
{
    const auto has = [] (uint32_t mask, int t) { return t >= 0 && t < kMaxTracks && ((mask >> t) & 1u) != 0; };
    const auto holds = [&] (const MonitorState& m, int t) { return has (m.used & m.audio & m.on, t); };
    const auto release = [&] (int t)
    {
        now.on &= ~(1u << t);
        now.loan[(size_t) t] = kNoTrack;
    };
    // a MON that was only lent goes back once the track that lent it is an audio track with MON again
    uint32_t returned = 0;
    for (int t = 0; t < kMaxTracks; ++t)
        if (const int lender = now.loan[(size_t) t]; holds (now, t) && holds (now, lender) && sameTrackInput (t, lender))
        {
            now.from[(size_t) lender] = (int8_t) t;
            returned |= 1u << lender;
            release (t);
        }
    // a track that came as an audio track with its MON on takes the input from whoever holds it
    const auto arrive = [&] (int t)
    {
        if (! holds (now, t) || has (was.audio, t))
            return;
        int from = kNoTrack;
        for (int u = 0; u < kMaxTracks; ++u)
            if (u != t && holds (now, u) && sameTrackInput (u, t))
            {
                release (u);
                from = u;
            }
        if (from == kNoTrack && has (returned, t))
            return;
        for (int u = 0; u < kMaxTracks && from == kNoTrack; ++u)
            if (u != t && holds (was, u) && sameTrackInput (u, t))
                from = u;
        now.from[(size_t) t] = (int8_t) (from == kNoTrack ? kNobodyHeld : from);
    };
    if (selected >= 0 && selected < kMaxTracks)
        arrive (selected);
    for (int t = 0; t < kMaxTracks; ++t)
        if (t != selected)
            arrive (t);
    // a track that held its input and is an instrument now: the input stays heard, through the
    // track it had the MON from, else the selected one, else the lowest
    for (int t = 0; t < kMaxTracks; ++t)
    {
        if (! holds (was, t) || has (now.audio, t) || ! has (now.used, t) || now.from[(size_t) t] == kNobodyHeld)
            continue;
        int heir = kNoTrack;
        bool held = false;
        const auto takes = [&] (int u) { return u != t && has (now.used & now.audio, u) && sameTrackInput (u, t); };
        for (int u = 0; u < kMaxTracks; ++u)
            if (takes (u))
            {
                held = held || has (now.on, u);
                heir = heir == kNoTrack ? u : heir;
            }
        if (held || heir == kNoTrack)
            continue;
        if (takes (now.from[(size_t) t]))
            heir = now.from[(size_t) t];
        else if (takes (selected))
            heir = selected;
        now.on |= 1u << heir;
        now.loan[(size_t) heir] = (int8_t) t;
        now.from[(size_t) t] = (int8_t) heir;
    }
}

void Engine::applyMonitors (const MonitorState& was, const MonitorState& now) noexcept
{
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto i = (size_t) t;
        if ((((was.on ^ now.on) >> t) & 1u) != 0)
            tracks[i].monitor.store (((now.on >> t) & 1u) != 0, std::memory_order_relaxed);
        if (was.from[i] != now.from[i])
            monitorFrom[i].store (now.from[i], std::memory_order_relaxed);
        if (was.loan[i] != now.loan[i])
            monitorLoan[i].store (now.loan[i], std::memory_order_relaxed);
    }
}

void Engine::postMonitors (const MonitorState& was, const MonitorState& now) noexcept
{
    if ((was.swaps & 1u) == 0 && was.swaps == monitorSwaps.load (std::memory_order_acquire))
        applyMonitors (was, now);
}

void Engine::lendMonitor (int from, int to) noexcept
{
    if (! isCell (from, 0) || ! isCell (to, 0))
        return;
    setTrackMonitor (to, true);
    monitorLoan[(size_t) to].store ((int8_t) from, std::memory_order_relaxed);
    monitorFrom[(size_t) from].store ((int8_t) to, std::memory_order_relaxed);
}

bool Engine::savedMonitor (int track, bool instrument) const noexcept
{
    // a project opens in its first scene: its switches are written as they are there
    const auto scene = stateScene();
    const auto now = monitorState (scene, trackSlots());
    const auto opened = scene == 0 ? now : monitorsIn (0, now, transportStatus.selectedTrack.load());
    const auto bit = 1u << track;
    if (instrument == ((opened.audio & bit) == 0))
        return (opened.on & bit) != 0;
    if (instrument != ((now.audio & bit) == 0))
        return ! kindMonitorOff[(size_t) track][instrument ? 1 : 0].load();
    return (now.on & bit) != 0 && now.loan[(size_t) track] == kNoTrack;
}

void Engine::setSongTrackMonitor (int songTrack, bool on) noexcept
{
    if (songTrack < 0 || songTrack >= kMaxSongTracks)
        return;
    songTracks[(size_t) songTrack].monitor.store (on, std::memory_order_relaxed);
    if (! on)
        return;
    for (int t = 0; t < kMaxSongTracks; ++t)
        if (songSharesMonitorInput (t, songTrack))
            songTracks[(size_t) t].monitor.store (false, std::memory_order_relaxed);
}

void Engine::setTrackInput (int track, int channel, bool stereo) noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return;
    tracks[(size_t) track].inputChannel.store (channel);
    tracks[(size_t) track].stereoInput.store (stereo);
    if (getTrackInstrument (track) != nullptr)
        return;
    bool held = false;
    for (int t = 0, n = transport().numTracks.load(); t < n && ! held; ++t)
        held = trackUsed (t) && tracks[(size_t) t].monitor.load (std::memory_order_relaxed) && sharesMonitorInput (t, track);
    tracks[(size_t) track].monitor.store (! held, std::memory_order_relaxed);
}

int Engine::monitorSuccessor (int track, int count, int preferred, int scene) const noexcept
{
    if (track < 0 || track >= kMaxTracks)
        return -1;
    if (scene < 0)
        scene = stateScene();
    if (getSceneInstrument (track, scene) != nullptr)
        return -1;
    count = std::clamp (count, 0, kMaxTracks);
    const auto takes = [&] (int t) {
        return t >= 0 && t != track && t < count && trackUsed (t) && getSceneInstrument (t, scene) == nullptr && sameTrackInput (t, track);
    };
    if (takes (preferred))
        return preferred;
    if (const int from = monitorFrom[(size_t) track].load (std::memory_order_relaxed); from >= 0 && takes (from))
        return from;   // it had the MON before
    for (int t = 0; t < count; ++t)
        if (takes (t))
            return t;
    return -1;
}

void Engine::setSongTrackInput (int songTrack, int channel, bool stereo) noexcept
{
    if (songTrack < 0 || songTrack >= kMaxSongTracks)
        return;
    songTracks[(size_t) songTrack].inputChannel.store (channel);
    songTracks[(size_t) songTrack].stereoInput.store (stereo);
    bool held = false;
    for (int t = 0, n = numSongTracksValue.load(); t < n && ! held; ++t)
        held = songTracks[(size_t) t].monitor.load (std::memory_order_relaxed) && songSharesMonitorInput (t, songTrack);
    songTracks[(size_t) songTrack].monitor.store (! held, std::memory_order_relaxed);
}

void Engine::enforceMonitorRule (int minTracks, int selected) noexcept
{
    const auto& ts = transport();
    // (a scene change is moving the switches on the audio thread: the next tick looks at them)
    const auto swaps = monitorSwaps.load (std::memory_order_acquire);
    const auto count = std::clamp (std::max (ts.numTracks.load(), minTracks), 0, kMaxTracks);
    const auto sel = selected >= 0 ? selected : ts.selectedTrack.load();
    const auto inUse = trackSlots();
    uint32_t lose = 0;
    // the selected track first, then the others in order: the first monitoring track on an input keeps it
    std::array<int, kMaxTracks> kept {};
    int keptCount = 0;
    const auto visit = [&] (int t)
    {
        if (minTracks <= 0 && ! inUse.used (t))
            return;   // (a load whose slots the engine has not applied yet: its gaps have no MON)
        if (! tracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            return;
        for (int i = 0; i < keptCount; ++i)
            if (sharesMonitorInput (kept[(size_t) i], t))
            {
                lose |= 1u << t;
                return;
            }
        kept[(size_t) keptCount++] = t;
    };
    if (sel >= 0 && sel < count)
        visit (sel);
    for (int t = 0; t < count; ++t)
        if (t != sel)
            visit (t);
    if ((swaps & 1u) == 0 && swaps == monitorSwaps.load (std::memory_order_acquire))
        for (int t = 0; t < count; ++t)
            if (((lose >> t) & 1u) != 0)
                tracks[(size_t) t].monitor.store (false, std::memory_order_relaxed);

    const auto songCount = std::clamp (numSongTracksValue.load(), 0, kMaxSongTracks);
    const auto songSel = selectedSongTrack();
    std::array<int, kMaxSongTracks> songKept {};
    int songKeptCount = 0;
    const auto visitSong = [&] (int t)
    {
        if (! songTracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            return;
        for (int i = 0; i < songKeptCount; ++i)
            if (songSharesMonitorInput (songKept[(size_t) i], t))
            {
                songTracks[(size_t) t].monitor.store (false, std::memory_order_relaxed);
                return;
            }
        songKept[(size_t) songKeptCount++] = t;
    };
    if (songSel < songCount)
        visitSong (songSel);
    for (int t = 0; t < songCount; ++t)
        if (t != songSel)
            visitSong (t);
}

void Engine::moveSelectedSongTrack (int st) noexcept
{
    st = std::clamp (st, 0, kMaxSongTracks - 1);
    if (monitorSeenSongTrack == selectedSongTrack())
        monitorSeenSongTrack = st;
    selectedSongTrackValue.store (st);
}

void Engine::serviceMonitorRule() noexcept
{
    const auto& ts = transport();
    // a track that becomes the selected one takes the monitor from the track that holds its input
    // (you hear what you record through the selected track's live effects)
    // (one a keyboard records is about to be an instrument: it takes no input's monitor)
    if (const auto sel = ts.selectedTrack.load(); sel != monitorSeenTrack && ((keysWaiting.load (std::memory_order_acquire) >> std::max (0, sel)) & 1u) == 0)
    {
        monitorSeenTrack = sel;
        if (trackUsed (sel) && ! tracks[(size_t) sel].monitor.load (std::memory_order_relaxed)
             && getTrackInstrument (sel) == nullptr)
            for (int t = 0; t < ts.numTracks.load(); ++t)
                if (trackUsed (t) && tracks[(size_t) t].monitor.load (std::memory_order_relaxed) && sharesMonitorInput (t, sel))
                {
                    setTrackMonitor (sel, true);
                    break;
                }
    }
    if (const auto sel = selectedSongTrack(); sel != monitorSeenSongTrack)
    {
        monitorSeenSongTrack = sel;
        const auto count = numSongTracksValue.load();
        if (sel < count && ! songTracks[(size_t) sel].monitor.load (std::memory_order_relaxed))
            for (int t = 0; t < count; ++t)
                if (songTracks[(size_t) t].monitor.load (std::memory_order_relaxed) && songSharesMonitorInput (t, sel))
                {
                    setSongTrackMonitor (sel, true);
                    break;
                }
    }
    enforceMonitorRule();
}

void Engine::computeMonitorOwners() noexcept
{
    // Several tracks usually record the same guitar input. Monitoring is on for every
    // track by default, but each physical input channel is heard only once: through the
    // selected track if it monitors that channel, otherwise through the lowest such track.
    // A stereo track whose one channel is already heard elsewhere monitors only the other.
    std::array<bool, kMaxDeviceChannels> claimed {};
    monitorMask.fill (0);
    if (appMode() == AppMode::Song)
        return;   // the selected song track monitors the input (renderSongTrack); the LOOPER live monitor is off

    auto claim = [this, &claimed] (int t)
    {
        if (liveInstrument (t) != nullptr)
        {
            monitorMask[(size_t) t] = 3;   // an instrument claims no input channel
            return;
        }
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

    const auto used = slotsInUse();
    if (used.used (selTrack) && tracks[(size_t) selTrack].monitor.load (std::memory_order_relaxed))
        claim (selTrack);

    for (int t = 0; t < numTracks; ++t)
        if (t != selTrack && used.used (t) && tracks[(size_t) t].monitor.load (std::memory_order_relaxed))
            claim (t);
}

void Engine::prepareLoopMix (bool anySolo) noexcept
{
    constexpr auto relaxed = std::memory_order_relaxed;
    std::array<float, kMixerBusCount> busLevel {};
    // Downstream routing is already resolved when an upstream bus reads it.
    for (auto bus = busOrder.rbegin(); bus != busOrder.rend(); ++bus)
    {
        const auto index = (size_t) *bus;
        const auto destination = busDestination (activeBusRoutes, *bus);
        const auto downstream = isMixerBus (destination);
        busOutputChannels[index] = downstream ? busOutputChannels[(size_t) destination]
                                              : buses[index].outputChannel.load (relaxed);
        busLevel[index] = mixerFader (buses[index]) * (downstream ? busLevel[(size_t) destination] : 1.0f);
    }

    std::array<float, kMaxDeviceChannels> power {};
    std::array<int, kMaxTracks> destinations {};
    destinations.fill (-1);
    for (int track = 0; track < numTracks; ++track)
    {
        if (! slotsInUse().used (track) && ! trackFading (track))
            continue;
        const auto index = (size_t) track;
        const auto& params = tracks[index];
        auto& mix = trackMix[index];
        mix.bus = params.outputBus.load (std::memory_order_acquire);
        mix.channel = params.outputChannel.load (relaxed);
        // mute is a separate 10 ms fade (renderTrack): the loop runs on silently, in phase
        mix.audible = ! anySolo || params.solo.load (relaxed);
        bool playing = false;
        if (running && ! stopping)
            for (int scene = 0; scene < numScenes && ! playing; ++scene)
            {
                const auto& clip = slot (track, scene);
                playing = (clip.state == ClipState::Playing || clip.state == ClipState::Overdubbing) && clip.length > 0;
            }

        if (! playing || ! mix.audible)
            continue;
        const auto grouped = isMixerBus (mix.bus);
        const auto output = grouped ? busOutputChannels[(size_t) mix.bus] : mix.channel;
        if (output < 0 || output >= kMaxDeviceChannels || offlineStems != nullptr)
            continue;
        // One contribution per playing track on its main hardware pair. A low fader contributes
        // less, and boosting a fader must not turn it back down or trigger the trim with two loops.
        destinations[index] = output;
        if (! params.mute.load (relaxed))
        {
            const auto route = grouped ? busLevel[(size_t) mix.bus] : 1.0f;
            const auto gain = std::min (1.0f, VolumeLaw::clampTrackGain (params.volume.load (relaxed)) * route);
            power[(size_t) output] += gain * gain;
        }
    }

    // Keep the first two loops unchanged. Above that, preserve the power of two independent
    // loops. The existing per-sample gain smoother handles joins, mutes, solo and stops.
    for (auto& sum : power)
        sum = sum > 2.0f ? std::sqrt (2.0f / sum) : 1.0f;
    for (int track = 0; track < numTracks; ++track)
    {
        const auto index = (size_t) track;
        auto& mix = trackMix[index];
        const int output = destinations[index];
        mix.level = output >= 0 ? power[(size_t) output] : 1.0f;
    }
}

void Engine::takeTrackFx (int track, bool wasRunning) noexcept
{
    const auto t = (size_t) track;
    auto& scene = cell (track, soundScene[t]);
    // The FX are read first, the instrument again after them. The message thread stores the
    // instrument before its FX (InstrumentTracks::chooseSlot): FX seen changed here are seen
    // with the instrument's change, however the stores fell around this callback's reads.
    ChainSlot* fxSlots[kHeldFx] { &trackChains[t], &trackInserts[t], &replayInserts[t] };
    InputProcessor* latestFx[kHeldFx] { trackChains[t].current.load (std::memory_order_acquire),
                                        scene.inserts.current.load (std::memory_order_acquire),
                                        scene.replayInserts.current.load (std::memory_order_acquire) };
    const auto* latest = scene.instrument.current.load (std::memory_order_acquire);
    // The instrument has left (taken out; changed for another, which this callback may not
    // have read yet; or one still fading out, replaced inside its fade) and something is
    // still heard through its FX (a ringing note through Live FX, a loop through the replay
    // rack): what went with it is held until both have faded out (renderTrack), so neither
    // steps to the dry sound or to the FX that came after it.
    bool left = liveInstrument ((int) t) == nullptr || latest != liveInstrument ((int) t);
    for (const auto* fading : fadingInstrument[t])
        left = left || fading != nullptr;
    const bool live = liveFxMix[t].current > 0.0f, replay = replayFxMix[t].current > 0.0f;
    const bool leaving = wasRunning && left && (live || replay);
    // An instrument that plays on while its chain or its plugins are replaced: the same, without
    // the replay rack.
    const bool swapping = wasRunning && live && liveInstrument ((int) t) != nullptr;
    const bool faded = ! live && (! fxLeaves[t] || ! replay);
    constexpr size_t kReplay = 2;
    for (size_t k = 0; k < (size_t) kHeldFx; ++k)
    {
        auto& slot = *fxSlots[k];
        auto& held = fxHeld[t][k];
        auto* now = latestFx[k];
        const auto bit = (uint8_t) (1u << k);
        if ((fxHolds[t] & bit) != 0 && (! wasRunning || faded))
        {
            held = nullptr;   // (after a device stop it may be gone)
            fxHolds[t] = (uint8_t) (fxHolds[t] & ~bit);
            fxHeldPublished[t][k].store (nullptr, std::memory_order_release);
        }
        if ((fxHolds[t] & bit) == 0 && now != slot.active
            && ((leaving && slot.active != nullptr) || (k != kReplay && (swapping || (leaving && live)))))
        {
            held = slot.active;
            fxHolds[t] = (uint8_t) (fxHolds[t] | bit);
            fxHeldPublished[t][k].store (held, std::memory_order_release);
        }
        auto* next = (fxHolds[t] & bit) != 0 ? held : now;
        // (a set replaced by one with the same plugins in it: what still rings in them rings out in that one)
        if (wasRunning && k != kReplay && next != slot.active && next != nullptr && slot.active != nullptr)
            next->drain.left = std::max (next->drain.left, slot.active->drain.left);
        slot.active = next;
    }
    fxLeaves[t] = fxHolds[t] != 0 && (fxLeaves[t] || leaving);
}

bool Engine::liveWanted (int t) const noexcept
{
    const auto index = (size_t) t;
    if (appMode() != AppMode::Song || monitorMask[index] != 0 || monLSm[index].current > 0.0f || monRSm[index].current > 0.0f)
        return true;
    for (int s = 0; s < numScenes; ++s)
    {
        const auto& c = slots[index][(size_t) s];
        // (anything pending counts, as in boardWanted)
        if (c.state == ClipState::ArmedRecord || c.state == ClipState::Recording || c.state == ClipState::Overdubbing
            || c.pending != Pending::None || capturing (c))
            return true;
    }
    return false;
}

void Engine::drainTrackFx (int n) noexcept
{
    const auto run = [this, n] (InputProcessor* fx)
    {
        if (fx == nullptr || fx->drain.left <= 0)
            return false;
        if (fx->drain.ranAt == clock)
            return true;   // heard in this chunk, or shared with a scene done already
        float* silent[] { scratchLive[0].data(), scratchLive[1].data() };
        std::fill (silent[0], silent[0] + n, 0.0f);
        std::fill (silent[1], silent[1] + n, 0.0f);
        fx->process (silent, 2, n);
        auto& drain = fx->drain;
        for (int i = 0; i < n; ++i)
            drain.quiet = std::max (std::abs (silent[0][i]), std::abs (silent[1][i])) < kTailSilence ? drain.quiet + 1 : 0;
        drain.left = drain.quiet >= boardQuietSamples ? 0 : drain.left - n;
        drain.ranAt = clock;
        return drain.left > 0;
    };
    for (int t = 0; t < kMaxTracks; ++t)
    {
        // (a set held for its fade may share its plugins with the one that waits for it)
        if (! fxDraining[(size_t) t] || holdsFx ((size_t) t))
            continue;
        bool rings = run (trackChains[(size_t) t].active);
        for (int s = 0; s <= kKeptScene; ++s)
            rings = run (cell (t, s).inserts.current.load (std::memory_order_acquire)) || rings;
        fxDraining[(size_t) t] = rings;
    }
}

FxState Engine::trackFxState (int track) const noexcept
{
    if (const auto* fx = dynamic_cast<const MixerFxStack*> (trackChains[(size_t) track].active))
        return fx->snapshot();
    return {};
}

//==============================================================================
// The input chain (docs/INPUT-FX.md)

bool Engine::recordsBoard (int track) const noexcept
{
    if (liveInstrument (track) != nullptr)
        return false;
    const auto& params = tracks[(size_t) track];
    return TrackInput { params.inputChannel.load (std::memory_order_relaxed), params.stereoInput.load (std::memory_order_relaxed) } == boardInput();
}

bool Engine::boardWanted() const noexcept
{
    // Looper mode: while a track is on the board input, so the amp's leveller and every tail
    // are already settled when a take starts. Multitrack mode: the looper's input is not
    // heard, so only while such a track captures (or waits to), or while its monitor still
    // fades out after the switch to Multitrack (the fade plays the chain's own sound).
    const bool song = appMode() == AppMode::Song;
    for (int t = 0; t < numTracks; ++t)
    {
        if (! slotsInUse().used (t) && ! trackFading (t) && ! (monLSm[(size_t) t].current > 0.0f))
            continue;
        // (a track that just left the board input still reads it while it fades out)
        if (! recordsBoard (t) && trackSource[(size_t) t].kind != InputSource::Kind::Board)
            continue;
        if (! song)
            return true;
        // (a monitor that was on as the mode changed fades out on the chain's sound, not on a
        // cut of it: the chain runs on until that fade is over)
        if (monitorMask[(size_t) t] != 0 || monLSm[(size_t) t].current > 0.0f || monRSm[(size_t) t].current > 0.0f)
            return true;
        for (int s = 0; s < numScenes; ++s)
        {
            const auto& c = slots[(size_t) t][(size_t) s];
            // (anything pending counts: an overdub that starts inside this chunk must find the
            // chain already rendered)
            if (c.state == ClipState::ArmedRecord || c.state == ClipState::Recording || c.state == ClipState::Overdubbing
                || c.pending != Pending::None || c.recEnd > pos || c.dubEnd > pos)
                return true;
        }
    }
    return false;
}

int Engine::boardLatencyNow() const noexcept
{
    int samples = 0;
    // (The chain and plugins that are set, not the ones a change is still fading out of for
    // 5 ms: a take that starts now is heard through these.)
    if (const auto* chain = inputChain.active)
        samples += std::max (0, chain->signalLatencySamples());   // an Amp that is off delays nothing
    if (const auto* plugins = boardInserts())
        samples += std::max (0, plugins->latencySamples());
    return samples;
}

const float* Engine::boardInputPtr() const noexcept
{
    const auto input = boardInput();
    if (const auto* left = inPtr (input.channel))
        return left;
    return input.stereo ? inPtr (input.channel + 1) : nullptr;
}

void Engine::takeBoardPath (const BoardPath& next) noexcept
{
    boardPath = next;
    boardPathValid = true;
    boardPublished[0].store (next.chain, std::memory_order_release);
    boardPublished[1].store (next.inserts, std::memory_order_release);
}

void Engine::renderBoardInput (int off, int n) noexcept
{
    boardValid = false;
    const bool wanted = boardWanted();
    const auto trimTarget = mixerGain (boardTrimTarget.load (std::memory_order_relaxed), 4.0f);
    const BoardPath next { boardInput(), inputChain.active, boardInserts() };
    if (! wanted)
    {
        // Nothing is heard or recorded through it. The chain it last ran still runs on with its
        // input closed until its delay and reverb have rung out, so that nothing of them is
        // left in it to sound in the next take. Then it rests.
        if (boardPathValid && next == boardPath && boardDrainLeft > 0)
        {
            boardFeedTarget = 0.0f;
            renderBoardPiece (off, 0, n, 1.0f, trimTarget);
            for (int i = 0; i < n; ++i)
                boardQuiet = std::max (std::abs (scratchBoard[0][(size_t) i]), std::abs (scratchBoard[1][(size_t) i])) < kTailSilence
                                 ? boardQuiet + 1 : 0;
            boardDrainLeft = boardQuiet >= boardQuietSamples ? 0 : boardDrainLeft - n;
            return;
        }
        boardTrimSm.current = trimTarget;
        takeBoardPath (next);
        // (it comes back on a fade, at its input and at its output)
        boardDuck.current = 0.0f;
        boardFeed.current = 0.0f;
        boardDuckHold = 0;
        boardDrainLeft = 0;
        return;
    }
    if (! boardPathValid)
    {
        takeBoardPath (next);
        boardDuck.current = 1.0f;
        boardFeed.current = 1.0f;
        boardDuckHold = 0;
    }
    boardFeedTarget = 1.0f;
    boardDrainLeft = boardDrainSamples;
    boardQuiet = 0;

    // In pieces: up to the sample where the old path has faded out, then on with the new one.
    for (int done = 0; done < n;)
    {
        // a new socket, chain or plugin set is taken at silence
        if (! (next == boardPath) && boardDuck.current == 0.0f)
        {
            takeBoardPath (next);
            boardDuckHold = boardLatencyNow();   // (what it first puts out, its latency long, is not its sound yet)
        }
        const auto duckTarget = next == boardPath ? 1.0f : 0.0f;
        auto length = n - done;
        if (duckTarget == 0.0f)
        {
            int left = 0;
            for (auto g = boardDuck.current; g > 0.0f && left < length; ++left)
                g -= declickStep;
            length = std::max (1, left);
        }
        renderBoardPiece (off + done, done, length, duckTarget, trimTarget);
        done += length;
    }
    boardValid = true;
}

void Engine::renderBoardPiece (int off, int at, int n, float duckTarget, float trimTarget) noexcept
{
    // board input -> trim -> volume pedal -> the chain and its plugins. A mono input feeds
    // both channels, so stereo effects (chorus, room, reverb) keep their width.
    const auto input = boardPath.input;
    const float* inL = inPtr (input.channel);
    const float* inR = input.stereo ? inPtr (input.channel + 1) : nullptr;
    float* board[] { scratchBoard[0].data() + at, scratchBoard[1].data() + at };
    // The dip is on both sides of the chain: its output (the old chain's last sound, the new
    // one's first) and its input, so a delay never repeats the change as a jump later on.
    auto* duck = scratchDuck.data();
    const bool ducking = boardDuck.current != 1.0f || duckTarget != 1.0f;
    if (ducking)
        for (int i = 0; i < n; ++i)
        {
            if (boardDuckHold > 0 && boardDuck.current == 0.0f && duckTarget > 0.0f)
            {
                --boardDuckHold;
                duck[i] = 0.0f;
                continue;
            }
            duck[i] = boardDuck.next (duckTarget, declickStep);
        }
    const auto* pedal = scratchPedal.data() + at;
    // The guitar's level before the pedal keys the chain's amp gate: a swell or a pedal left
    // part way down must not close it on a ringing note.
    auto* gateKey = scratchGateKey.data() + at;
    for (int i = 0; i < n; ++i)
    {
        const auto gain = boardTrimSm.next (trimTarget, smoothCoeff);
        const auto l = inL != nullptr ? inL[off + i] * gain : 0.0f;
        const auto r = input.stereo ? (inR != nullptr ? inR[off + i] * gain : 0.0f) : l;
        board[0][i] = l * pedal[i];
        board[1][i] = r * pedal[i];
        gateKey[i] = std::max (std::abs (l), std::abs (r));
    }
    if (ducking)
        for (int i = 0; i < n; ++i)
        {
            board[0][i] *= duck[i];
            board[1][i] *= duck[i];
        }
    // (its input alone: closed while it rings out unheard, opened again when it is wanted)
    if (boardFeed.current != 1.0f || boardFeedTarget != 1.0f)
        for (int i = 0; i < n; ++i)
        {
            const auto g = boardFeed.next (boardFeedTarget, declickStep);
            board[0][i] *= g;
            board[1][i] *= g;
        }
    auto* chain = boardPath.chain;
    auto* plugins = boardPath.inserts;
    if (chain != nullptr)
        chain->setGateKey (gateKey);
    runFx (chain, plugins, board, 2, n);
    if (ducking)
        for (int i = 0; i < n; ++i)
        {
            board[0][i] *= duck[i];
            board[1][i] *= duck[i];
        }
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

void Engine::renderReplayFx (int track, int /*scene*/, const FxAutomation* automation,
                             float* left, float* right, int n) noexcept
{
    auto* replay = static_cast<MixerFxPlayback*> (replayChains[(size_t) track].active);
    if (replay == nullptr)
        return;

    auto* plugins = activeInserts (replayInserts[(size_t) track]);
    const auto renderPart = [replay, plugins, left, right] (int start, int end)
    {
        float* channels[] { left + start, right + start };
        replay->processWithInserts (channels, 2, end - start, plugins);
    };

    if (automation == nullptr || automation->count == 0)
    {
        replay->setState (trackFxState (track));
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
    const auto vol = VolumeLaw::clampTrackGain (tp.volume.load (std::memory_order_relaxed));
    const auto pan = tp.pan.load (std::memory_order_relaxed);
    const auto targetL = mix.audible ? vol * std::min (1.0f, 1.0f - pan) : 0.0f;
    const auto targetR = mix.audible ? vol * std::min (1.0f, 1.0f + pan) : 0.0f;

    auto* const liveNow = liveInstrument (t);
    // a track a keyboard records: silent until the keys' instrument is in (its take becomes the
    // instrument's)
    if (keysWait[index] && liveNow != nullptr)
    {
        keysWait[index] = false;
        adoptKeysInstrument (t);
    }
    // What the track reads: its instrument, the input chain's output (its input is the board
    // input: the one the chain is on, or the one it is still fading out of) or a device input.
    // A change is taken at silence: the old input fades out, the new one fades in.
    auto& source = trackSource[index];
    auto& sourceGain = trackSourceGain[index];
    bool fresh = false;   // an instrument has just been put in
    const TrackInput own { tp.inputChannel.load (std::memory_order_relaxed), tp.stereoInput.load (std::memory_order_relaxed) };
    const auto wanted = liveNow != nullptr ? InputSource { InputSource::Kind::Keys, -1, true }
                        : keysWait[index] ? InputSource {}   // (None: silence, and the instrument comes in at once)
                        : own == boardInput() || (boardPathValid && own == boardPath.input) ? InputSource { InputSource::Kind::Board, -1, false }
                        : InputSource { InputSource::Kind::Direct, own.channel, own.stereo };
    if (! (wanted == source))
    {
        // An instrument taken out fades out on its own (kInstrumentFadeSeconds) while the input
        // fades in; one put in waits until the input has faded out, then starts on its own attack.
        const bool first = source.kind == InputSource::Kind::None;
        if (first || source.kind == InputSource::Kind::Keys || sourceGain.current == 0.0f)
        {
            source = wanted;
            sourceGain.current = first || wanted.kind == InputSource::Kind::Keys ? 1.0f : 0.0f;
            fresh = wanted.kind == InputSource::Kind::Keys;
            // An instrument put in sounds through its FX from its first sample (it starts from
            // silence: no dry attack). (Its predecessor's FX still fading out finish first, and
            // FX that ring right now, unheard, fade in.)
            if ((first || fresh) && ! holdsFx (index))
            {
                bool rings = false;
                for (const auto* fx : { trackChains[index].active, trackInserts[index].active })
                    rings = rings || (fxDraining[index] && fx != nullptr && fx->drain.left > 0 && fx->drain.quiet == 0);
                liveFxMix[index].current = fresh && ! rings && tp.liveFx.load (std::memory_order_relaxed) && liveWanted (t) ? 1.0f : 0.0f;
            }
        }
    }
    const auto sourceTarget = wanted == source ? 1.0f : 0.0f;
    auto* const instrument = source.kind == InputSource::Kind::Keys ? liveNow : nullptr;
    const auto inCh = source.kind == InputSource::Kind::Direct ? source.channel : -1;
    const auto stereoIn = instrument != nullptr || (source.kind == InputSource::Kind::Direct && source.stereo);
    const float* inL = inPtr (inCh);
    const float* inR = stereoIn ? inPtr (inCh + 1) : nullptr;
    // A replaced or removed instrument fades out over kInstrumentFadeSeconds (never cut).
    const float* fadeL = nullptr;
    const float* fadeR = nullptr;
    // (one replaced again inside that time fades on beside the one that replaced it)
    for (size_t k = 0; k < fadingInstrument[index].size(); ++k)
    {
        auto* fading = fadingInstrument[index][k];
        if (fading == nullptr)
            continue;
        float* out[] { scratchFading[0].data(), scratchFading[1].data() };
        float* sum[] { scratchFaded[0].data(), scratchFaded[1].data() };
        fading->process (out, 2, n);
        if (fadeL == nullptr)
        {
            std::fill (sum[0], sum[0] + n, 0.0f);
            std::fill (sum[1], sum[1] + n, 0.0f);
        }
        auto& left = instrumentFadeLeft[index][k];
        auto& on = fadingOnGain[index][k];
        const auto onTarget = fadingOnTarget[index][k];
        for (int i = 0; i < n && left > 0; ++i)
        {
            const auto g = (float) left-- / (float) (instrumentFadeTotal + 1) * on.next (onTarget, declickStep);
            sum[0][i] += out[0][i] * g;
            sum[1][i] += out[1][i] * g;
        }
        fadeL = sum[0];
        fadeR = sum[1];
        if (left <= 0)
        {
            fading->panic();   // it may play again in another scene: a key held as it left never hangs
            fadingInstrument[index][k] = nullptr;
            fadingPublished[index][k].store (nullptr, std::memory_order_release);
        }
    }
    // An instrument just lost was heard (and recorded) at the track's input trim: its fade-out
    // keeps that level once the track reads its input (with an instrument it is trimmed below).
    if (fadeL != nullptr && instrument == nullptr && fadeTrim[index] != 1.0f)
        for (int i = 0; i < n; ++i)
        {
            scratchFaded[0][(size_t) i] *= fadeTrim[index];
            scratchFaded[1][(size_t) i] *= fadeTrim[index];
        }
    if (instrument != nullptr)
    {
        // a note-on reached it since the last chunk: it sounds from this chunk's first sample
        if (const auto ons = instrument->noteOnCount(); instrument != noteOnsOf[index] || ons != noteOnsSeen[index])
        {
            lastNoteOnPos[index] = pos;
            noteOnsOf[index] = instrument;
            noteOnsSeen[index] = ons;
        }
        // the instrument renders straight into the track input (stereo), then the same
        // trim / record / monitor / FX path as an audio input
        float* rendered[] { scratchInstrument[0].data(), scratchInstrument[1].data() };
        instrument->process (rendered, 2, n);
        // the slot's On switch: silent, voices kept, ramped over kLoopDeclickSeconds
        auto& on = instrumentOnGain[index];
        const auto onTarget = tp.instrumentOn.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
        instrumentOnTarget[index] = onTarget;   // (a fade-out of it, if it leaves, follows this)
        if (on.current != 1.0f || onTarget != 1.0f)
            for (int i = 0; i < n; ++i)
            {
                const auto g = on.next (onTarget, declickStep);
                rendered[0][i] *= g;
                rendered[1][i] *= g;
            }
        if (fadeL != nullptr)
            for (int i = 0; i < n; ++i)
            {
                rendered[0][i] += fadeL[i];
                rendered[1][i] += fadeR[i];
            }
        inL = rendered[0];
        inR = rendered[1];
    }
    const int readOff = instrument != nullptr ? 0 : off;
    // the FX switches are the instrument's: an audio track has no chain, no replay rack
    const bool liveFx = instrument != nullptr && tp.liveFx.load (std::memory_order_relaxed);
    const bool replayFx = instrument != nullptr && tp.replayFx.load (std::memory_order_relaxed);
    const bool replayChanges = tp.replayFxChanges.load (std::memory_order_relaxed);
    // A track on the board input takes the input chain's output (stereo, trimmed and pedalled
    // before the chain): that is what it monitors and what it records.
    const bool board = boardValid && source.kind == InputSource::Kind::Board;

    // 1. input -> trim -> scratch: what the track records
    float* x0 = scratchIn[0].data();
    float* x1 = scratchIn[1].data();
    auto& trim = inputTrimSm[index];
    const auto trimTarget = mixerGain (tp.inputTrim.load (std::memory_order_relaxed), 4.0f);
    auto& inputPeak = inputPeaks[index];
    if (board)
    {
        trim.current = trimTarget;   // the board input has its own trim, before the chain
        std::copy_n (scratchBoard[0].data(), n, x0);
        std::copy_n (scratchBoard[1].data(), n, x1);
        for (int i = 0; i < n; ++i)
            inputPeak.observe (x0[i], x1[i]);
    }
    else
    {
        for (int i = 0; i < n; ++i)
        {
            const auto gain = trim.next (trimTarget, smoothCoeff);
            x0[i] = inL != nullptr ? inL[readOff + i] * gain : 0.0f;
            x1[i] = stereoIn ? (inR != nullptr ? inR[readOff + i] * gain : 0.0f) : x0[i];
            inputPeak.observe (x0[i], x1[i]);
        }
        if (instrument != nullptr)
            fadeTrim[index] = trim.current;
    }

    if (sourceGain.current != 1.0f || sourceTarget != 1.0f)
        for (int i = 0; i < n; ++i)
        {
            const auto g = sourceGain.next (sourceTarget, declickStep);
            x0[i] *= g;
            x1[i] *= g;
        }

    // The instrument's own FX and its performance pan are part of what it plays: from here on x0 /
    // x1 are the instrument as it is heard, and the monitor, the take, an overdub and a tail all
    // take that. (An audio track has none: it is heard as it is recorded.) The FX fade in and out
    // (liveFxMix): switched, replaced, or the instrument taken out, what sounded through them goes
    // over to the dry sound, never on a step. What goes into them fades the same way, so they start
    // again from silence (an echo never resumes on a step). They run with MON off too: what is
    // recorded does not depend on it. An instrument taken out goes on through them while they fade;
    // its fade-out and what they still make of it are the signal `gone`, at the pan it was heard at.
    auto& fxMix = liveFxMix[index];
    const auto fxTarget = liveFx && ! holdsFx (index) && liveWanted (t) ? 1.0f : 0.0f;
    auto* liveChain = trackChains[index].active;
    auto* livePlugins = activeInserts (trackInserts[index]);
    const bool runLive = (liveChain != nullptr || livePlugins != nullptr) && (fxTarget > 0.0f || fxMix.current > 0.0f);
    const bool gone = instrument == nullptr && (fadeL != nullptr || runLive);
    float* gone0 = scratchGone[0].data();
    float* gone1 = scratchGone[1].data();
    if (gone)
    {
        if (fadeL != nullptr)
        {
            std::copy_n (fadeL, n, gone0);
            std::copy_n (fadeR, n, gone1);
        }
        else
        {
            std::fill (gone0, gone0 + n, 0.0f);
            std::fill (gone1, gone1 + n, 0.0f);
        }
    }
    if (! runLive)
    {
        fxMix.current = fxTarget;   // (nothing sounds through them)
    }
    else
    {
        float* live[] { scratchLive[0].data(), scratchLive[1].data() };
        float* sound[] { gone ? gone0 : x0, gone ? gone1 : x1 };
        std::copy_n (sound[0], n, live[0]);
        std::copy_n (sound[1], n, live[1]);
        const bool crossfade = fxMix.current != 1.0f || fxTarget != 1.0f;
        auto* mixAt = scratchFxMix.data();
        if (crossfade)
            for (int i = 0; i < n; ++i)
            {
                mixAt[i] = fxMix.next (fxTarget, declickStep);
                live[0][i] *= mixAt[i];
                live[1][i] *= mixAt[i];
            }
        runFx (liveChain, livePlugins, live, 2, n);
        for (auto* fx : { liveChain, static_cast<InputProcessor*> (livePlugins) })
            if (fx != nullptr)
                fx->drain = { boardDrainSamples, 0, clock };
        fxDraining[index] = true;
        if (crossfade)
            for (int i = 0; i < n; ++i)
            {
                const auto g = mixAt[i];
                sound[0][i] = sound[0][i] * (1.0f - g) + live[0][i] * g;
                sound[1][i] = sound[1][i] * (1.0f - g) + live[1][i] * g;
            }
        else
            for (int channel = 0; channel < 2; ++channel)
                std::copy_n (live[channel], n, sound[channel]);
    }
    {
        auto& panL = playPanL[index];
        auto& panR = playPanR[index];
        const auto place = tp.playPan.load (std::memory_order_relaxed);
        const auto panTargetL = playPanGain (place, -1.0f), panTargetR = playPanGain (place, 1.0f);
        auto& fadePan = fadePans[index];
        if (instrument != nullptr)
        {
            // One instrument replaced by another (a scene launched) starts at its own pan. The one
            // that fades out stays where it was: both came through the same FX, so its dry fade-out
            // is moved back there, and what the FX made of it is let go as after a device restart
            // (the bridge below).
            const bool moves = panL.current != panTargetL || panR.current != panTargetR;
            if (panReseeds[index] && ! fresh && fadeL != nullptr && moves)
            {
                fadePan = { panL.current, panR.current, true };
                inputBridges[index].armed = true;
                inputBridges[index].left = declickSamples;
            }
            if ((fresh && fadeL == nullptr) || (panReseeds[index] && ! fresh))
            {
                panL.current = panTargetL;
                panR.current = panTargetR;
            }
            panReseeds[index] = false;
            fadePan.apart = fadePan.apart && fadeL != nullptr;
            if (fadePan.apart)
                for (int i = 0; i < n; ++i)
                {
                    const auto l = panL.next (panTargetL, smoothCoeff), rt = panR.next (panTargetR, smoothCoeff);
                    x0[i] = x0[i] * l + fadeL[i] * fadeTrim[index] * (fadePan.left - l);
                    x1[i] = x1[i] * rt + fadeR[i] * fadeTrim[index] * (fadePan.right - rt);
                }
            else if (panL.current != 1.0f || panR.current != 1.0f || panTargetL != 1.0f || panTargetR != 1.0f)
                for (int i = 0; i < n; ++i)
                {
                    x0[i] *= panL.next (panTargetL, smoothCoeff);
                    x1[i] *= panR.next (panTargetR, smoothCoeff);
                }
        }
        else if (gone)
        {
            for (int i = 0; i < n; ++i)
            {
                gone0[i] *= panL.current;
                gone1[i] *= panR.current;
            }
        }
    }

    // An instrument taken out while its track records: what is being recorded (a take, an
    // overdub, the end of either) takes the instrument's fade-out, not a cut. A take started
    // after it was taken out records the input only.
    bool fadeRecorded = false;
    if (gone && fadeIntoCapture[index])
    {
        for (int s = 0; s < kMaxScenes && ! fadeRecorded; ++s)
            fadeRecorded = capturing (slot (t, s));
        if (fadeRecorded)
            for (int i = 0; i < n; ++i)
            {
                x0[i] += gone0[i];
                x1[i] += gone1[i];
            }
    }

    // The device stopped and started again while this track recorded (prepare), or its instrument
    // was replaced by one at another pan: what arrives now does not continue what arrived last. The
    // difference is let go over 5 ms, so whatever is being recorded (a take, its end, an overdub, a
    // tail) runs over the gap without a jump.
    if (auto& bridge = inputBridges[index]; bridge.left > 0)
    {
        if (bridge.armed)
        {
            bridge.armed = false;
            bridge.d0 = bridge.last0 - x0[0];
            bridge.d1 = bridge.last1 - x1[0];
        }
        for (int i = 0; i < n && bridge.left > 0; ++i, --bridge.left)
        {
            const auto g = (float) bridge.left / (float) (declickSamples + 1);
            x0[i] += bridge.d0 * g;
            x1[i] += bridge.d1 * g;
        }
    }
    inputBridges[index].last0 = x0[n - 1];
    inputBridges[index].last1 = x1[n - 1];

    findMidiGaps (t, x0, x1, n, instrument != nullptr);

    // 2. The looper captures that input and collects playback.
    float* b0 = scratchBus[0].data();
    float* b1 = scratchBus[1].data();
    std::fill (b0, b0 + n, 0.0f);
    std::fill (b1, b1 + n, 0.0f);
    int playingScene = -1;
    int playingCount = 0;
    bool fadingIn = false;
    bool continuing = false;

    // Click-free loop edges (kLoopDeclickSeconds). A slot that played last
    // chunk and does not continue seamlessly now (stopped, cleared, a scene switch, undo, an
    // installed fold or compaction, a re-anchor) fades out from where it would have gone on,
    // while what plays now fades in: a crossfade, never a jump.
    const bool instrumentTrack = instrument != nullptr;
    auto& tails = loopTails[index];
    for (int s = 0; s < kMaxScenes; ++s)
    {
        auto& c = slot (t, s);
        auto& trace = loopTraces[index][(size_t) s];
        const bool playNow = running && ! stopping && s < numScenes && c.audio != nullptr && c.length > 0
                             && (c.state == ClipState::Playing || c.state == ClipState::Overdubbing);
        bool continues = false;
        if (playNow && trace.audio != nullptr && (c.audio == trace.audio || c.regionFadeFrom == trace.audio))
        {
            int64_t first = 0;
            if (c.exactLen > 0.0 && c.fractional())
            {
                LoopCursor probe;
                initCursor (c, pos, probe);
                first = cursorIndex (c, probe, pos);
            }
            else
            {
                first = wrapIndex (pos - c.anchor, c.length);
            }
            auto d = std::abs (first - trace.next) % c.length;
            d = std::min (d, c.length - d);
            // (a fractional loop may step two samples at its seam; a halved loop that played in
            // the half that is gone jumps)
            continues = d <= 1 && trace.length == c.length;
            continuing = continuing || continues;
        }
        if (trace.audio != nullptr && ! continues)
        {
            if (trace.length > 0)
            {
                auto* tail = &tails[0];
                for (auto& candidate : tails)
                    if (candidate.left < tail->left)
                        tail = &candidate;   // a free one, else the one nearest its end
                *tail = { trace.audio, trace.channels, s, declickSamples, trace.length,
                          trace.next % trace.length, trace.gain * trace.fadeIn, trace.fold };
            }
            trace.audio = nullptr;
        }
        if (playNow && trace.audio == nullptr)
            trace.fadeIn = 0.0f;
    }

    // Loops that stopped or jumped fade out (kLoopDeclickSeconds), whether or not the transport
    // still runs. Before anything is captured in this chunk: a loop stopped while it is
    // overdubbed fades out as it played, without what the overdub's end writes to it now.
    struct { int64_t index = 0; int left = 0; } tailWas[kLoopTails];
    for (size_t k = 0; k < tails.size(); ++k)
    {
        auto& tail = tails[k];
        if (tail.left <= 0)
            continue;
        tailWas[k] = { tail.index, tail.left };
        const float* a0 = tail.audio->channel (0);
        const float* a1 = tail.channels > 1 ? tail.audio->channel (1) : a0;
        for (int i = 0; i < n && tail.left > 0; ++i)
        {
            // the complement of the fade-in of what plays now (declickStep a sample): a buffer
            // replaced by one with the same audio (compaction, an installed fold) keeps its level
            const auto g = tail.gain * (float) (tail.left - 1) / (float) declickSamples;
            auto v0 = a0[tail.index];
            auto v1 = a1[tail.index];
            if (tail.index < tail.fold.end)
            {
                const auto over = tail.fold.gain (tail.index);
                v0 += a0[tail.fold.from + tail.index] * over;
                v1 += a1[tail.fold.from + tail.index] * over;
            }
            b0[i] += v0 * g;
            b1[i] += v1 * g;
            if (++tail.index >= tail.length)
                tail.index = 0;
            --tail.left;
        }
    }

    if (running)
    {
        const auto* fb = scratchFeedback.data();
        // a knob, the pan or an effect moved after the close: not a part of what the take ends on
        bool rings = false;
        for (int s = 0; s < numScenes && ! rings; ++s)
            rings = slot (t, s).tailOpen() && slot (t, s).tailEnd > pos;
        const bool soundMoved = rings && ! (tailSoundNow (t) == tailSounds[index]);
        for (int s = 0; s < numScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.audio == nullptr)
                continue;

            if (c.state == ClipState::Recording && c.capturingFx)
            {
                const auto recordedSample = std::max (pos, c.recStart) - c.recLatency - c.anchor;
                captureTrackFx (c, recordedSample, liveFx ? trackFxState (t) : FxState {});
            }

            const bool playing = ! stopping && (c.state == ClipState::Playing || c.state == ClipState::Overdubbing)
                                  && c.length > 0;
            if (playing)
            {
                playingScene = s;
                ++playingCount;
            }
            if (c.regionFadeLeft > 0 && (! playing || clock >= c.regionFadeUntil))
            {
                c.regionFadeLeft = 0;   // stopped (or a stale fade): the replaced audio is gone soon
                c.regionFadeFrom = nullptr;
            }

            // instrument tail: decided once every note-on before its first sample is known, then
            // ended by a new note (it sounds from this chunk's first sample), a change of the sound
            // or a stop (process() ends a chunk there: earliestPending)
            if (soundMoved && c.tailOpen() && ! c.tailDecided)
                c.tailBarred = true;
            if ((c.wrapDeferred || (c.tailOpen() && ! c.tailDecided)) && c.tailFrom <= pos)
                decideTail (c, t, s, instrument);
            if (c.tailOpen() && c.tailDecided && c.tailEnd > pos
                 && (! playing || instrument == nullptr || instrument != c.tailInstrument
                     || (c.tailFadeOut == 0 && (soundMoved || instrument->noteOnCount() != c.tailNotes))))
                endTail (c, std::max (pos, c.tailFrom), true);
            // (a tail fading out under an overdub that began over it runs to its end after a stop,
            // like the overdub's own fade: endTail)
            const bool tailOn = (playing || (c.tailFadeOut > 0 && c.tailEnd != kForever))
                                && c.tailOpen() && c.tailDecided && c.tailEnd > pos && c.tailFrom < pos + n;
            // (after the tail's decision: with no tail, the capture window stays open for its fade)
            const bool rec = c.recEnd > pos && c.recStart < pos + n;
            const bool dub = c.length > 0 && c.dubEnd > pos && c.dubStart < pos + n;

            if (! playing && ! rec && ! dub && ! tailOn)
                continue;

            float* a0 = c.audio->channel (0);
            float* a1 = c.channels > 1 ? c.audio->channel (1) : nullptr;
            // a one-channel clip takes a stereo sound (the input chain's output, an instrument) as
            // its mono sum
            const bool foldMono = a1 == nullptr && (board || instrument != nullptr || fadeRecorded);
            const bool haveUndo = c.undo != nullptr && c.undo->capacity >= c.length && c.undo->numChannels >= c.channels;
            float* u0 = haveUndo ? c.undo->channel (0) : nullptr;
            float* u1 = (haveUndo && c.channels > 1) ? c.undo->channel (1) : nullptr;
            // an overshoot close keeps its latency tail past the end, for the fold
            const auto recLimit = c.length > 0 ? std::min (c.length + (c.wrapPending ? c.wrapLen : 0), c.audio->capacity)
                                               : c.audio->capacity;
            const bool fractional = c.length > 0 && c.exactLen > 0.0 && c.fractional();
            LoopCursor playCur, dubCur, tailCur;
            if (fractional)
            {
                initCursor (c, pos, playCur);
                initCursor (c, pos - c.dubLatency, dubCur);
                if (tailOn)
                    initCursor (c, pos - c.tailLatency, tailCur);
            }
            bool wrote = false;
            auto averageLevel = c.averageLevel();
            auto& trace = loopTraces[index][(size_t) s];
            auto fadeIn = trace.fadeIn;
            int64_t lastIdx = -1;
            const bool dubFades = ! c.dubSmooth;
            // a late close: the overshoot is folded into the loop start once it has all arrived
            // (serviceWrap). Until that buffer is installed the loop start plays it from past the
            // loop end, as the fold will have it: the first wrap never waits for the message thread.
            const auto fold = pendingFold (c);

            for (int i = 0; i < n; ++i)
            {
                const auto p = pos + i;
                const auto in0 = foldMono ? 0.5f * (x0[i] + x1[i]) : x0[i];
                const auto in1 = x1[i];

                if (playing)
                {
                    const auto idx = fractional ? cursorIndex (c, playCur, p) : wrapIndex (p - c.anchor, c.length);
                    scratchReplayPhase[(size_t) i] = idx;   // replay automation and the frozen render
                    const auto gain = c.playbackGain.next (averageLevel, smoothCoeff);
                    auto v0 = a0[idx];
                    auto v1 = a1 != nullptr ? a1[idx] : v0;
                    if (idx < fold.end)
                    {
                        const auto g = fold.gain (idx);
                        v0 += a0[fold.from + idx] * g;
                        v1 += (a1 != nullptr ? a1[fold.from + idx] : a0[fold.from + idx]) * g;
                    }
                    if (c.regionFadeLeft > 0)
                    {
                        // loop-region edit: crossfade from the replaced audio (click-free swap)
                        const auto* from = c.regionFadeFrom;
                        const auto oi = wrapIndex (p - c.anchor, c.regionFadeLength);
                        const auto o0 = from->channel (0)[oi];
                        const auto o1 = c.regionFadeChannels > 1 ? from->channel (1)[oi] : o0;
                        const auto w = (float) c.regionFadeLeft / (float) c.regionFadeTotal;
                        v0 += (o0 - v0) * w;
                        v1 += (o1 - v1) * w;
                        if (--c.regionFadeLeft == 0)
                            c.regionFadeFrom = nullptr;
                    }
                    if (fadeIn < 1.0f)
                        fadeIn = std::min (1.0f, fadeIn + declickStep);
                    b0[i] += v0 * gain * fadeIn;
                    b1[i] += v1 * gain * fadeIn;
                    lastIdx = idx;
                }

                if (rec && p >= c.recStart && p < c.recEnd)
                {
                    const auto w = p - c.recLatency - c.anchor;
                    if (w >= 0)
                    {
                        // a take fades in: a sound already there at the press (a held note, a
                        // ringing chord, a reverb) starts the loop's audio smoothly, never on a jump
                        auto g = 1.0f;
                        if (p - c.recStart < declickSamples)
                            g = (float) (p - c.recStart + 1) / (float) (declickSamples + 1);
                        auto v0 = in0 * g;
                        auto v1 = in1 * g;
                        if (const auto k = w - c.seamAt; c.seamFold > 0 && c.length > 0 && k >= 0 && k < c.seamFold)
                        {
                            // the take's end: what arrives just past the loop end fades out into
                            // the loop start (the complement of the fade-in there)
                            const auto out = (float) (c.seamFold - k) / (float) (c.seamFold + 1);
                            if (w < c.length)
                            {
                                // (a take that ends inside its loop: the fade is its end, in place)
                                v0 *= out;
                                v1 *= out;
                            }
                            else
                            {
                                a0[w - c.length] += v0 * out;
                                if (a1 != nullptr) a1[w - c.length] += v1 * out;
                                v0 *= 1.0f - out;
                                v1 *= 1.0f - out;
                                wrote = true;
                            }
                        }
                        if (w < recLimit)
                        {
                            a0[w] = v0;
                            if (a1 != nullptr) a1[w] = v1;
                            if (c.wrapDeferred && c.length > 0 && w >= c.length)
                                pushTail (t, c, w, in0 * g, in1 * g);   // the overshoot may become the tail
                            wrote = true;
                        }
                    }
                }
                // (not "else": the first samples of an overdub started at the close are added
                // where the take's end is folded in, fading in as that fades out)
                const bool recNow = rec && p >= c.recStart && p < c.recEnd;
                if (! recNow && tailOn && p >= c.tailFrom && p < c.tailEnd)
                {
                    // the instrument rings on into the loop start, added at its loop index. Under
                    // an overdub that has just started it fades out as the overdub fades in (the
                    // overdub goes on recording the same sound, and its undo keeps this fade).
                    const auto w = fractional ? cursorIndex (c, tailCur, p - c.tailLatency)
                                              : wrapIndex (p - c.tailLatency - c.anchor, c.length);
                    // (a loop that is no whole number of samples long plays its last sample twice
                    // in some rounds, or leaves it out: it is written once in each round all the same)
                    const auto writes = fractional ? roundWrites (c, tailCur, p - c.tailLatency) : 1;
                    auto g = 1.0f;
                    if (c.tailFadeOut > 0 && c.tailEnd - p <= c.tailFadeOut)
                        g = (float) (c.tailEnd - p) / (float) (c.tailFadeOut + 1);
                    // (the tail of an overdub ended inside its fade-in goes on rising from there)
                    if (c.tailLayer && dubFades && p - c.dubFadeFrom < declickSamples)
                        g *= (float) (std::max<int64_t> (0, p - c.dubFadeFrom) + 1) / (float) (declickSamples + 1);
                    for (int k = 0; k < writes; ++k)
                    {
                        const auto at = k == 0 ? w : c.length - 1;
                        if (c.tailLayer && c.layerWritten < c.length)
                        {
                            if (u0 != nullptr) u0[at] = a0[at];   // part of the overdub's layer (undo)
                            if (u1 != nullptr) u1[at] = a1[at];
                            ++c.layerWritten;
                        }
                        a0[at] += in0 * g;
                        if (a1 != nullptr) a1[at] += in1 * g;
                        pushTail (t, c, at, in0 * g, in1 * g);
                        wrote = true;
                    }
                    const auto level = std::max (std::abs (x0[i]), std::abs (x1[i]));
                    c.tailQuiet = level < kTailSilence ? c.tailQuiet + 1 : 0;
                    if (c.tailFadeOut == 0 && (++c.tailWritten >= c.tailMax || c.tailQuiet >= c.tailQuietMax))
                        endTail (c, p + 1, true);
                }
                if (dub && p >= c.dubStart && p < c.dubEnd)
                {
                    const auto first = fractional ? cursorIndex (c, dubCur, p - c.dubLatency)
                                                  : wrapIndex (p - c.dubLatency - c.anchor, c.length);
                    const auto writes = fractional ? roundWrites (c, dubCur, p - c.dubLatency) : 1;
                    // an overdub fades in (unless it continues a tail) and out, and the feedback on
                    // the layers under it with it: the layer has no hard edge in the loop
                    auto g = 1.0f;
                    if (dubFades && p - c.dubFadeFrom < declickSamples)
                        g = (float) (std::max<int64_t> (0, p - c.dubFadeFrom) + 1) / (float) (declickSamples + 1);
                    if (c.dubFadeOut > 0 && c.dubEnd - p <= c.dubFadeOut)
                        g *= (float) (c.dubEnd - p) / (float) (c.dubFadeOut + 1);
                    const auto keep = 1.0f + (fb[i] - 1.0f) * g;
                    for (int k = 0; k < writes; ++k)
                    {
                        const auto w = k == 0 ? first : c.length - 1;
                        auto& tentative = tentativeDubs[(size_t) t];
                        if (tentative.slot == &c)
                        {
                            // a hold may still take this overdub back: keep what it overwrites
                            if (tentative.count < tentative.saved.size())
                                tentative.saved[tentative.count++] = { w, a0[w], a1 ? a1[w] : 0.0f,
                                                                      u0 ? u0[w] : 0.0f, u1 ? u1[w] : 0.0f };
                            else
                                tentative.slot = nullptr;
                        }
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
                        a0[w] = a0[w] * keep + in0 * g;
                        if (a1 != nullptr) a1[w] = a1[w] * keep + in1 * g;
                        wrote = true;
                        c.canUndo = u0 != nullptr;
                        c.canRedo = false;
                    }
                }
            }

            if (playing)
            {
                trace.audio = c.audio;
                trace.channels = std::min (c.channels, c.audio->numChannels);
                trace.length = c.length;
                trace.next = lastIdx + 1 >= c.length ? 0 : lastIdx + 1;
                trace.gain = c.playbackGain.current;
                trace.fadeIn = fadeIn;
                trace.fold = fold;
                fadingIn = fadingIn || fadeIn < 1.0f;
            }
            if (wrote)
                ++c.gen;
        }
    }

    // (the loops that stopped or jumped were mixed in above: which of them sounded)
    int tailScene = -1;
    const ClipBuffer* tailAudio = nullptr;
    bool tailsSounding = false;
    for (size_t k = 0; k < tails.size(); ++k)
    {
        const auto& tail = tails[k];
        if (tailWas[k].left <= 0)
            continue;
        if (! tailsSounding && playingScene < 0)
            std::fill (scratchReplayPhase.begin(), scratchReplayPhase.begin() + n, 0);
        tailsSounding = true;
        tailScene = tail.scene;
        tailAudio = tail.audio;
        if (playingScene < 0)
            for (int i = 0; i < n && i < tailWas[k].left; ++i)
                scratchReplayPhase[(size_t) i] = (tailWas[k].index + i) % tail.length;
    }
    loopFading[index] = tailsSounding || fadingIn;

    // Start a fresh loop at its compensated level. A stop or a quick restart still
    // mixes the outgoing clip through the same gain, so smooth it through the fade.
    if (! continuing && ! tailsSounding)
        mix.gain.current = mix.level;

    // 3. The override takes only loop audio, before live monitoring. During a change
    //    render both paths from the same samples, so the two stacks never run in series.
    const auto replayScene = playingScene >= 0 ? playingScene : tailScene;
    auto* playback = static_cast<MixerFxStack*> (playbackFx[index].active);
    auto& playbackMix = playbackFxMix[index];
    const float playbackTarget = playback != nullptr && cell (t, activeScene).playbackOn.load (std::memory_order_relaxed) ? 1.0f : 0.0f;
    if (playingScene < 0 && ! tailsSounding)
        playbackMix.current = playbackTarget;
    const bool usePlayback = playback != nullptr && (playbackTarget > 0.0f || playbackMix.current > 0.0f)
                          && (playingScene >= 0 || tailsSounding);
    if (usePlayback && mix.playbackScene != replayScene)
        playback->resetHistory();
    mix.playbackScene = usePlayback ? replayScene : -1;
    if (usePlayback)
    {
        std::copy_n (b0, n, scratchPlayback[0].data());
        std::copy_n (b1, n, scratchPlayback[1].data());
        float* channels[] { scratchPlayback[0].data(), scratchPlayback[1].data() };
        playback->process (channels, 2, n);
    }

    //    The default path replays an instrument rack on unprinted loops only (an older version's
    //    dry takes).
    //    Turning it on or off crossfades between the rack and dry sound.
    //    What goes into the rack fades with it: a rack that comes back (cleared while it rested)
    //    takes the loop in on a fade, so no echo or chorus starts on a step.
    const auto* playing = playingScene >= 0 ? slot (t, playingScene).audio : tailAudio;
    const bool rackable = replayScene >= 0 && playing != nullptr && ! playing->printedFx
                       && ! (usePlayback && playbackMix.current == 1.0f && playbackTarget == 1.0f);
    auto& rackMix = replayFxMix[index];
    const auto rackTarget = replayFx && ! fxLeaves[index] ? 1.0f : 0.0f;
    if (! rackable)
        rackMix.current = rackTarget;   // (nothing plays through it: a loop that starts starts as switched)
    const bool appliesReplay = rackable && (replayFx || rackMix.current > 0.0f);
    if (appliesReplay)
    {
        const bool crossfade = rackMix.current != 1.0f || rackTarget != 1.0f;
        float* dry[] { scratchReplayDry[0].data(), scratchReplayDry[1].data() };
        auto* mixAt = scratchFxMix.data();
        if (crossfade)
        {
            std::copy_n (b0, n, dry[0]);
            std::copy_n (b1, n, dry[1]);
            for (int i = 0; i < n; ++i)
            {
                mixAt[i] = rackMix.next (rackTarget, declickStep);
                b0[i] *= mixAt[i];
                b1[i] *= mixAt[i];
            }
        }
        selectReplayScene (t, replayScene);
        const auto* motion = replayChanges && playingScene >= 0 ? &playing->fxAutomation : nullptr;
        if (! renderFrozenReplay (t, replayScene, playingCount, motion, b0, b1, n))
            renderReplayFx (t, replayScene, motion, b0, b1, n);
        if (crossfade)
            for (int i = 0; i < n; ++i)
            {
                b0[i] = dry[0][i] * (1.0f - mixAt[i]) + b0[i] * mixAt[i];
                b1[i] = dry[1][i] * (1.0f - mixAt[i]) + b1[i] * mixAt[i];
            }
    }
    else
    {
        selectReplayScene (t, -1);
        dropFreeze (t);
    }
    if (usePlayback)
        for (int i = 0; i < n; ++i)
        {
            const auto amount = playbackMix.next (playbackTarget, declickStep);
            b0[i] += amount * (scratchPlayback[0][(size_t) i] - b0[i]);
            b1[i] += amount * (scratchPlayback[1][(size_t) i] - b1[i]);
        }
    // An emptied instrument slot: the loops it left are final once its rack has faded out, as a
    // reopened project has them (an audio track's loops load printed). A next instrument plays
    // them as recorded, and a copy or move takes them as they sound.
    if (printWhenDry[index] >= 0 && instrument == nullptr && rackMix.current <= 0.0f)
    {
        markTrackPrinted (t, printWhenDry[index]);
        printWhenDry[index] = -1;
    }

    // The loop bus of an instrument track (after its rack) rises and falls with its loops, so a
    // rack's own tail (a reverb) ends with them instead of on a jump when they stop.
    {
        auto& envelope = loopEnvelope[index];
        const auto target = playingScene >= 0 ? 1.0f : 0.0f;
        const bool declick = instrumentTrack || usePlayback || tailsSounding || fadeL != nullptr
                             || (playingScene >= 0 && slot (t, playingScene).fromInstrument);
        // (a rise that has begun runs to its end: a loop started again inside the fade-out of
        // the last one is not let go at once when that fade is over)
        const bool rising = playingScene >= 0 && envelope.current > 0.0f && envelope.current < 1.0f;
        if ((declick || rising) && (envelope.current != 1.0f || target != 1.0f))
        {
            for (int i = 0; i < n; ++i)
            {
                const auto g = envelope.next (target, declickStep);
                b0[i] *= g;
                b1[i] *= g;
            }
        }
        else if (! declick)
        {
            envelope.current = target;
        }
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
    // A monitored instrument is the track's own sound: its fader (up to +12 dB) and pan turn it up and
    // down like the loops it plays back. The guitar's live input keeps its own level (the IN slider).
    auto& instL = instLSm[index];
    auto& instR = instRSm[index];
    const bool instrumentMonitor = instrument != nullptr;
    const auto instTargetL = instrumentMonitor ? vol * std::min (1.0f, 1.0f - pan) : 1.0f;
    const auto instTargetR = instrumentMonitor ? vol * std::min (1.0f, 1.0f + pan) : 1.0f;
    if (! instrumentMonitor && ! gone)
        instL.current = instR.current = 1.0f;   // (an instrument just lost fades at the level it had)

    // the track's mute: a press's change waiting for its beat / bar lands on its sample
    auto& muteRamp = muteGain[index];
    const auto pendingMute = running && muteAt[index] >= 0 ? std::max<int64_t> (0, muteAt[index] - pos) : (int64_t) n;
    auto muteTarget = tp.mute.load (std::memory_order_relaxed) ? 0.0f : 1.0f;
    if (pendingMute < n)
    {
        // it lands in the scene that asked for it (another scene's mutes stay as they are)
        setMuteIn ((int) index, muteScene[index] >= 0 ? muteScene[index] : activeScene, muteTo[index]);
        muteAt[index] = -1;
    }
    for (int i = 0; i < n; ++i)
    {
        if (i == pendingMute)
            muteTarget = tp.mute.load (std::memory_order_relaxed) ? 0.0f : 1.0f;
        const auto loopLevel = mix.gain.next (mix.level, smoothCoeff) * muteRamp.next (muteTarget, muteStep);
        const auto gl = smL.next (targetL, smoothCoeff);
        const auto gr = smR.next (targetR, smoothCoeff);
        const auto il = instrumentMonitor ? instL.next (instTargetL, smoothCoeff) : 1.0f;
        const auto ir = instrumentMonitor ? instR.next (instTargetR, smoothCoeff) : 1.0f;
        const auto ml = monitorSilent ? 0.0f : monL.next (monTargetL, monitorStep) * level[i] * il;
        const auto mr = monitorSilent ? 0.0f : monR.next (monTargetR, monitorStep) * level[i] * ir;
        b0[i] = b0[i] * loopLevel * gl + x0[i] * ml;
        b1[i] = b1[i] * loopLevel * gr + x1[i] * mr;
        if (gone)
        {
            // The instrument this track just lost fades out on the monitor it was heard on. It is
            // never part of what the track records now (its input, the input chain's output).
            // It keeps the level and the place it had: its track's fader and pan, in stereo.
            // (where it is recorded it is in the input already, at the input's level)
            b0[i] += gone0[i] * ml * (instL.current - (fadeRecorded ? 1.0f : 0.0f));
            b1[i] += gone1[i] * mr * (instR.current - (fadeRecorded ? 1.0f : 0.0f));
        }
    }

    if (offlineStems && ! offlineStems->song) offlineStems->copy (index, b0, b1, off, n);
    routeStrip (tp, mix.bus, mix.channel, sendSm[index], trackPeaks[index], b0, b1, off, n);
}

void Engine::routeStrip (const TrackParams& tp, int bus, int channel, Smoothed& sendGain, StereoPeaks& peak,
                         float* b0, float* b1, int off, int n) noexcept
{
    for (int i = 0; i < n; ++i)
        peak.observe (b0[i], b1[i]);

    if (isMixerBus (bus))
        mixToBus (bus, b0, b1, n);
    else
        mixToHardware (channel, b0, b1, off, n);

    const auto send = tp.sendBus.load (std::memory_order_relaxed);
    const auto sendTarget = mixerGain (tp.sendLevel.load (std::memory_order_relaxed), 1.0f);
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

//==============================================================================
// SONG tracks

void Engine::renderSongTrack (int st, int off, int n) noexcept
{
    constexpr auto relaxed = std::memory_order_relaxed;
    const auto index = (size_t) st;
    auto& tp = songTracks[index];
    auto& strip = songStrips[index];

    const auto vol = VolumeLaw::clampTrackGain (tp.volume.load (relaxed));
    const auto pan = tp.pan.load (relaxed);
    const bool audible = ! songSoloActive || tp.solo.load (relaxed);   // solo among song tracks only
    const auto targetL = audible ? vol * std::min (1.0f, 1.0f - pan) : 0.0f;
    const auto targetR = audible ? vol * std::min (1.0f, 1.0f + pan) : 0.0f;

    const bool armed = (songArmMaskValue.load (relaxed) & songTrackBit (st)) != 0;
    const bool recording = (songRec.mask & songTrackBit (st)) != 0;
    const bool monitorOwner = appMode() == AppMode::Song && (recording || armed || st == selectedSongTrack()) && tp.monitor.load (relaxed);
    const auto monTarget = monitorOwner ? 1.0f : 0.0f;
    const bool monitorSilent = ! monitorOwner && strip.monL.current == 0.0f && strip.monR.current == 0.0f;

    // 1. input -> trim (dry), only when something listens
    // Keep each recorded strip's dry input until all strips have rendered this same interval.
    auto& dry = recording ? songRecInputs[index] : scratchIn;
    float* x0 = dry[0].data();
    float* x1 = dry[1].data();
    const auto trimTarget = mixerGain (tp.inputTrim.load (relaxed), 4.0f);
    auto* instrument = static_cast<Instrument*> (songInstruments[index].active);
    const bool stereoIn = instrument != nullptr || tp.stereoInput.load (relaxed);
    if (instrument != nullptr)
    {
        // Run releases even after disarming, so old voices never return on reselect.
        float* rendered[] { scratchInstrument[0].data(), scratchInstrument[1].data() };
        instrument->process (rendered, 2, n);
    }
    if (monitorOwner || ! monitorSilent || recording)
    {
        const auto inCh = tp.inputChannel.load (relaxed);
        const float* inL = instrument != nullptr ? scratchInstrument[0].data() : inPtr (inCh);
        const float* inR = instrument != nullptr ? scratchInstrument[1].data() : stereoIn ? inPtr (inCh + 1) : nullptr;
        const int readOff = instrument != nullptr ? 0 : off;
        for (int i = 0; i < n; ++i)
        {
            const auto gain = strip.trim.next (trimTarget, smoothCoeff);
            x0[i] = inL != nullptr ? inL[readOff + i] * gain : 0.0f;
            x1[i] = stereoIn ? (inR != nullptr ? inR[readOff + i] * gain : 0.0f) : x0[i];
            strip.inputPeak.observe (x0[i], x1[i]);
        }
    }
    else
    {
        strip.trim.current = trimTarget;
    }

    // 2. the strip's items, through its playback chain (it keeps running while its tail rings out)
    float* b0 = scratchBus[0].data();
    float* b1 = scratchBus[1].data();
    std::fill (b0, b0 + n, 0.0f);
    std::fill (b1, b1 + n, 0.0f);
    const bool sounded = songPlayer.renderTrack (st, b0, b1, n);
    songPlayer.smoothLoopBoundary (st, b0, b1, n);
    if (sounded)
        strip.tailLeft = (int64_t) std::llround (kSongTailSeconds * sampleRate);
    if (auto* playback = songPlaybackChains[index].active; playback != nullptr && strip.tailLeft > 0)
    {
        if (auto* mirror = dynamic_cast<MixerFxPlayback*> (playback))
            if (const auto* monitorStack = dynamic_cast<const MixerFxStack*> (songMonitorChains[index].active))
                mirror->setState (monitorStack->snapshot());
        float* channels[] { b0, b1 };
        playback->process (channels, 2, n);
        if (! sounded)
            strip.tailLeft -= n;
    }

    // 3. the live monitor through the monitor chain
    const float* liveL = x0;
    const float* liveR = x1;
    if (auto* chain = ! monitorSilent ? songMonitorChains[index].active : nullptr)
    {
        float* live[] { scratchLive[0].data(), scratchLive[1].data() };
        std::copy_n (x0, n, live[0]);
        std::copy_n (x1, n, live[1]);
        runFx (chain, nullptr, live, 2, n);
        liveL = live[0];
        liveR = live[1];
    }

    // 4. volume / pan / mute (all smoothed), the monitor at the monitor level
    const auto muteTarget = tp.mute.load (relaxed) ? 0.0f : 1.0f;
    const auto* level = scratchMonitor.data();
    for (int i = 0; i < n; ++i)
    {
        const auto muteLevel = strip.mute.next (muteTarget, muteStep);
        const auto gl = strip.panL.next (targetL, smoothCoeff);
        const auto gr = strip.panR.next (targetR, smoothCoeff);
        const auto ml = monitorSilent ? 0.0f : strip.monL.next (monTarget, monitorStep) * level[i];
        const auto mr = monitorSilent ? 0.0f : strip.monR.next (monTarget, monitorStep) * level[i];
        b0[i] = b0[i] * muteLevel * gl + (monitorSilent ? 0.0f : liveL[i] * ml);
        b1[i] = b1[i] * muteLevel * gr + (monitorSilent ? 0.0f : liveR[i] * mr);
    }

    if (offlineStems && offlineStems->song) offlineStems->copy (index, b0, b1, off, n);
    routeStrip (tp, tp.outputBus.load (std::memory_order_acquire), tp.outputChannel.load (relaxed),
                strip.send, strip.peak, b0, b1, off, n);
}

//==============================================================================
// Song recorder

void Engine::resetSongRecorder()
{
    auto& m = songRecMsg;
    ++songRecEpoch;
    // A direct re-prepare, or a restart between punch-out and the next
    // service tick, must deliver the old group's buffers before we free them.
    if (songRec.state != SongRecAudio::State::Idle)
    {
        songPlayer.stop();
        endSongRecord (SongRecordEnd::TransportStopped);
    }
    if (songRecMsgs.getNumReady() > 0)
        serviceSongRecorder();
    SongRecChunk* chunk = nullptr;
    while (songRecFree.pop (chunk)) {}
    SongRecMsg msg;
    while (songRecMsgs.pop (msg)) {}
    SongLoopEvent loopEvent;
    while (songLoopEvents.pop (loopEvent)) {}
    m.loops.clear();
    songCap = {};
    if (songRecRequested.load())
    {
        msg = {};
        msg.end = SongRecordEnd::Cancelled;
        m.active = false;
        finishSongRecording (msg);
    }
    m.spare.clear();
    m.store.clear();
    m.lanes = {};
    m.liveHave = 0;
    m.binSamples = std::max (1, (int) std::llround (sampleRate / 20.0));
    m.chunkSamples = m.binSamples * SongRecChunk::kBins;
    songRec = {};
    songRecActive.store (false);
    songRecRequested.store (false);
    songRecMask.store (0);
    songRecStartStatus.store (0);
    songRecLengthStatus.store (0);
    songRecLoopFirstStatus.store (0);
    songRecLoopLastStatus.store (0);
    songRecLiveCount.store (0);
}

void Engine::songRecTopUp()
{
    auto& m = songRecMsg;
    while (songRecFree.getNumReady() < kSongFreeTarget)
    {
        SongRecChunk* chunk = nullptr;
        if (! m.spare.empty())
        {
            chunk = m.spare.back();
            m.spare.pop_back();
        }
        else if ((int) m.store.size() < kSongMaxChunks)
        {
            try
            {
                auto fresh = std::make_unique<SongRecChunk>();
                fresh->channel[0].assign ((size_t) m.chunkSamples, 0.0f);
                fresh->channel[1].assign ((size_t) m.chunkSamples, 0.0f);
                fresh->binSamples = m.binSamples;
                chunk = fresh.get();
                m.store.push_back (std::move (fresh));
            }
            catch (const std::bad_alloc&)
            {
                break;
            }
        }
        else
        {
            break;
        }
        chunk->used = 0;
        if (! songRecFree.push (chunk))
        {
            m.spare.push_back (chunk);
            break;
        }
    }
}

bool Engine::startSongRecord (int st)
{
    return startSongRecordMask (songTrackBit (st));
}

bool Engine::startSongRecordMask (uint32_t mask)
{
    if (songLoopTooShortToRecord() || mask == 0 || (mask >> getNumSongTracks()) != 0 || songRecRequested.load() || songRecMsg.chunkSamples == 0)
        return false;

    songRecTopUp();
    if (songRecFree.getNumReady() == 0)
        return false;
    songRecMask.store (mask);
    songRecStartStatus.store (0);
    songRecLengthStatus.store (0);
    songRecLoopFirstStatus.store (0);
    songRecLoopLastStatus.store (0);
    songRecRequested.store (true);
    Command c;
    c.type = Command::Type::SongRecordStart;
    c.i64 = mask;
    c.gen = songRecEpoch;
    if (! post (c))
    {
        songRecRequested.store (false);
        songRecMask.store (0);
        return false;
    }
    return true;
}

void Engine::stopSongRecord()
{
    if (! songRecRequested.load())
        return;
    Command c;
    c.type = Command::Type::SongRecordStop;
    c.gen = songRecEpoch;
    post (c);
}

int Engine::songRecordChunkSamples() const noexcept
{
    return songChunkStride (songRecMsg.binSamples, songRecMask.load());
}

const std::vector<float>& Engine::songRecordPeaks (int st) const noexcept
{
    static const std::vector<float> empty;
    return (songRecMask.load() & songTrackBit (st)) != 0 ? songRecMsg.lanes[(size_t) st].peaks : empty;
}

void Engine::songRecDrainLiveBins()
{
    auto& m = songRecMsg;
    const auto count = songRecLiveCount.load (std::memory_order_acquire);
    if (count <= m.liveHave)
        return;
    const auto have = std::max (m.liveHave, count - kSongLiveBins);
    for (auto bits = songRecMask.load(); bits != 0; bits &= bits - 1)
    {
        const auto st = (size_t) std::countr_zero (bits);
        auto& peaks = m.lanes[st].peaks;
        peaks.resize ((size_t) count, 0.0f);
        for (auto b = have; b < count; ++b)
            peaks[(size_t) b] = songRecLiveBins[st][(size_t) (b % kSongLiveBins)].load (std::memory_order_relaxed);
    }
    m.liveHave = count;
}

void Engine::serviceSongRecorder()
{
    auto& m = songRecMsg;
    SongRecMsg msg;
    while (songRecMsgs.pop (msg))
    {
        switch (msg.type)
        {
            case SongRecMsg::Type::Started:
                m.active = true;
                m.start = msg.start;
                m.loopFirst = msg.loopFirst;
                m.loopLast = msg.loopLast;
                m.stereoMask = msg.stereoMask;
                for (size_t i = 0; i < m.lanes.size(); ++i)
                {
                    auto& lane = m.lanes[i];
                    lane.skip = msg.latency[i];
                    lane.data[0].clear();
                    lane.data[1].clear();
                    lane.peaks.clear();
                }
                m.liveHave = 0;
                m.loops.clear();
                m.serial = msg.serial;
                break;
            case SongRecMsg::Type::Chunk:
                if (auto* chunk = msg.chunk)
                {
                    int offset = 0;
                    for (auto bits = songRecMask.load(); bits != 0; bits &= bits - 1)
                    {
                        const auto st = std::countr_zero (bits);
                        auto& lane = m.lanes[(size_t) st];
                        const int skip = (int) std::min<int64_t> (lane.skip, chunk->used);
                        lane.skip -= skip;
                        const auto channels = (m.stereoMask & songTrackBit (st)) != 0 ? 2u : 1u;
                        for (size_t ch = 0; ch < channels; ++ch)
                        {
                            const auto from = chunk->channel[ch].begin() + offset;
                            lane.data[ch].insert (lane.data[ch].end(), from + skip, from + chunk->used);
                        }
                        offset += chunk->stride;
                    }
                    m.spare.push_back (chunk);
                }
                break;
            case SongRecMsg::Type::Ended:
                finishSongRecording (msg);
                break;
        }
    }
    if (m.active)
    {
        songRecDrainLiveBins();
        songDrainLoopEvents();
    }
    if (songRecRequested.load() || m.active)
        songRecTopUp();
}

void Engine::finishSongRecording (const SongRecMsg& msg)
{
    auto& m = songRecMsg;
    if (m.active)
    {
        songRecDrainLiveBins();
        songDrainLoopEvents();
    }
    const auto group = songRecMask.load();
    // Cut the continuous, latency-compensated recording into passes, preserving short punches too.
    auto passes = m.active ? songLoopPasses (m.start, m.loopFirst, m.loopLast, msg.length) : std::vector<SongPassSpan> {};
    const bool wrapped = passes.size() > 1;
    // The newest pass covering the whole region sounds, the others are kept muted. A punch-in
    // inside the region reaches the loop end without covering it: with no whole pass, the longest.
    int newest = (int) passes.size() - 1;
    if (passes.size() > 1)
    {
        const auto whole = [&m] (const SongPassSpan& p) { return p.at <= m.loopFirst && p.at + p.length == m.loopLast; };
        for (int i = newest - 1; i >= 0 && ! whole (passes[(size_t) newest]); --i)
            if (whole (passes[(size_t) i]) || passes[(size_t) i].length > passes[(size_t) newest].length)
                newest = i;
    }
    const auto endSample = passes.empty() ? msg.endSample : passes.back().at + passes.back().length;
    const auto spanEnd = wrapped ? m.loopLast : endSample;   // loops are captured during the first pass only

    for (auto bits = group; bits != 0; bits &= bits - 1)
    {
        SongRecording r;
        r.songTrack = std::countr_zero (bits);
        r.moreTracks = (bits & (bits - 1)) != 0;
        r.start = m.active ? m.start : 0;
        r.end = msg.end;
        r.endSample = endSample;
        r.serial = m.active ? m.serial : 0;
        if (m.active && bits == group)
        {
            r.loopsDropped = msg.loopsDropped;
            for (auto span : m.loops)
            {
                if (span.end < 0 || span.end > spanEnd)
                    span.end = spanEnd;
                span.start = std::max (span.start, m.start);
                if (span.end > span.start)
                    r.loops.push_back (span);
            }
        }
        auto& lane = m.lanes[(size_t) r.songTrack];
        if (m.active && msg.length > 0)
        {
            const auto channels = (m.stereoMask & songTrackBit (r.songTrack)) != 0 ? 2u : 1u;
            for (size_t ch = 0; ch < channels; ++ch)
                lane.data[ch].resize ((size_t) msg.length);   // faster inputs have an extra tail while we wait for the slowest one
            if (const auto tail = msg.length % m.binSamples; tail != 0)
            {
                float peak = 0.0f;
                for (size_t ch = 0; ch < channels; ++ch)
                    for (auto i = msg.length - tail; i < msg.length; ++i)
                        peak = std::max (peak, std::abs (lane.data[ch][(size_t) i]));
                lane.peaks.push_back (peak);
            }
            if (passes.size() == 1 && passes.front().length == msg.length)
            {
                auto take = std::make_shared<SongTake>();
                for (size_t ch = 0; ch < channels; ++ch)
                    take->channels.push_back (std::move (lane.data[ch]));
                r.take = std::move (take);
            }
            else
            {
                for (const auto& pass : passes)
                {
                    auto take = std::make_shared<SongTake>();
                    for (size_t ch = 0; ch < channels; ++ch)
                    {
                        const auto from = lane.data[ch].begin() + (std::ptrdiff_t) pass.offset;
                        take->channels.emplace_back (from, from + (std::ptrdiff_t) pass.length);
                    }
                    r.passes.push_back ({ pass.at, std::move (take), pass.offset });
                }
                for (size_t ch = 0; ch < channels; ++ch)
                    lane.data[ch] = {};
                if (! r.passes.empty())
                {
                    r.newestPass = newest;
                    r.start = r.passes[(size_t) newest].start;
                    r.take = r.passes[(size_t) newest].take;
                }
                if (r.passes.size() == 1)
                {
                    r.passes.clear();   // one pass is an ordinary take
                    r.newestPass = -1;
                }
            }
        }
        m.finished.push_back (std::move (r));
    }
    m.loops.clear();
    m.active = false;
    songRecRequested.store (false);
}

void Engine::songDrainLoopEvents()
{
    // Only while a take is known to run: events of the next take wait until its Started message
    // has been handled.
    auto& loops = songRecMsg.loops;
    SongLoopEvent e;
    while (songLoopEvents.pop (e))
    {
        if (e.start)
        {
            loops.push_back ({ e.track, e.scene, e.at, -1, e.readPos });
            continue;
        }
        for (auto it = loops.rbegin(); it != loops.rend(); ++it)
            if (it->track == e.track && it->scene == e.scene && it->end < 0)
            {
                it->end = e.at;
                break;
            }
    }
}

bool Engine::pollSongRecording (SongRecording& out)
{
    auto& list = songRecMsg.finished;
    if (list.empty())
        return false;
    out = std::move (list.front());
    list.erase (list.begin());
    return true;
}

SongRecordStatus Engine::songRecordStatus() const noexcept
{
    const auto mask = songRecMask.load();
    return mask != 0 ? songRecordStatus (std::countr_zero (mask)) : SongRecordStatus {};
}

SongRecordStatus Engine::songRecordStatus (int st) const noexcept
{
    SongRecordStatus s;
    if ((songRecMask.load() & songTrackBit (st)) == 0)
        return s;
    s.active = songRecActive.load();
    s.requested = songRecRequested.load();
    s.songTrack = st;
    s.start = songRecStartStatus.load();
    s.length = songRecLengthStatus.load();
    s.loopFirst = songRecLoopFirstStatus.load();
    s.loopLast = songRecLoopLastStatus.load();
    return s;
}

void Engine::startSongRecordNow (uint32_t mask) noexcept
{
    if (songRec.state != SongRecAudio::State::Idle || mask == 0 || ! songRecRequested.load())
        return;
    if ((mask >> numSongTracksValue.load (std::memory_order_relaxed)) != 0)
    {
        SongRecMsg refused;
        refused.type = SongRecMsg::Type::Ended;
        refused.end = SongRecordEnd::Cancelled;
        songRecMsgs.push (refused);
        return;
    }
    songRec = {};
    songRec.state = SongRecAudio::State::Armed;
    songRec.mask = mask;
    songPlayer.play();
}

void Engine::endSongRecord (SongRecordEnd reason) noexcept
{
    if (songRec.state == SongRecAudio::State::Idle)
        return;

    // The return queue holds more than the entire chunk pool plus one start and end.
    // Even when servicing stalls there is space for the partial group and its end.
    if (songRec.chunk != nullptr)
    {
        songRec.chunk->used = songRec.fill;
        SongRecMsg partial;
        partial.type = SongRecMsg::Type::Chunk;
        partial.chunk = songRec.chunk;
        songRecMsgs.push (partial);
    }
    SongRecMsg m;
    m.type = SongRecMsg::Type::Ended;
    m.end = reason;
    m.length = songRec.length();
    m.endSample = songRec.start + m.length;
    m.loopsDropped = songCap.dropped;
    songCap.active = false;
    songRecLengthStatus.store (m.length);
    songRecActive.store (false);
    songRec = {};
    songRecMsgs.push (m);
}

int64_t Engine::loopReadIndex (const Slot& c, int64_t p) const noexcept
{
    if (c.length <= 0)
        return 0;
    if (c.exactLen > 0.0 && c.fractional())
    {
        LoopCursor cur;
        initCursor (c, p, cur);
        return cursorIndex (c, cur, p);
    }
    auto i = (p - c.anchor) % c.length;
    return i < 0 ? i + c.length : i;
}

/** Called once per chunk, after the strips, with the song sample at the chunk start: while a take
    runs, a LOOPER loop that becomes audible (or stops being) is queued as an event at that sample.
    Launches, stops and scene switches take effect at chunk starts (process() splits blocks at every
    scheduled action), so the sample is exact. No allocation: a fixed FIFO; overflow only sets a flag. */
void Engine::songCaptureScan (int64_t songSample) noexcept
{
    auto& cap = songCap;
    if (songRec.state != SongRecAudio::State::Recording)
    {
        cap.active = false;
        return;
    }
    if (! cap.active)
    {
        cap.active = true;
        cap.dropped = false;
        cap.on = {};   // loops already playing count as starting at the punch-in
    }
    if (songRec.wrapped)
        return;   // a loop-region take captures the LOOPER loops of its first pass only
    for (int t = 0; t < numTracks; ++t)
        for (int s = 0; s < numScenes; ++s)
        {
            const auto& c = slots[(size_t) t][(size_t) s];
            const bool audible = running && ! stopping && c.length > 0
                                  && (c.state == ClipState::Playing || c.state == ClipState::Overdubbing);
            auto& was = cap.on[(size_t) t][(size_t) s];
            if (audible == was)
                continue;
            was = audible;
            SongLoopEvent e;
            e.at = songSample;
            e.readPos = audible ? loopReadIndex (c, pos) : 0;
            e.track = (int16_t) t;
            e.scene = (int16_t) s;
            e.start = audible;
            if (! songLoopEvents.push (e))
                cap.dropped = true;
        }
}

//==============================================================================
// MIDI of instrument takes (MidiCaptureEvent, docs/DESIGN.md "MIDI editing"). Audio thread.
namespace
{
    enum class MidiKind { None, On, Off, Control };
    MidiKind midiKind (const uint8_t* data, int size) noexcept
    {
        if (data == nullptr || size < 1)
            return MidiKind::None;
        const auto status = data[0] & 0xf0;
        if ((status == 0x90 || status == 0x80) && size >= 3)
            return status == 0x90 && data[2] > 0 ? MidiKind::On : MidiKind::Off;
        if ((status == 0xb0 || status == 0xe0 || status == 0xa0) && size >= 3)
            return MidiKind::Control;
        if (status == 0xd0 && size >= 2)
            return MidiKind::Control;
        return MidiKind::None;
    }
}

void Engine::pushMidiCapture (const MidiCaptureEvent& e) noexcept
{
    if (! midiCapture.push (e))
        midiCaptureDropped.fetch_add (1, std::memory_order_relaxed);
}

void Engine::captureLoopMidi (int t, const uint8_t* data, int size) noexcept
{
    const auto kind = midiKind (data, size);
    if (kind == MidiKind::None || t < 0 || t >= kMaxTracks)
        return;
    auto& controllers = loopControllers[(size_t) t];
    auto& notes = lastNotes[(size_t) t];
    const auto struck = [&notes] (uint32_t tag, int layer)
    {
        if (notes[0].tag == 0 || notes[0].tag != tag || notes[0].layer != layer)
            notes[1] = notes[0];
        notes[0] = { tag, layer };
    };
    if (! running)
    {
        if (kind == MidiKind::On)
            struck (0, 0);
        if (kind == MidiKind::Control)
            controllers.update (data, size);
        return;
    }
    const auto key = (size_t) ((data[0] & 0x0f) * 128 + (data[1] & 0x7f));
    const auto bit = uint64_t (1) << (key & 63);
    const bool pedal = kind == MidiKind::Control && (data[0] & 0xf0) == 0xb0 && data[1] == 64;
    const bool pedalUp = pedal && data[2] < 64;
    MidiCaptureEvent e;
    e.kind = MidiCaptureEvent::Kind::LoopMessage;
    e.size = (uint8_t) std::min (3, size);
    for (int i = 0; i < e.size; ++i)
        e.data[(size_t) i] = data[i];
    e.track = (int16_t) t;
    NoteHome home;
    for (int s = 0; s < kMaxScenes; ++s)
    {
        auto& c = slot (t, s);
        if (c.audio == nullptr || c.audio->midiTag == 0 || c.state == ClipState::Empty || c.state == ClipState::ArmedRecord)
            continue;
        // Where the take or the overdub writes what the instrument plays now: what it plays now
        // arrives there only once it has come through the instrument and its FX.
        const auto dubbed = pos + c.dubSound, taken = pos + c.recSound;
        const bool dub = c.dubEnd > c.dubStart && dubbed >= c.dubStart && dubbed < c.dubEnd;
        const bool take = ! dub && taken >= c.recStart && taken < c.recEnd;
        auto& held = c.midiHeld[key >> 6];
        bool keep = false;
        e.end = -1;
        if (take || dub)
        {
            c.midiLatency = take ? c.recLatency - c.recSound : c.dubLatency - c.dubSound;
            c.midiLastDub = dub;
            e.layer = take ? 1 : (c.layerWritten > 0 ? c.layerCount : c.layerCount + 1);
            if (! c.midiStateSent)
            {
                // the first message of this take or layer: the controllers held since before it
                // started (a sustain pedal already down) go first, just before its first sample
                c.midiStateSent = true;
                MidiCaptureEvent state = e;
                state.scene = (int16_t) s;
                state.tag = c.audio->midiTag;
                state.at = (dub ? c.dubStart - c.dubLatency : c.recStart - c.recLatency) - c.anchor - 1;
                controllers.forEachAway ([this, &state, &c] (const uint8_t* m, int n)
                {
                    state.size = (uint8_t) n;
                    state.data = { m[0], m[1], n > 2 ? m[2] : (uint8_t) 0 };
                    pushMidiCapture (state);
                    if ((m[0] & 0xf0) == 0xb0 && m[1] == 64 && m[2] >= 64)
                        c.midiSustain = true;
                });
            }
            keep = kind != MidiKind::Off || (held & bit) != 0;
            if (kind == MidiKind::On)
            {
                held |= bit;
                home = { c.audio->midiTag, e.layer };
            }
            if (pedal)
                c.midiSustain = ! pedalUp;
        }
        else if (kind == MidiKind::Off && (held & bit) != 0)
            keep = true;   // a key the take caught down: its note-off is owed
        else if (pedalUp && c.midiSustain)
        {
            keep = true;   // so is the release of a pedal it caught down, after the window's end
            e.end = (c.midiLastDub ? c.dubEnd - c.dubLatency : c.recEnd - c.recLatency) - c.anchor;
        }
        if (kind == MidiKind::Off)
            held &= ~bit;
        if (pedalUp)
            c.midiSustain = c.midiSustain && ! keep;
        if (! keep)
            continue;
        e.scene = (int16_t) s;
        e.tag = c.audio->midiTag;
        e.at = pos - c.midiLatency - c.anchor;
        pushMidiCapture (e);
    }
    if (kind == MidiKind::On)
        struck (home.tag, home.layer);
    if (kind == MidiKind::Control)
        controllers.update (data, size);
}

void Engine::pushMidiGap (int t, int s, uint32_t tag, int layer, uint8_t gaps) noexcept
{
    MidiCaptureEvent e;
    e.kind = MidiCaptureEvent::Kind::Gap;
    e.track = (int16_t) t;
    e.scene = (int16_t) s;
    e.tag = tag;
    e.layer = layer;
    e.gaps = gaps;
    pushMidiCapture (e);
}

void Engine::findMidiGaps (int t, const float* x0, const float* x1, int n, bool instrument) noexcept
{
    const auto index = (size_t) t;
    auto& quiet = soundQuiet[index];
    // the samples of silence before sample `at` of this chunk
    const auto quietBefore = [&] (int at)
    {
        for (int i = at - 1; i >= 0; --i)
            if (std::max (std::abs (x0[i]), std::abs (x1[i])) >= kTailSilence)
                return (int64_t) (at - 1 - i);
        return quiet + at;
    };
    if (running)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& c = slot (t, s);
            if (c.audio == nullptr || c.audio->midiTag == 0 || c.state == ClipState::Empty || c.state == ClipState::ArmedRecord)
                continue;
            const bool dub = c.length > 0 && c.dubEnd > pos && c.dubStart < pos + n;
            if (! dub && ! (c.recEnd > pos && c.recStart < pos + n))
                continue;
            const auto layer = ! dub ? 1 : c.layerWritten > 0 ? c.layerCount : c.layerCount + 1;
            uint8_t gaps = 0;
            // an overdub of the track's input, or the instrument taken out while it recorded
            if (! instrument)
                gaps |= MidiGap::kOtherAudio;
            // What rings as the recording begins is in it. It is in the notes only if the last note
            // struck before is a note of this loop (the take's last chord under an overdub).
            if (const auto start = dub ? c.dubStart : c.recStart; start >= pos)
            {
                const auto& notes = lastNotes[index];
                const bool ownFirst = notes[0].tag == c.audio->midiTag && notes[0].layer == layer;
                const auto& last = notes[ownFirst ? 1 : 0];
                if ((last.tag != c.audio->midiTag || last.layer >= layer) && quietBefore ((int) (start - pos)) < quietWait (t))
                    gaps |= MidiGap::kOtherAudio;
            }
            if (dub)
                for (int i = 0; i < n; ++i)
                    if (pos + i >= c.dubStart && pos + i < c.dubEnd && scratchFeedback[(size_t) i] < 0.999f)
                    {
                        gaps |= MidiGap::kFadedLayers;
                        break;
                    }
            if (gaps = (uint8_t) (gaps & ~c.midiGaps); gaps != 0)
            {
                c.midiGaps |= gaps;
                pushMidiGap (t, s, c.audio->midiTag, layer, gaps);
            }
        }
    quiet = std::min (quietBefore (n), int64_t (1) << 40);
}

void Engine::captureSongMidi (int st, const uint8_t* data, int size) noexcept
{
    const auto kind = midiKind (data, size);
    if (kind == MidiKind::None || st < 0 || st >= kMaxSongTracks)
        return;
    auto& controllers = songControllers[(size_t) st];
    if (songRec.state != SongRecAudio::State::Recording || (songRec.mask & songTrackBit (st)) == 0)
    {
        if (kind == MidiKind::Control)
            controllers.update (data, size);
        return;
    }
    MidiCaptureEvent e;
    e.kind = MidiCaptureEvent::Kind::SongMessage;
    e.track = (int16_t) st;
    e.serial = songRecSerial;
    // the take sample its sound lands on: the timeline sample about to be captured, less the lane's latency
    e.at = songRec.captured - songRec.latency[(size_t) st];
    if (songControllersSent[(size_t) st] != songRecSerial)
    {
        // the take's first message: the controllers held since before it started go first, before
        // its first sample (MidiRecorder makes them the state the take starts in)
        songControllersSent[(size_t) st] = songRecSerial;
        MidiCaptureEvent state = e;
        state.at = std::min<int64_t> (e.at, 0) - 1;
        controllers.forEachAway ([this, &state] (const uint8_t* m, int n)
        {
            state.size = (uint8_t) n;
            state.data = { m[0], m[1], n > 2 ? m[2] : (uint8_t) 0 };
            pushMidiCapture (state);
        });
    }
    e.size = (uint8_t) std::min (3, size);
    for (int i = 0; i < e.size; ++i)
        e.data[(size_t) i] = data[i];
    pushMidiCapture (e);
    if (kind == MidiKind::Control)
        controllers.update (data, size);
}

void Engine::songRecordChunk (int n) noexcept
{
    const int64_t p0 = songPlayer.audioPosition();
    if (songRec.state == SongRecAudio::State::Armed)
    {
        songRec.state = SongRecAudio::State::Recording;
        songRec.start = songRec.expected = p0;
        ++songRecSerial;
        for (auto bits = songRec.mask; bits != 0; bits &= bits - 1)
        {
            const auto st = std::countr_zero (bits);
            const auto index = (size_t) st;
            // An instrument was generated in this callback, so it has no device input latency.
            const bool instrument = songInstruments[index].active != nullptr;
            if (instrument || songTracks[index].stereoInput.load (std::memory_order_relaxed))
                songRec.stereoMask |= songTrackBit (st);
            songRec.latency[index] = instrument ? keyboardBuffer + std::max (0, latency.outputSamples) : latencySamples;
            songRec.longestLatency = std::max (songRec.longestLatency, songRec.latency[index]);
        }
        // Freeze the loop region for this take. A punch-in at or past its end never wraps:
        // an ordinary take.
        const auto& lp = songPlayer.audioLoop();
        if (lp.enabled && lp.length() > 0 && p0 < lp.last)
            songRec.loop = lp;
        songRecLiveCount.store (0, std::memory_order_release);
        songRecStartStatus.store (p0);
        songRecLengthStatus.store (0);
        songRecLoopFirstStatus.store (songRec.loop.first);
        songRecLoopLastStatus.store (songRec.loop.last);
        songRecActive.store (true);
        SongRecMsg m;
        m.type = SongRecMsg::Type::Started;
        m.start = p0;
        m.loopFirst = songRec.loop.first;
        m.loopLast = songRec.loop.last;
        m.stereoMask = songRec.stereoMask;
        m.latency = songRec.latency;
        m.serial = songRecSerial;
        songRecMsgs.push (m);
    }

    // A loop-region take keeps recording across the wrap: the playhead jumping from the loop
    // end to its start continues the take's timeline (no samples lost or repeated: the input
    // still in flight lands in the pass it was played in when the message thread cuts the
    // timeline into passes). Any other jump, or a changed region, ends the take.
    if (songRec.loop.enabled && songPlayer.audioLoop() != songRec.loop)
    {
        endSongRecord (SongRecordEnd::Located);
        return;
    }
    if (p0 != songRec.expected)
    {
        if (songRec.loop.enabled && songRec.expected == songRec.loop.last && p0 == songRec.loop.first)
        {
            songRec.wrapped = true;
            songRec.expected = p0;
        }
        else
        {
            endSongRecord (SongRecordEnd::Located);
            return;
        }
    }
    if (! songPlayer.audioPlaying())
    {
        endSongRecord (SongRecordEnd::TransportStopped);
        return;
    }
    if (! songRec.stopRequested && (songRec.stopPending || ! songPlayer.isPlaying()))
    {
        songRec.stopRequested = true;
        songRec.stopAt = songRec.captured;   // timeline, not song position: wraps keep it growing
    }

    // Store all lanes in the same physical chunk. Their shared timeline advances only as
    // far as the slowest input has arrived. The message thread trims the heads and tails.
    // Until the punch-out every chunk is written whole, so `captured` is this chunk's timeline sample.
    const auto remaining = songRec.stopRequested ? songRec.stopAt + songRec.longestLatency - songRec.captured : (int64_t) n;
    const int toWrite = (int) std::clamp<int64_t> (remaining, 0, n);
    for (int off = 0; off < toWrite;)
    {
        if (songRec.chunk == nullptr)
        {
            if (! songRecFree.pop (songRec.chunk))
            {
                endSongRecord (SongRecordEnd::Starved);
                return;
            }
            songRec.chunk->stride = songChunkStride (songRec.chunk->binSamples, songRec.mask);
            songRec.fill = 0;
        }
        auto& chunk = *songRec.chunk;
        const int count = std::min (toWrite - off, chunk.stride - songRec.fill);
        int base = songRec.fill;
        for (auto bits = songRec.mask; bits != 0; bits &= bits - 1)
        {
            const auto st = std::countr_zero (bits);
            const auto index = (size_t) st;
            const bool stereo = (songRec.stereoMask & songTrackBit (st)) != 0;
            const auto& dry = songRecInputs[index];
            const auto* left = dry[0].data() + off;
            const auto* right = dry[1].data() + off;
            std::copy_n (left, count, chunk.channel[0].data() + base);
            if (stereo)
                std::copy_n (right, count, chunk.channel[1].data() + base);
            base += chunk.stride;

            auto& peak = songRec.binPeak[index];
            const auto start = songRec.captured - songRec.latency[index];
            for (int i = (int) std::clamp<int64_t> (-start, 0, count); i < count;)
            {
                const auto bin = (start + i) / chunk.binSamples;
                const int until = (int) std::min<int64_t> (count, (bin + 1) * chunk.binSamples - start);
                for (; i < until; ++i)
                {
                    peak = std::max (peak, std::abs (left[i]));
                    if (stereo)
                        peak = std::max (peak, std::abs (right[i]));
                }
                if (start + i == (bin + 1) * chunk.binSamples)
                {
                    songRecLiveBins[index][(size_t) (bin % kSongLiveBins)].store (peak, std::memory_order_relaxed);
                    peak = 0.0f;
                }
            }
        }
        songRec.fill += count;
        songRec.captured += count;
        off += count;
        songRecLiveCount.store (songRec.length() / chunk.binSamples, std::memory_order_release);
        if (songRec.fill == chunk.stride)
        {
            chunk.used = songRec.fill;
            SongRecMsg msg;
            msg.type = SongRecMsg::Type::Chunk;
            msg.chunk = &chunk;
            songRecMsgs.push (msg);
            songRec.chunk = nullptr;
        }
    }
    songRec.expected = p0 + n;
    songRecLengthStatus.store (songRec.length(), std::memory_order_relaxed);
    if (songRec.stopRequested && remaining <= n)
        endSongRecord (SongRecordEnd::Punched);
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
        auto* plugins = activeInserts (busInserts[index]);
        auto& buffer = groupBuffers[index];
        if (! groupHasSignal[index])
        {
            if (chain == nullptr && plugins == nullptr)
            {
                gain.current = target;
                continue;
            }
            for (auto& channel : buffer)
                std::fill_n (channel.data(), n, 0.0f);
        }

        auto* left = buffer[0].data();
        auto* right = buffer[1].data();
        if (chain != nullptr || plugins != nullptr)
        {
            float* channels[] { left, right };
            runFx (chain, plugins, channels, 2, n);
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
        auto* plugins = activeInserts (outputInserts[pair]);
        if (chain == nullptr && plugins == nullptr)
            continue;
        auto* left = outPtr ((int) pair * 2);
        auto* right = outPtr ((int) pair * 2 + 1);
        if (left == nullptr && right == nullptr)
            continue;
        auto* missing = scratchMissingOutput.data();
        if (left == nullptr || right == nullptr)
            std::fill_n (missing, n, 0.0f);
        float* channels[] { left != nullptr ? left + off : missing, right != nullptr ? right + off : missing };
        runFx (chain, plugins, channels, 2, n);
    }
}

void Engine::captureStream (int off, int n) noexcept
{
    constexpr auto relaxed = std::memory_order_relaxed;
    const auto source = stream.source.load (relaxed);
    const auto destination = stream.destination.load (relaxed);
    streamCaptured = false;
    if (source < 0 || source >= kMixerOutputCount || destination < 0 || destination >= kMixerOutputCount
        || source == destination)
        return;
    const auto* left = outPtr (source * 2);
    const auto* right = outPtr (source * 2 + 1);
    if (left == nullptr && right == nullptr)
        return;
    for (int i = 0; i < n; ++i)
    {
        const auto l = left != nullptr ? left[off + i] : 0.0f;
        scratchStreamLeft[(size_t) i] = l;
        scratchStreamRight[(size_t) i] = right != nullptr ? right[off + i] : l;   // a mono pair feeds both sides
    }
    streamCaptured = true;
}

void Engine::mixStream (int off, int n) noexcept
{
    const auto destination = stream.destination.load (std::memory_order_relaxed);
    auto* left = streamCaptured ? outPtr (destination * 2) : nullptr;
    auto* right = streamCaptured ? outPtr (destination * 2 + 1) : nullptr;
    if (left == nullptr && right == nullptr)
    {
        streamSm.current = 0.0f;   // the next destination fades in
        streamDestination = -1;
        return;
    }
    if (destination != streamDestination)
    {
        streamSm.current = 0.0f;
        streamDestination = destination;
    }
    const auto target = mixerFader (stream);
    for (int i = 0; i < n; ++i)
    {
        const auto gain = streamSm.next (target, smoothCoeff);
        const auto l = scratchStreamLeft[(size_t) i] * gain;
        const auto r = scratchStreamRight[(size_t) i] * gain;
        streamPeaks.observe (l, r);
        if (left != nullptr) left[off + i] += l;
        if (right != nullptr) right[off + i] += r;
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
        const auto headroom = juce::Decibels::decibelsToGain (config.outputHeadroomDb, -100.0f);
        for (int i = 0; i < n; ++i)
        {
            const auto effectiveGain = gain.next (target, smoothCoeff) * scratchMaster[(size_t) i] * headroom;
            const auto l = left != nullptr ? left[off + i] * effectiveGain : 0.0f;
            const auto r = right != nullptr ? right[off + i] * effectiveGain : 0.0f;
            peak.observe (l, r);   // the meter shows the level before the limiter: overs stay visible
            if (left != nullptr) left[off + i] = config.outputLimiter ? softLimit (l) : l;
            if (right != nullptr) right[off + i] = config.outputLimiter ? softLimit (r) : r;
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
    for (size_t i = 0; i < songTracks.size(); ++i)
    {
        songStrips[i].inputPeak.publish (songTracks[i].inputMeter, decay);
        songStrips[i].peak.publish (songTracks[i].outputMeter, decay);
    }
    for (size_t i = 0; i < buses.size(); ++i)
        groupPeaks[i].publish (buses[i].meter, decay);
    for (size_t i = 0; i < outputPairs.size(); ++i)
        outputPeaks[i].publish (outputPairs[i].meter, decay);
    streamPeaks.publish (stream.meter, decay);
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

bool Engine::clickOn() const noexcept
{
    return click.exists.load (std::memory_order_acquire)
               ? ! click.mutes[(size_t) std::clamp (activeScene, 0, kMaxScenes - 1)].load (std::memory_order_relaxed)
               : metronomeOn.load (std::memory_order_relaxed);
}

void Engine::setClickOn (bool on) noexcept
{
    metronomeOn = on;
    if (click.exists.load (std::memory_order_relaxed))
        click.mutes[(size_t) std::clamp (activeScene, 0, kMaxScenes - 1)].store (! on, std::memory_order_relaxed);
}

void Engine::setClickMuted (bool muted) noexcept
{
    Command c;
    c.type = Command::Type::SetMetronome;
    c.i64 = muted ? 0 : 1;
    post (c);
}

void Engine::setSongClickOn (bool on) noexcept
{
    click.songMute.store (! on);
    if (! on)
        return;
    click.songOff.store (false);
    if (click.exists.load())
        return;
    for (auto& mute : click.mutes)
        mute.store (! transportStatus.metronomeOn.load());
    click.solo.store (false);
    click.pan.store (0.0f);
    click.exists.store (true);
}

void Engine::setSongClickEnabled (bool on) noexcept
{
    if (! on)
        click.songOff.store (true);   // first: a pedal that turns the click on meanwhile clears it last
    setSongClickOn (on);
}

void Engine::setClickOnForTarget (bool on) noexcept
{
    if (appMode() == AppMode::Song)
        setSongClickOn (on);
    else
        setClickMuted (! on);
}

void Engine::addClickTrack()
{
    if (click.exists.load())
        return;
    for (auto& mute : click.mutes)
        mute.store (false);
    click.solo.store (false);
    click.pan.store (0.0f);
    click.songMute.store (false);
    click.songOff.store (false);
    click.exists.store (true);
    setClickMuted (false);
}

void Engine::removeClickTrack()
{
    if (! click.exists.load())
        return;
    // the metronome takes what the button shows, and takes it first: clickOn() answers the same on
    // either side of the switch-over, with no block of a stale value between them
    metronomeOn.store (! click.mutes[(size_t) std::clamp (transportStatus.activeScene.load(), 0, kMaxScenes - 1)].load());
    click.exists.store (false);
    click.solo.store (false);
    click.songMute.store (false);
    click.songOff.store (false);
    click.pan.store (0.0f);
}

void Engine::renderMetronome (int off, int n, int64_t songAt) noexcept
{
    const auto target = metronomeLevelTarget.load (std::memory_order_relaxed);
    const bool active = running && ! stopping;
    const bool countIn = active && pos < countInEnd;
    // One click, from one clock: the song's while the song plays and is what Play controls (or
    // nothing else runs), else the looper's. A count-in is always the looper's.
    const bool onSong = songAt >= 0 && ! countIn && click.exists.load (std::memory_order_relaxed)
                        && (! active || appMode() == AppMode::Song);
    const bool songClick = onSong && ! click.songMute.load (std::memory_order_relaxed)
                           && (metronomeTiming == MetronomeTiming::Always || songRec.state != SongRecAudio::State::Idle);
    const bool steadyClick = songClick || (! onSong && active && clickOn() && ! clickSilenced && metronomeFollowsRecording());
    const auto pan = click.pan.load (std::memory_order_relaxed);
    const auto panL = std::min (1.0f, 1.0f - pan), panR = std::min (1.0f, 1.0f + pan);
    if (! steadyClick && ! countIn)
    {
        for (int i = 0; i < n; ++i)
        {
            metroPanL.next (panL, smoothCoeff);
            metroPanR.next (panR, smoothCoeff);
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
    // The song's grid is the ruler's (SongModel::barSamples, beatSamples), from its first sample.
    const auto from = songClick ? songAt : pos;
    const auto songBar = std::max<int64_t> (1, bpm > 1.0 ? (int64_t) std::llround (60.0 / bpm * 4.0 / (double) denominator * numerator * sampleRate)
                                                         : (int64_t) std::llround (2.0 * sampleRate));
    const auto songBeat = std::max<int64_t> (1, songBar / numerator);
    auto index = songClick ? songAt / songBar * subdivisionsPerBar : (int64_t) std::floor ((double) (pos - g.origin) / interval);
    const auto eventPosition = [&]
    {
        if (! songClick)
            return g.origin + (int64_t) std::llround ((double) index * interval);
        const auto inBar = index % subdivisionsPerBar;
        return index / subdivisionsPerBar * songBar + inBar / subdivisions * songBeat + inBar % subdivisions * songBeat / subdivisions;
    };
    auto event = eventPosition();
    while (event < from)
    {
        ++index;
        event = eventPosition();
    }

    for (int i = 0; i < n; ++i)
    {
        const auto p = from + i;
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
        const auto l = metroPanL.next (panL, smoothCoeff), r = metroPanR.next (panR, smoothCoeff);
        for (size_t route = 0; route < metroRouteSm.size(); ++route)
        {
            const auto sample = v * metroRouteSm[route].next (metronomeRouteGains[route], smoothCoeff);
            const bool stereo = right[route] != nullptr;   // (a click on one output has no sides)
            if (left[route] != nullptr) left[route][off + i] += stereo ? sample * l : sample;
            if (stereo)                 right[route][off + i] += sample * r;
        }
    }
}


const float* Engine::songTrackInput (int st) const noexcept
{
    if (songInstruments[(size_t) st].active != nullptr)
        return nullptr;
    const auto& params = songTracks[(size_t) st];
    const auto channel = params.inputChannel.load (std::memory_order_relaxed);
    if (const auto* left = inPtr (channel))
        return left;
    return params.stereoInput.load (std::memory_order_relaxed) ? inPtr (channel + 1) : nullptr;
}


void Engine::render (int offset, int numSamples) noexcept
{
    bool anySongSolo = false;
    {
        const auto songCount = numSongTracksValue.load (std::memory_order_relaxed);
        for (int st = 0; st < songCount; ++st)
            anySongSolo = anySongSolo || songTracks[(size_t) st].solo.load (std::memory_order_relaxed);
    }
    songSoloActive = anySongSolo;
    bool anySolo = false;
    for (int t = 0; t < numTracks; ++t)
        anySolo = anySolo || tracks[(size_t) t].solo.load (std::memory_order_relaxed);
    // with a click track, solo covers it as any track (a count-in clicks whatever is soloed)
    const bool clickSolo = click.exists.load (std::memory_order_relaxed) && click.solo.load (std::memory_order_relaxed);
    clickSilenced = click.exists.load (std::memory_order_relaxed) && anySolo && ! clickSolo;
    anySolo = anySolo || clickSolo;

    const auto fbTarget = feedbackTarget.load (std::memory_order_relaxed);
    const auto masterTarget = masterVolumeTarget.load (std::memory_order_relaxed);
    const auto tunerRevision = fbvPerformance.tunerRevision();
    const bool tuning = (tunerRevision & 1u) != 0;
    const auto monitorTarget = tuning ? 0.0f : inputMonitorTarget.load (std::memory_order_relaxed);
    const auto liveMonitorLift = juce::Decibels::decibelsToGain (config.liveMonitorLiftDb, -100.0f);
    // Song mode: the selected SONG track is the live one (the tuner follows its input). Looper
    // mode: the tuner listens to the board input, the one the pedal and the chain are on.
    const int songLive = appMode() == AppMode::Song && selectedSongTrack() < numSongTracksValue.load (std::memory_order_relaxed)
                           ? selectedSongTrack() : -1;
    const auto* tunerInput = tuning ? (songLive >= 0 ? songTrackInput (songLive) : boardInputPtr()) : nullptr;

    songPlayer.beginBlock();
    int done = 0;
    while (done < numSamples)
    {
        const auto n = songPlayer.limitToLoop (std::min (kChunk, numSamples - done));
        const auto off = offset + done;

        if (tunerInput != nullptr)
            pitchTap.capture (tunerInput + off, n, tunerRevision, sampleRate);

        const auto pedalTarget = inputPedalTarget.load (std::memory_order_relaxed);
        for (int i = 0; i < n; ++i)
        {
            scratchPedal[(size_t) i] = inputPedalSm.next (pedalTarget, pedalCoeff);
            scratchFeedback[(size_t) i] = feedbackSm.next (fbTarget, smoothCoeff);
            scratchMaster[(size_t) i] = masterSm.next (masterTarget, smoothCoeff);
            scratchMonitor[(size_t) i] = inputMonitorSm.next (monitorTarget, smoothCoeff) * liveMonitorLift;
        }

        groupHasSignal.fill (false);
        prepareLoopMix (anySolo);
        computeMonitorOwners();
        renderBoardInput (off, n);
        // a removed track renders on while its loops and instrument fade out (kLoopDeclickSeconds)
        int renderedTracks = numTracks;
        for (int t = numTracks; t < kMaxTracks; ++t)
            if (trackFading (t))
                renderedTracks = t + 1;
        for (int t = 0; t < renderedTracks; ++t)
            if (slotsInUse().used (t) || trackFading (t)
                || (t < numTracks && (monLSm[(size_t) t].current > 0.0f || monRSm[(size_t) t].current > 0.0f)))
                renderTrack (t, off, n);
        drainTrackFx (n);
        {
            const auto songCount = numSongTracksValue.load (std::memory_order_relaxed);
            for (int st = 0; st < songCount; ++st)
                renderSongTrack (st, off, n);
            if ((songRec.mask >> songCount) != 0)
                endSongRecord (SongRecordEnd::Cancelled);   // a strip went away
            else if (songRec.mask != 0)
                songRecordChunk (n);
            songPlayer.setHoldOpen (songRec.state != SongRecAudio::State::Idle);
            songCaptureScan (songPlayer.audioPosition());
        }
        const auto songAt = songPlayer.audioPlaying() ? songPlayer.audioPosition() : (int64_t) -1;
        songPlayer.advance (n);
        renderBuses (off, n);

        // Keep the click out of the output inserts while honoring the hardware fader.
        renderOutputEffects (off, n);
        const bool clickInStream = stream.includeClick.load (std::memory_order_relaxed);
        if (! clickInStream) captureStream (off, n);
        renderMetronome (off, n, songAt);
        if (clickInStream) captureStream (off, n);
        mixStream (off, n);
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
    songPlayer.endBlock();   // publish a locate even when stopped, before the next punch
}

void Engine::process (const float* const* inputs, int numInputs,
                      float* const* outputs, int numOutputs,
                      int numSamples, const juce::MidiBuffer* timedMidi, int64_t callbackTicks) noexcept
{
    const juce::ScopedNoDenormals noDenormals;   // FTZ/DAZ for the whole callback
    const auto startTicks = juce::Time::getHighResolutionTicks();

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
    snapshotChains (songMonitorChains);
    snapshotChains (songPlaybackChains);
    inputChain.active = inputChain.current.load (std::memory_order_acquire);
    inputInserts.active = inputInserts.current.load (std::memory_order_acquire);
    snapshotChains (replayChains);
    snapshotChains (busChains);
    snapshotChains (outputChains);
    snapshotChains (songInstruments);
    if (! wasRunning)
        boardPathValid = false;   // (a chain or plugin set from before the stop may be gone)
    settleSceneSounds (true, wasRunning);
    for (int t = 0; t < kMaxTracks; ++t)
    {
        takeInstrument (t, static_cast<Instrument*> (cell (t, activeScene).instrument.current.load (std::memory_order_acquire)), wasRunning);
        takePlaybackFx (t, wasRunning);
    }
#if LOOPMIND_TEST_SEAMS
    if (betweenInstrumentAndFxSnapshots)
        betweenInstrumentAndFxSnapshots();
#endif
    for (int t = 0; t < kMaxTracks; ++t)
        takeTrackFx (t, wasRunning);   // trackChains, trackInserts, replayInserts
    snapshotChains (busInserts);
    snapshotChains (outputInserts);
    const auto hostTempo = [this] (auto& chains)
    {
        for (auto& chain : chains)
            if (chain.active != nullptr)
                chain.active->setHostTempo (bpm);
    };
    hostTempo (trackChains);
    hostTempo (songMonitorChains);
    hostTempo (songPlaybackChains);
    if (inputChain.active != nullptr)
        inputChain.active->setHostTempo (bpm);
    if (inputInserts.active != nullptr)
        inputInserts.active->setHostTempo (bpm);
    hostTempo (replayChains);
    hostTempo (playbackFx);
    hostTempo (busChains);
    hostTempo (outputChains);
    hostTempo (instrumentSlots);
    hostTempo (songInstruments);
    hostTempo (trackInserts);
    hostTempo (replayInserts);
    hostTempo (busInserts);
    hostTempo (outputInserts);
    syncBusRouting();
    inputPeaks.fill ({});
    trackPeaks.fill ({});
    for (auto& strip : songStrips)
        strip.inputPeak = strip.peak = {};
    groupPeaks.fill ({});
    outputPeaks.fill ({});
    streamPeaks = {};

    if (learnObserving >= 0 && learnEntry.load() != learnObserving)
        learnObserving = -1;

    if (! wasRunning) trackButtons.fill ({});
    syncSceneMutes();   // a mute set since the last callback (M, the header) belongs to the active scene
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
    if (! wasRunning)
        keyboard.discardQueued();   // stale keys / pads from while the device was stopped
    keyboard.beginBlock (keysHost, callbackTicks, sampleRate / ticksPerSecond, keyboardBuffer, numSamples);
    int nextKey = keyboard.dispatchThrough (keysHost, 0);

    const auto& midi = timedMidi != nullptr ? *timedMidi : emptyMidi;
    auto it = midi.cbegin();
    const auto end = midi.cend();

    int cur = 0;
    while (cur < numSamples)
    {
        fireFbvHolds();
        if (nextKey <= cur) nextKey = keyboard.dispatchThrough (keysHost, cur);
        while (it != end && (*it).samplePosition <= cur)
        {
            const auto meta = *it;
            handleMidi (meta.data, meta.numBytes);
            ++it;
        }

        fireDeferredUndo();
        if (running)
            firePending();
        settleSceneSounds (false, true);

        int next = std::min (numSamples, nextKey);
        if (it != end)
            next = std::min (next, std::max (cur + 1, (*it).samplePosition));

        auto nextHold = fbvPerformance.nextHold();
        for (const auto& button : trackButtons) nextHold = std::min (nextHold, button.at);
        const auto holdDistance = nextHold - clock;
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

        // the clips wait for their conversion to the device's rate: a start (a press queued while the
        // device was silent too) would record at that rate beside them, and hold the conversion up
        if (running && ! stopping && clipRateChange.pending())
            stopAll();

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

    // Load: this callback's processing time against the real-time budget of its block.
    if (numSamples > 0)
    {
        const auto seconds = (double) (juce::Time::getHighResolutionTicks() - startTicks) / ticksPerSecond;
        const auto fraction = (float) (seconds * sampleRate / numSamples);
        if (fraction > load.peak.load (std::memory_order_relaxed))
            load.peak.store (fraction, std::memory_order_relaxed);
        if (fraction > 1.0f)
            load.overloads.fetch_add (1, std::memory_order_relaxed);
    }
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
            auto& c = slots[(size_t) t][(size_t) s];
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
            // a capture that has just finished (a latency tail, an instrument's tail, the fade
            // over the seam) changed the clip after its close: a save made meanwhile is stale
            const bool capturingNow = capturing (c);
            if (st.capturing.load (rl) && ! capturingNow && c.length > 0)
                ++c.contentVersion;
            st.capturing.store (capturingNow, rl);
            st.waitingForBuffers.store (c.state == ClipState::ArmedRecord && c.needsBuffers, rl);
            st.undoPending.store (c.undoPending != 0 || c.undoAfterDub, rl);
            st.wrapPending.store (c.wrapPending, rl);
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
    for (size_t t = 0; t < muteAt.size(); ++t)
        ts.mutePending[t].store (muteAt[t] < 0 ? 0 : muteTo[t] ? 1 : 2, rl);
    {
        uint32_t waiting = 0;
        for (size_t t = 0; t < keysWait.size(); ++t)
            waiting |= keysWait[t] ? 1u << t : 0u;
        keysWaiting.store (waiting, std::memory_order_release);   // (before the selection that comes with it)
    }
    ts.selectedTrack.store (selTrack, std::memory_order_release);
    ts.selectedScene.store (selScene, rl);
    ts.unusedTracks.store (unusedTracks, rl);
    ts.numTracks.store (numTracks, rl);
    ts.numScenes.store (numScenes, rl);
    ts.boardLatency.store (boardLatencyNow(), rl);
    ts.metronomeOn.store (clickOn(), rl);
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
    for (size_t sc = 0; sc < sceneLen.size(); ++sc)
    {
        ts.sceneLength[sc].store (mode == LoopMode::Free ? sceneLen[sc] : 0, rl);
        ts.sceneBpm[sc].store (sceneLen[sc] > 0 ? (sceneTempo[sc] > 0.0 ? sceneTempo[sc] : 0.0) : 0.0, rl);
    }
    ts.activeScene.store (activeScene, rl);
    ts.boardBank.store (boardBank, rl);
    ts.inputPedalGain.store (inputPedalTarget.load (rl), rl);
    ts.wahLatched.store (wahLatch, rl);
    for (size_t sc = 0; sc < sceneMaster.size(); ++sc)
        ts.sceneMasterTrack[sc].store (sceneMaster[sc], rl);
    ts.regionSession.store (region.active ? region.session : 0, rl);
    ts.regionUndone.store (region.undone, rl);
    ts.regionRejects.store (regionRejectCount, rl);
    publishedClock.store (clock, std::memory_order_relaxed);
    ts.blocksProcessed.fetch_add (1, std::memory_order_release);
}

//==============================================================================
// Loop-region editor (audio thread). The edited audio is built on the message thread
// (LoopRegionSession); here buffers are only swapped, with a short crossfade from the
// replaced audio. The record keeps the other version of every clip the edit changed, so
// undo / redo / cancel are pointer swaps too. Work is bounded by kMaxTracks.
//==============================================================================
bool Engine::regionEditable (const Slot& c) const noexcept
{
    const bool capturing = this->capturing (c);
    return (c.state == ClipState::Playing || c.state == ClipState::Stopped) && ! capturing
            && c.undoPending == 0 && ! c.wrapPending && c.audio != nullptr && c.length > 0;
}

void Engine::retireAfterRegionFade (ClipBuffer* b) noexcept
{
    // A fade may still read this buffer for kRegionFadeSeconds. Every block advances the
    // clock by at least one sample, so stamping it that many blocks ahead keeps it alive
    // until the fade is over (renderTrack also ends any fade at regionFadeUntil).
    if (b == nullptr)
        return;
    const auto fade = (uint32_t) std::ceil (kRegionFadeSeconds * sampleRate) + (uint32_t) maxBlock + 2u;
    garbage.push ({ b, transportStatus.blocksProcessed.load (std::memory_order_relaxed) + fade, 0 });
}

void Engine::startRegionFade (Slot& c) noexcept
{
    if (c.state != ClipState::Playing || ! running || c.audio == nullptr || c.length <= 0)
    {
        c.regionFadeLeft = 0;
        c.regionFadeFrom = nullptr;
        return;
    }
    const auto n = std::max (1, (int) std::lround (kRegionFadeSeconds * sampleRate));
    c.regionFadeFrom = c.audio;
    c.regionFadeLength = c.length;
    c.regionFadeChannels = std::min (c.channels, c.audio->numChannels);
    c.regionFadeTotal = n;
    c.regionFadeLeft = n;
    c.regionFadeUntil = clock + n;
}

void Engine::discardRegion() noexcept
{
    for (int i = 0; i < region.count; ++i)
    {
        auto& e = region.entries[(size_t) i];
        if (region.scene >= 0)
        {
            // the region undo / redo these clips offered is gone with the record
            auto& c = slot (e.track, region.scene);
            if (c.audio == e.current && c.layerWritten == 0)
                c.canUndo = c.canRedo = false;
        }
        retireAfterRegionFade (e.heldAudio);
        retireAfterRegionFade (e.heldUndo);
    }
    region = {};
}

bool Engine::regionValid() const noexcept
{
    if (! region.active || region.scene < 0 || region.count <= 0)
        return false;
    for (int i = 0; i < region.count; ++i)
    {
        const auto& e = region.entries[(size_t) i];
        const auto& c = slots[(size_t) e.track][(size_t) region.scene];
        // an overdub layer, a layer undo, a clear or a replacement since the edit ends it
        if (! regionEditable (c) || c.audio != e.current || c.length != e.currentLength || c.layerWritten != 0)
            return false;
    }
    return true;
}

void Engine::regionSwap() noexcept
{
    const auto s = region.scene;
    for (int i = 0; i < region.count; ++i)
    {
        auto& e = region.entries[(size_t) i];
        auto& c = slot (e.track, s);
        cancelTentativeDub (c);
        startRegionFade (c);
        std::swap (c.audio, e.heldAudio);
        std::swap (c.undo, e.heldUndo);
        std::swap (c.length, e.heldLength);
        std::swap (c.exactLen, e.heldExact);
        e.current = c.audio;
        e.currentLength = c.length;
        c.layerWritten = 0;
        c.layerStartIdx = 0;
        ++c.gen;
        ++c.contentVersion;
    }
    if (region.sceneSaved)
    {
        const auto len = sceneLen[(size_t) s];
        const auto tempo = sceneTempo[(size_t) s];
        setSceneLoop (s, region.heldSceneLength, region.heldSceneTempo);
        region.heldSceneLength = len;
        region.heldSceneTempo = tempo;
    }
}

void Engine::regionEdit (const Command& cmd) noexcept
{
    const auto t = cmd.track;
    const auto s = cmd.scene;
    const auto session = (uint64_t) (uint32_t) cmd.layerCount;
    auto& c = slot (t, s);

    if (cmd.flag)
    {
        // first command of an apply: continue this session's record, or start a new one
        const bool same = region.active && region.session == session && region.scene == s && ! region.undone;
        if (! same)
        {
            discardRegion();
            region.active = true;
            region.session = session;
            region.scene = s;
        }
        region.rejected = false;
    }

    RegionEntry* entry = nullptr;
    for (int i = 0; i < region.count; ++i)
        if (region.entries[(size_t) i].track == t)
            entry = &region.entries[(size_t) i];

    bool ok = region.active && region.session == session && region.scene == s && ! region.undone && ! region.rejected
               && regionEditable (c) && cmd.a != nullptr && cmd.b != nullptr && cmd.i64 > 0
               && cmd.a->capacity >= cmd.i64 && cmd.b->capacity >= cmd.i64
               && cmd.a->numChannels >= c.channels && cmd.b->numChannels >= c.channels
               && garbage.getFreeSpace() >= 2 * kMaxTracks + 8;
    if (ok)
        ok = entry != nullptr ? c.audio == entry->current && c.length == entry->currentLength && c.layerWritten == 0
                              : c.audio == cmd.expected && c.gen == cmd.gen && region.count < kMaxTracks;
    if (! ok)
    {
        retire (cmd.a);
        retire (cmd.b);
        region.rejected = region.active && region.session == session;
        ++regionRejectCount;
        return;
    }

    cancelTentativeDub (c);
    startRegionFade (c);
    if (entry != nullptr)
    {
        // a newer version of this session's edit: the record keeps the original
        retireAfterRegionFade (c.audio);
        retireAfterRegionFade (c.undo);
    }
    else
    {
        entry = &region.entries[(size_t) region.count++];
        entry->track = t;
        entry->heldAudio = c.audio;
        entry->heldUndo = c.undo;
        entry->heldLength = c.length;
        entry->heldExact = c.exactLen;
    }

    c.audio = cmd.a;
    c.undo = cmd.b;
    c.length = cmd.i64;
    c.exactLen = cmd.value > 0.0 && std::abs (cmd.value - (double) cmd.i64) < 1.0 ? cmd.value : (double) cmd.i64;
    c.layerWritten = 0;
    c.layerStartIdx = 0;
    c.canUndo = true;    // undo restores the region as it was (see regionUndo)
    c.canRedo = false;
    ++c.gen;
    ++c.contentVersion;
    entry->current = c.audio;
    entry->currentLength = c.length;
}

void Engine::regionScene (const Command& cmd) noexcept
{
    const auto session = (uint64_t) (uint32_t) cmd.layerCount;
    if (! region.active || region.session != session || region.scene != cmd.scene || region.undone
         || region.rejected || mode != LoopMode::Free || cmd.i64 <= 0)
        return;
    if (! region.sceneSaved)
    {
        region.heldSceneLength = sceneLen[(size_t) cmd.scene];
        region.heldSceneTempo = sceneTempo[(size_t) cmd.scene];
        region.sceneSaved = true;
    }
    setSceneLoop (cmd.scene, cmd.i64, cmd.value);
}

void Engine::regionRevert (const Command& cmd) noexcept
{
    const auto session = (uint64_t) (uint32_t) cmd.layerCount;
    if (! region.active || region.session != session)
        return;
    if (! region.undone && regionValid())
        regionSwap();   // the originals go back; the record then holds the edit, which is freed
    discardRegion();
}

bool Engine::regionUndo (int t, int s, bool redo) noexcept
{
    if (! region.active || region.scene != s || region.undone != redo)
        return false;
    bool member = false;
    for (int i = 0; i < region.count; ++i)
        member = member || region.entries[(size_t) i].track == t;
    if (! member)
        return false;
    if (! regionValid())
    {
        discardRegion();   // the clips changed since: their own undo applies
        return false;
    }

    regionSwap();
    region.undone = ! redo;
    for (int i = 0; i < region.count; ++i)
    {
        auto& c = slot (region.entries[(size_t) i].track, s);
        c.canUndo = ! region.undone;
        c.canRedo = region.undone;
    }
    return true;
}
} // namespace lm
