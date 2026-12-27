#include "SceneMerge.h"
#include "SceneState.h"

#include "../engine/VolumeLaw.h"

#include <algorithm>
#include <cmath>

namespace lm::SceneMerge
{
namespace
{
/** A track fader / pan below this (about -26 dB on a side) cannot be divided out of the mix. */
constexpr float kLeastTargetGain = 0.05f;

bool takeInProgress (ClipState state)
{
    return state == ClipState::ArmedRecord || state == ClipState::Recording || state == ClipState::Overdubbing;
}
}

void addRepeating (std::vector<float>& dst, const std::vector<float>& src, int64_t length, double period, float gain)
{
    if (gain == 0.0f || length <= 0 || src.empty())
        return;
    const auto total = (int64_t) dst.size();
    const auto step = period >= 1.0 ? period : (double) length;
    for (int64_t pass = 0;; ++pass)
    {
        const auto start = (int64_t) std::llround ((double) pass * step);
        if (start >= total)
            break;
        const auto next = (int64_t) std::llround ((double) (pass + 1) * step);
        const auto count = std::min<int64_t> ({ length, total - start, std::max<int64_t> (1, next - start),
                                                (int64_t) src.size() });
        for (int64_t i = 0; i < count; ++i)
            dst[(size_t) (start + i)] += src[(size_t) i] * gain;
    }
}

int loopCount (const Engine& engine, int scene)
{
    int n = 0;
    for (int t = 0, nt = engine.transport().numTracks.load(); t < nt; ++t)
        if (engine.slotStatus (t, scene).getState() != ClipState::Empty)
            ++n;
    return n;
}

std::unique_ptr<Prepared> prepare (Engine& engine, const ProjectInfo& info, int scene, bool needTwo, juce::String& error)
{
    return prepare (engine, info, scene, needTwo, error, Options {});
}

std::unique_ptr<Prepared> prepare (Engine& engine, const ProjectInfo& info, int scene, bool needTwo, juce::String& error,
                                   const Options& options)
{
    const auto& ts = engine.transport();
    const auto numTracks = ts.numTracks.load();
    if (scene < 0 || scene >= ts.numScenes.load())
    {
        error = "No such scene.";
        return nullptr;
    }

    std::vector<int> tracks;
    bool anySolo = false;
    for (int t = 0; t < numTracks; ++t)
    {
        anySolo = anySolo || engine.trackParams (t).solo.load();
        const auto state = engine.slotStatus (t, scene).getState();
        if (takeInProgress (state) || engine.slotStatus (t, scene).capturing.load())
        {
            error = "A loop in this scene is still recording: finish it first.";
            return nullptr;
        }
        if (state != ClipState::Empty)
            tracks.push_back (t);
    }
    if (tracks.empty())
    {
        error = "This scene has no loops.";
        return nullptr;
    }
    if (needTwo && tracks.size() < 2)
    {
        error = "This scene has only one loop: there is nothing to merge.";
        return nullptr;
    }

    auto out = std::make_unique<Prepared>();
    out->scene = scene;
    out->targetTrack = options.targetTrack >= 0 && options.targetTrack < numTracks ? options.targetTrack : tracks.front();
    const auto& target = engine.trackParams (out->targetTrack);
    {
        // the clip will play on the target track: its own fader, pan and layer gain (1 here) apply again
        const auto vol = VolumeLaw::clampTrackGain (target.volume.load());
        const auto pan = target.pan.load();
        const auto dl = vol * std::min (1.0f, 1.0f - pan), dr = vol * std::min (1.0f, 1.0f + pan);
        out->targetResets = dl < kLeastTargetGain || dr < kLeastTargetGain;
    }
    const auto targetGain = [&] (bool left)
    {
        if (out->targetResets)
            return 1.0f;
        const auto vol = VolumeLaw::clampTrackGain (target.volume.load());
        const auto pan = target.pan.load();
        return vol * std::min (1.0f, left ? 1.0f - pan : 1.0f + pan);
    };
    const auto dl = targetGain (true), dr = targetGain (false);
    out->targetLeft = dl;
    out->targetRight = dr;
    out->targetMuted = engine.sceneMuted (out->targetTrack, scene) || (anySolo && ! target.solo.load());

    for (const auto t : tracks)
    {
        ClipSnapshot snap;
        if (! engine.readClip (t, scene, snap) || snap.audio == nullptr || snap.length <= 0)
            continue;
        if (t == out->targetTrack)
            out->wasPlaying = snap.state == ClipState::Playing;
        out->anyPlaying = out->anyPlaying || snap.state == ClipState::Playing;
        if (snap.length > out->length)
        {
            out->length = snap.length;
            out->exactLength = snap.exactLength;
        }
        if (t != out->targetTrack)
            out->clearTracks.push_back (t);

        const auto& params = engine.trackParams (t);
        const bool silent = engine.sceneMuted (t, scene) ||   // its mute in this scene
                            (anySolo && ! params.solo.load());
        if (silent && ! options.keepSilent)
            continue;   // silent in the scene: nothing to add to the mix

        Prepared::Source source;
        source.track = t;
        source.silent = silent;
        source.length = snap.length;
        source.exactLength = snap.exactLength > 0.0 ? snap.exactLength : (double) snap.length;
        source.channels = std::clamp (snap.channels, 1, 2);
        source.gen = snap.gen;
        const auto vol = VolumeLaw::clampTrackGain (params.volume.load());
        const auto pan = params.pan.load();
        source.gainL = vol * std::min (1.0f, 1.0f - pan) / dl;
        source.gainR = vol * std::min (1.0f, 1.0f + pan) / dr;
        source.volume = vol;
        source.pan = pan;

        const auto length = (size_t) snap.length;
        const auto layers = 1.0f / (float) std::max (1, snap.layerCount);
        source.left.assign (snap.audio->channel (0), snap.audio->channel (0) + length);
        if (source.channels > 1)
            source.right.assign (snap.audio->channel (1), snap.audio->channel (1) + length);
        for (auto* channel : { &source.left, &source.right })
            for (auto& v : *channel)
                v *= layers;   // as the loop plays: its overdub layers averaged

        // The destination's own override remains on its output after a merge.
        // Only print overrides on tracks that leave that output path.
        const bool replay = SceneStates::playbackFx (engine, info, t, scene).empty() ? engine.replaysTrackFx (t, scene, *snap.audio)
                                                                : t != out->targetTrack;
        if (replay)
        {
            source.print = engine.beginReplayPrint (t, scene, ProjectIO::liveTrackFx (engine, info, t, scene));
            if (source.print == nullptr)
                out->pluginsDry = true;   // plug-in inserts cannot run off the audio thread: the loop comes in dry
        }
        out->sources.push_back (std::move (source));
    }

    if (out->sources.empty())
    {
        error = options.keepSilent ? "This scene has no loops." : "Every loop in this scene is muted: there is nothing to hear to merge.";
        return nullptr;
    }
    return out;
}

void printSource (Prepared::Source& s, std::vector<float>& left, std::vector<float>& right)
{
    std::vector<float> wetL, wetR;
    const bool printed = s.print != nullptr && Engine::finishReplayPrint (*s.print, wetL, wetR)
                          && (int64_t) wetL.size() >= s.length && (int64_t) wetR.size() >= s.length;
    if (printed)
    {
        left = std::move (wetL);
        right = std::move (wetR);
    }
    else
    {
        right = s.channels > 1 ? std::move (s.right) : s.left;
        left = std::move (s.left);
    }
    left.resize ((size_t) s.length, 0.0f);
    right.resize ((size_t) s.length, 0.0f);
    s.print.reset();
    s.left = {};
    s.right = {};
}

void render (Prepared& p)
{
    p.left.assign ((size_t) p.length, 0.0f);
    p.right.assign ((size_t) p.length, 0.0f);
    for (auto& s : p.sources)
    {
        std::vector<float> l, r;
        printSource (s, l, r);
        if (s.silent)
            continue;
        addRepeating (p.left, l, s.length, s.exactLength, s.gainL);
        addRepeating (p.right, r, s.length, s.exactLength, s.gainR);
    }
}

bool commit (Engine& engine, ProjectInfo& info, Prepared& p, bool newScene, int& scene, juce::String& error)
{
    scene = -1;
    if ((int64_t) p.left.size() != p.length || p.length <= 0)
    {
        error = "The merge did not render.";
        return false;
    }
    // the loops must still be the ones that were mixed
    for (const auto& s : p.sources)
    {
        ClipSnapshot snap;
        if (! engine.readClip (s.track, p.scene, snap) || snap.gen != s.gen)
        {
            error = "The scene changed while it was merging: nothing was changed.";
            return false;
        }
    }
    for (const auto t : p.clearTracks)
        if (takeInProgress (engine.slotStatus (t, p.scene).getState()))
        {
            error = "A loop in this scene started recording: nothing was changed.";
            return false;
        }

    const auto& ts = engine.transport();
    auto dest = p.scene;
    if (newScene)
    {
        dest = ProjectIO::duplicateTargetScene (engine, info, p.scene);
        if (dest < 0)
        {
            error = "No room for another scene: clear one first.";
            return false;
        }
    }

    const float* ptrs[2] = { p.left.data(), p.right.data() };
    if (! engine.installClip (p.targetTrack, dest, ptrs, 2, p.length, p.exactLength, 1, nullptr, true))
    {
        error = "Not enough memory for the merged loop.";
        return false;
    }
    const auto sourceLength = ts.sceneLength[(size_t) p.scene].load();
    const auto sourceBpm = ts.sceneBpm[(size_t) p.scene].load();

    auto post = [&engine] (Command::Type type, int track, int s, int64_t i64 = 0, double value = 0.0)
    {
        Command c;
        c.type = type;
        c.track = track;
        c.scene = s;
        c.i64 = i64;
        c.value = value;
        engine.post (c);
    };

    info.clipNames[(size_t) p.targetTrack][(size_t) dest] = "Merged loop";
    info.loopStacks[(size_t) p.targetTrack][(size_t) dest] = nullptr;   // a loop stack that was here is merged in
    if (newScene)
    {
        // install gave the new scene the merged loop's length; the scene keeps the length rules of the original
        if (sourceLength > 0)
            post (Command::Type::SetSceneLoop, 0, dest, sourceLength, sourceBpm);
        post (Command::Type::SetSceneMaster, p.targetTrack, dest);
        info.sceneNames[(size_t) dest] = info.sceneNames[(size_t) p.scene] + " merged";
        // the new scene mutes what the original mutes, but the merged loop is heard: it stands in
        // for the loops that were (after the grid change duplicateTargetScene posted)
        engine.setSceneMutes (dest, engine.sceneMuteMask (p.scene) & ~(1u << p.targetTrack));
    }
    else
    {
        for (const auto t : p.clearTracks)
        {
            post (Command::Type::Clear, t, dest);
            info.clipNames[(size_t) t][(size_t) dest] = {};
            info.loopStacks[(size_t) t][(size_t) dest] = nullptr;
        }
        if (p.targetResets)
        {
            auto& params = engine.trackParams (p.targetTrack);
            params.volume.store (1.0f);
            params.pan.store (0.0f);
        }
        if (p.targetMuted)
        {
            // the merged loop stands in for the loops that were heard: it must be heard too
            auto& params = engine.trackParams (p.targetTrack);
            engine.setSceneMute (p.targetTrack, p.scene, false);   // in the merged scene
            bool anySolo = false;
            for (int t = 0, nt = ts.numTracks.load(); t < nt; ++t)
                anySolo = anySolo || engine.trackParams (t).solo.load();
            if (anySolo)
                params.solo.store (true);
        }
        if (sourceLength > 0)
            post (Command::Type::SetSceneMaster, p.targetTrack, dest);
        if (p.wasPlaying)
            post (Command::Type::Launch, p.targetTrack, dest);   // the install left it stopped: it plays on
    }
    scene = dest;
    return true;
}

bool merge (Engine& engine, ProjectInfo& info, int scene, bool newScene, juce::String& error, int* landedScene)
{
    auto p = prepare (engine, info, scene, ! newScene, error);
    if (p == nullptr)
        return false;
    render (*p);
    int landed = -1;
    const bool ok = commit (engine, info, *p, newScene, landed, error);
    if (landedScene != nullptr)
        *landedScene = landed;
    return ok;
}
}
