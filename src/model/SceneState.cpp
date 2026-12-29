#include "SceneState.h"
#include "InstrumentTracks.h"
#include "FxStackJson.h"

#include <algorithm>

namespace lm
{
namespace SceneStates
{
namespace
{
FxStackConfig toConfig (const FxState& state)
{
    return state.count > 0 ? FxStackConfig (state.slots.begin(), state.slots.begin() + std::min (state.count, kMaxFxSlots))
                           : trackChain();
}

ProjectInfo::SceneTrack& stored (ProjectInfo& info, int t, int s) { return info.sceneTracks[(size_t) t][(size_t) s]; }

ProjectInfo::SceneTrack read (const ProjectInfo& info, int t, int s)
{
    if (s == info.viewScene)
        return { info.playbackFx[(size_t) t], info.trackMidiInputs[(size_t) t] };
    return info.sceneTracks[(size_t) t][(size_t) s];
}

void write (const Engine& engine, ProjectInfo& info, int t, int s, ProjectInfo::SceneTrack value)
{
    if (s == info.viewScene)
    {
        info.playbackFx[(size_t) t] = value.playbackFx;
        info.trackMidiInputs[(size_t) t] = value.midiInput;
        info.trackFx[(size_t) t] = trackFx (engine, info, t, s);
    }
    stored (info, t, s) = std::move (value);
}

bool sameSettings (const SceneValues& a, const SceneValues& b)
{
    return a.macros == b.macros && a.preset == b.preset && a.pan == b.pan && a.on == b.on && a.liveFx == b.liveFx && a.replayFx == b.replayFx
        && a.replayFxChanges == b.replayFxChanges && a.captureFxChanges == b.captureFxChanges && a.midiInput == b.midiInput
        && a.fx == b.fx;
}

/** The two scenes of the track are the same (cheap: no plugin state is read). */
bool same (const Engine& engine, const ProjectInfo& info, int t, int a, int b)
{
    if (! engine.sameSceneProcessors (t, a, b))
        return false;
    const auto x = read (info, t, a), y = read (info, t, b);
    if (! (x.playbackFx == y.playbackFx))
        return false;
    return engine.getSceneInstrument (t, a) == nullptr
        || (x.midiInput == y.midiInput && sameSettings (engine.sceneValues (t, a), engine.sceneValues (t, b)));
}

void copyPlugins (int track, int scene, int toTrack, int toScene)
{
    const auto& hooks = ProjectIO::pluginHooks();
    if (hooks.copyScene)
        hooks.copyScene (track, scene, toTrack, toScene);
    else if (hooks.copyTrack && track != toTrack)
        hooks.copyTrack (track, toTrack);
}

bool cell (int t, int s) { return t >= 0 && t < kMaxTracks && s >= 0 && s < kMaxScenes; }
} // namespace

int follow (const Engine& engine, ProjectInfo& info)
{
    const auto scene = engine.stateScene();
    if (scene == info.viewScene)
        return scene;
    const auto before = info.viewScene;
    for (int t = 0; t < kMaxTracks; ++t)
    {
        const auto i = (size_t) t;
        stored (info, t, before) = { std::move (info.playbackFx[i]), std::move (info.trackMidiInputs[i]) };
        info.playbackFx[i] = stored (info, t, scene).playbackFx;
        info.trackMidiInputs[i] = stored (info, t, scene).midiInput;
        info.trackFx[i] = trackFx (engine, info, t, scene);
    }
    info.viewScene = scene;
    return scene;
}

const FxStackConfig& playbackFx (const Engine&, const ProjectInfo& info, int track, int scene)
{
    static const FxStackConfig none;
    if (! cell (track, scene))
        return none;
    return scene == info.viewScene ? info.playbackFx[(size_t) track] : info.sceneTracks[(size_t) track][(size_t) scene].playbackFx;
}

FxStackConfig trackFx (const Engine& engine, const ProjectInfo& info, int track, int scene)
{
    juce::ignoreUnused (info);
    return cell (track, scene) && engine.getSceneInstrument (track, scene) != nullptr
               ? toConfig (engine.sceneValues (track, scene).fx) : trackChain();
}

juce::var plugins (const Engine& engine, int track, int scene)
{
    const auto& hooks = ProjectIO::pluginHooks();
    juce::var v;
    if (hooks.saveScene)
        v = hooks.saveScene (track, scene);
    else if (hooks.save && scene == engine.stateScene())
        v = hooks.save (MixerStripKind::Track, track);
    return v.isArray() && v.size() > 0 ? v : juce::var();
}

void loadPlugins (Engine& engine, int track, int scene, const juce::var& v)
{
    const auto& hooks = ProjectIO::pluginHooks();
    if (hooks.loadScene)
        hooks.loadScene (track, scene, v);
    else if (hooks.load && scene == engine.stateScene())
        hooks.load (MixerStripKind::Track, track, v);
}

void ensureChain (Engine& engine, int track)
{
    if (! engine.hasTrackChain (track))
        engine.setTrackChain (track, std::make_unique<MixerFxStack> (trackChain()));
}

void share (Engine& engine, ProjectInfo& info, int track, int from, int to)
{
    follow (engine, info);
    if (! cell (track, from) || ! cell (track, to) || from == to)
        return;
    if (const auto& hooks = ProjectIO::pluginHooks(); hooks.shareScene)
        hooks.shareScene (track, from, to);
    engine.shareSceneState (track, from, to);
    write (engine, info, track, to, read (info, track, from));
}

void spread (Engine& engine, ProjectInfo& info, int track)
{
    const auto from = follow (engine, info);
    for (int s = 0; s < kMaxScenes; ++s)
        share (engine, info, track, from, s);
}

void clear (Engine& engine, ProjectInfo& info, int track, int scene)
{
    const auto active = follow (engine, info);
    if (track < 0 || track >= kMaxTracks)
        return;
    for (int s = 0; s < kMaxScenes; ++s)
        if (scene == kEveryScene || s == (scene < 0 ? active : scene))
        {
            // the instrument goes before its FX and plugins: the audio thread holds those while it
            // fades out (Engine::takeTrackFx)
            engine.clearSceneState (track, s);
            loadPlugins (engine, track, s, {});
            write (engine, info, track, s, {});
        }
    if (engine.hasTrackChain (track) && ! engine.playsInstrumentAnywhere (track))
        engine.setTrackChain (track, nullptr);
}

void copyScene (Engine& engine, ProjectInfo& info, int from, int to)
{
    for (int t = 0; t < kMaxTracks; ++t)
        share (engine, info, t, from, to);
    engine.setSceneMutes (to, engine.sceneMuteMask (from));
    engine.clickTrack().mutes[(size_t) to].store (engine.clickTrack().mutes[(size_t) from].load());
}

void copyCell (Engine& engine, ProjectInfo& info, int track, int scene, int toTrack, int toScene)
{
    follow (engine, info);
    if (! cell (track, scene) || ! cell (toTrack, toScene))
        return;
    if (track == toTrack)
    {
        share (engine, info, track, scene, toScene);
        return;
    }
    auto state = read (info, track, scene);
    const auto values = engine.sceneValues (track, scene);
    if (engine.getSceneInstrument (track, scene) == nullptr)
    {
        clear (engine, info, toTrack, toScene);
    }
    else
    {
        // The instrument comes last: a take that waits for it starts with its first sample
        // (Engine::adoptKeysInstrument), which has to sound through all of its FX.
        ensureChain (engine, toTrack);
        if (toScene == info.viewScene)
            info.trackFx[(size_t) toTrack] = toConfig (values.fx);
        copyPlugins (track, scene, toTrack, toScene);
        if (engine.getSceneInstrument (toTrack, toScene) == nullptr)
            engine.setSceneValues (toTrack, toScene, values);
        InstrumentTracks::fromVar (engine, info, toTrack, InstrumentTracks::toVar (engine, info, track, scene), toScene);
    }
    engine.setScenePlaybackFx (toTrack, toScene, state.playbackFx);
    engine.setSceneValues (toTrack, toScene, values);
    write (engine, info, toTrack, toScene, std::move (state));
}

void copyTrack (Engine& engine, ProjectInfo& info, int source, int target)
{
    follow (engine, info);
    if (source == target || source < 0 || source >= kMaxTracks || target < 0 || target >= kMaxTracks)
        return;
    for (int s = 0; s < kMaxScenes; ++s)
    {
        int like = -1;   // a scene of the source with the same instrument and plugins: the copy shares them too
        for (int n = 0; n < s && like < 0; ++n)
            if (engine.getSceneInstrument (source, n) != nullptr && engine.sameSceneProcessors (source, n, s))
                like = n;
        if (like < 0)
        {
            copyCell (engine, info, source, s, target, s);
            continue;
        }
        share (engine, info, target, like, s);
        auto state = read (info, source, s);
        engine.setScenePlaybackFx (target, s, state.playbackFx);
        engine.setSceneValues (target, s, engine.sceneValues (source, s));
        write (engine, info, target, s, std::move (state));
    }
}

void setGridSize (Engine& engine, ProjectInfo& info, int tracks, int scenes)
{
    const auto active = follow (engine, info);
    tracks = juce::jlimit (1, kMaxTracks, tracks);
    scenes = juce::jlimit (1, kMaxScenes, scenes);
    for (int s = engine.transport().numScenes.load(); s < scenes; ++s)
    {
        for (int t = 0; t < kMaxTracks; ++t)
            share (engine, info, t, active, s);
        engine.clickTrack().mutes[(size_t) s].store (engine.clickTrack().mutes[(size_t) active].load());
    }
    Command c;
    c.type = Command::Type::SetGridSize;
    c.track = tracks;
    c.scene = scenes;
    c.i64 = TrackSlots { tracks, engine.trackSlots().unused }.trimmed().unused;
    engine.post (c);
}

//==============================================================================
juce::var toVar (const Engine& engine, const ProjectInfo& info, int track)
{
    const auto active = info.viewScene;
    const auto count = engine.transport().numScenes.load();
    bool differs = false;
    for (int s = 0; s < count && ! differs; ++s)
        differs = ! same (engine, info, track, active, s);
    if (! differs)
        return {};
    juce::Array<juce::var> list;
    for (int s = 0; s < count; ++s)
    {
        int like = -1;
        for (int n = 0; n < s && like < 0; ++n)
            if (same (engine, info, track, n, s))
                like = n;
        auto* o = new juce::DynamicObject();
        juce::var entry (o);
        if (like >= 0)
        {
            o->setProperty ("sameAs", like);
            list.add (entry);
            continue;
        }
        const auto state = read (info, track, s);
        if (! state.playbackFx.empty())
            o->setProperty ("playbackFx", ProjectIO::fxStackToJson (state.playbackFx));
        if (engine.getSceneInstrument (track, s) != nullptr)
        {
            // a plugin several scenes share is read once (its state can be large)
            juce::var plugin;
            for (int n = 0; n < s && plugin.isVoid(); ++n)
                if (engine.sceneInstrument (track, n) == engine.sceneInstrument (track, s))
                    plugin = list.getReference (n).getProperty ("instrument", {}).getProperty ("plugin", {});
            const auto values = engine.sceneValues (track, s);
            o->setProperty ("instrument", InstrumentTracks::toVar (engine, info, track, s, plugin));
            o->setProperty ("liveFx", values.liveFx);
            o->setProperty ("replayFx", values.replayFx);
            o->setProperty ("captureFxChanges", values.captureFxChanges);
            o->setProperty ("replayFxChanges", values.replayFxChanges);
            o->setProperty ("fx", ProjectIO::fxStackToJson (toConfig (values.fx)));
            juce::var inserts;
            for (int n = 0; n < s && inserts.isVoid(); ++n)
                if (engine.getSceneInserts (track, s) != nullptr && engine.getSceneInserts (track, n) == engine.getSceneInserts (track, s))
                    inserts = list.getReference (n).getProperty ("plugins", {});
            if (inserts.isVoid())
                inserts = plugins (engine, track, s);
            if (inserts.isArray())
                o->setProperty ("plugins", inserts);
        }
        list.add (o->getProperties().isEmpty() ? juce::var() : entry);
    }
    return list;
}

Saved saved (const juce::var& track, int scene)
{
    const auto* list = track.getProperty ("sceneStates", {}).getArray();
    if (list == nullptr || list->isEmpty())
        return scene == 0 ? Saved { track, -1 } : Saved { {}, 0 };
    if (scene >= list->size())
        return { {}, 0 };   // (a scene the project does not have)
    const auto& entry = list->getReference (scene);
    if (entry.hasProperty ("sameAs"))
        if (const auto like = (int) entry.getProperty ("sameAs", -1); like >= 0 && like < scene)
            return { {}, like };
    return { entry, -1 };
}

juce::var only (const juce::var& settings, int scene)
{
    auto copy = settings.clone();
    if (const auto* tracks = copy.getProperty ("tracks", {}).getArray())
        for (const auto& track : *tracks)
        {
            auto* o = track.getDynamicObject();
            if (o == nullptr || ! track.getProperty ("sceneStates", {}).isArray())
                continue;
            auto from = saved (track, scene);
            while (from.sameAs >= 0)
                from = saved (track, from.sameAs);
            const auto state = from.state;
            for (const auto* key : { "instrument", "liveFx", "replayFx", "captureFxChanges", "replayFxChanges", "fx", "plugins", "playbackFx" })
            {
                o->removeProperty (key);
                if (state.hasProperty (key))
                    o->setProperty (key, state.getProperty (key, {}));
            }
            o->removeProperty ("sceneStates");
        }
    return copy;
}

//==============================================================================
void giveKeysInstrument (Engine& engine, ProjectInfo& info, int track, int scene, int focus, ProjectInfo::KeptState* kept)
{
    const auto active = follow (engine, info);
    if (! cell (track, scene) || engine.getSceneInstrument (track, scene) != nullptr)
        return;
    const auto numTracks = engine.transport().numTracks.load(), numScenes = engine.transport().numScenes.load();
    int fromTrack = -1, fromScene = -1;
    const auto nearest = [&] (int t)
    {
        for (int d = 0; d < numScenes && fromTrack < 0; ++d)
            for (const auto s : { scene - d, scene + d })
                if (fromTrack < 0 && s >= 0 && s < numScenes && engine.getSceneInstrument (t, s) != nullptr)
                {
                    fromTrack = t;
                    fromScene = s;
                }
    };
    if (focus >= 0 && focus < kMaxTracks && focus != track && engine.getSceneInstrument (focus, active) != nullptr)
    {
        fromTrack = focus;
        fromScene = active;
    }
    nearest (track);
    for (int d = 1; d < numTracks && fromTrack < 0; ++d)
        for (const auto t : { track - d, track + d })
            if (fromTrack < 0 && t >= 0 && t < numTracks)
                nearest (t);

    const auto successor = InstrumentTracks::becomeInstrument (engine, info, track, scene);
    if (fromTrack < 0)
        InstrumentTracks::setInstrument (engine, info, track, InstrumentPresets::defaultIndex(), nullptr, true, scene);
    else
        copyCell (engine, info, fromTrack, fromScene, track, scene);
    // a playback stack belongs to the loops of the cell it was set for: the cell is empty, and what
    // it plays from now on is an instrument (the kept state holds the stack for an undo)
    engine.setScenePlaybackFx (track, scene, {});
    auto state = read (info, track, scene);
    state.playbackFx.clear();
    if (fromTrack >= 0 && fromTrack != track && fromScene == scene)
    {
        // a keyboard plays every track bound to it: the binding moves, so only the new one sounds
        auto values = engine.sceneValues (fromTrack, fromScene);
        if (kept != nullptr && values.midiInput != 0)
        {
            kept->boundTrack = fromTrack;
            kept->boundInput = values.midiInput;
        }
        values.midiInput = 0;
        engine.setSceneValues (fromTrack, fromScene, values);
        auto source = read (info, fromTrack, fromScene);
        if (kept != nullptr)
            kept->boundName = source.midiInput;
        source.midiInput.clear();
        write (engine, info, fromTrack, fromScene, std::move (source));
    }
    write (engine, info, track, scene, std::move (state));
    InstrumentTracks::becameInstrument (engine, track, scene, successor);
}

juce::String pressChanged (Engine& engine, ProjectInfo& info, const Engine::UiRequest& request)
{
    const auto t = request.track, s = request.scene;
    follow (engine, info);
    if (! cell (t, s))
        return {};
    auto& kept = info.keptStates[(size_t) t];
    const auto& hooks = ProjectIO::pluginHooks();
    const auto trackName = info.trackNames[(size_t) t].isEmpty() ? "Track " + juce::String (t + 1) : info.trackNames[(size_t) t];
    if (request.instance == Engine::kKindUndone)
    {
        if (! kept || kept->scene != s)
            return {};
        const auto was = std::move (*kept);
        kept.reset();
        const bool instrument = engine.keptInstrument (t) != nullptr;
        const auto monitors = engine.monitorState (s, engine.trackSlots());
        if (instrument)
            ensureChain (engine, t);
        if (hooks.restoreScene)
            hooks.restoreScene (t, s);
        else
            loadPlugins (engine, t, s, was.plugins);
        engine.restoreSceneState (t, s);
        engine.setScenePlaybackFx (t, s, was.state.playbackFx);
        write (engine, info, t, s, was.state);
        if (engine.hasTrackChain (t) && ! engine.playsInstrumentAnywhere (t))
            engine.setTrackChain (t, nullptr);
        if (const auto b = was.boundTrack; b >= 0 && engine.getSceneInstrument (b, s) != nullptr
                                           && engine.sceneValues (b, s).midiInput == 0)
        {
            // the keyboard it was bound to plays the track it came from again
            auto values = engine.sceneValues (b, s);
            values.midiInput = was.boundInput;
            engine.setSceneValues (b, s, values);
            auto source = read (info, b, s);
            source.midiInput = was.boundName;
            write (engine, info, b, s, std::move (source));
        }
        info.audioMonitorBeforeInstrument[(size_t) t] = was.audioMonitor;
        if (s == engine.stateScene())
        {
            // its MON as before the press, and the MON it took from (or left to) another track
            const auto read = engine.monitorState (s, engine.trackSlots());
            auto now = read;
            now.on = was.monitor ? now.on | (1u << t) : now.on & ~(1u << t);
            engine.settleMonitors (monitors, now, engine.transport().selectedTrack.load());
            engine.postMonitors (read, now);
        }
        return trackName + (instrument ? " plays its instrument again in this scene" : " is an audio track again in this scene");
    }

    ProjectInfo::KeptState was;
    was.scene = s;
    was.state = read (info, t, s);
    was.audioMonitor = info.audioMonitorBeforeInstrument[(size_t) t];
    was.monitor = request.instance == Engine::kBecameAudio ? engine.monitorOfKind (t, true) : engine.monitorOfKind (t, false);
    if (! hooks.keepScene)
        was.plugins = plugins (engine, t, s);
    else
        hooks.keepScene (t, s);
    engine.keepSceneState (t, s);
    kept = std::move (was);
    if (request.instance == Engine::kBecameAudio)
    {
        const auto before = engine.monitorState (s, engine.trackSlots());
        InstrumentTracks::leaveInstrument (engine, info, t, s);
        // The player had its MON off as an audio track, so it does not keep the MON the press or its
        // selection took: the track that had it goes on monitoring the input.
        if (const auto& p = engine.trackParams (t); s == engine.stateScene() && ((before.on >> t) & 1u) != 0 && ! p.monitor.load())
            if (const int from = before.from[(size_t) t]; from >= 0 && ((before.used & before.audio) >> from & 1u) != 0
                                                          && engine.sameTrackInput (from, t))
                engine.setTrackMonitor (from, true);
        // it monitors its input now. Nobody did before: nobody takes that over when it leaves again
        bool held = false;
        for (int u = 0; u < kMaxTracks; ++u)
            held = held || ((((before.used & before.audio & before.on) >> u) & 1u) != 0 && engine.sameTrackInput (u, t));
        if (! held && s == engine.stateScene())
        {
            const auto read = engine.monitorState (s, engine.trackSlots());
            auto now = read;
            now.from[(size_t) t] = Engine::kNobodyHeld;
            engine.postMonitors (read, now);
        }
        return trackName + " records the input: an audio track in this scene";
    }
    giveKeysInstrument (engine, info, t, s, request.keysTrack, &*kept);
    return trackName + " records " + InstrumentTracks::describe (engine, t) + ": an instrument track in this scene";
}

void service (Engine& engine, ProjectInfo& info)
{
    for (int t = 0; t < kMaxTracks; ++t)
        if (auto& kept = info.keptStates[(size_t) t])
        {
            const auto state = engine.slotStatus (t, kept->scene).getState();
            if (state != ClipState::Playing && state != ClipState::Stopped && state != ClipState::Overdubbing)
                continue;
            kept.reset();
            engine.dropKeptState (t);
            if (const auto& hooks = ProjectIO::pluginHooks(); hooks.dropKept)
                hooks.dropKept (t);
        }
}
} // namespace SceneStates
} // namespace lm
