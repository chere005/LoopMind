#include "LoopStack.h"
#include "SceneState.h"
#include "MidiTakes.h"
#include "ProjectMigration.h"

#include "../engine/VolumeLaw.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>

namespace lm
{
std::shared_ptr<LoopStack> LoopStack::clone() const
{
    auto copy = std::make_shared<LoopStack> (*this);
    copy->tag = copy->pendingTag = 0;
    copy->pendingBlock = 0;
    copy->pendingRevision = 0;
    copy->rendering = false;
    return copy;
}

namespace LoopStacks
{
namespace
{
/** A posted mix the engine has not shown after this many blocks was refused (the clip changed). */
constexpr uint32_t kPendingBlocks = 16;

bool takeInProgress (ClipState state)
{
    return state == ClipState::ArmedRecord || state == ClipState::Recording || state == ClipState::Overdubbing;
}

void post (Engine& engine, Command::Type type, int track, int scene, int64_t i64 = 0, double value = 0.0)
{
    Command c;
    c.type = type;
    c.track = track;
    c.scene = scene;
    c.i64 = i64;
    c.value = value;
    engine.post (c);
}

juce::String trackName (const ProjectInfo& info, int t)
{
    const auto& name = info.trackNames[(size_t) t];
    return name.isNotEmpty() ? name : "Track " + juce::String (t + 1);
}

/** What the slot holds now, as far as a stack cares. */
struct SlotView
{
    bool clip = false;        // a playing / stopped / overdubbing clip
    uint32_t tag = 0;
    int layers = 0;
    int64_t length = 0;
};

SlotView view (const Engine& engine, int t, int s)
{
    SlotView v;
    ClipSnapshot snap;
    if (! engine.readClip (t, s, snap))
        return v;
    v.clip = snap.state == ClipState::Playing || snap.state == ClipState::Stopped || snap.state == ClipState::Overdubbing;
    v.tag = snap.audio->stackTag;
    v.layers = snap.layerCount;
    v.length = snap.length;
    return v;
}

/** The slot plays this stack's mix `tag` untouched (no overdub layer, same length). */
bool holds (const SlotView& v, uint32_t tag, const LoopStack& st)
{
    return tag != 0 && v.clip && v.tag == tag && v.layers <= 1 && v.length == st.length;
}
}

uint32_t newTag()
{
    static std::atomic<uint32_t> next { 1 };
    auto t = next.fetch_add (1);
    if (t == 0)
        t = next.fetch_add (1);
    return t;
}

void memberGains (const LoopStack& st, const LoopStackMember& m, float& left, float& right)
{
    if (m.muted)
    {
        left = right = 0.0f;
        return;
    }
    const auto vol = VolumeLaw::clampTrackGain (m.volume);
    const auto pan = std::clamp (m.pan, -1.0f, 1.0f);
    // SceneMerge's balance law, against the target's gains when the stack was made
    left = vol * std::min (1.0f, 1.0f - pan) / std::max (1.0e-6f, st.refLeft);
    right = vol * std::min (1.0f, 1.0f + pan) / std::max (1.0e-6f, st.refRight);
}

void renderMix (const LoopStack& st, std::vector<float>& left, std::vector<float>& right)
{
    left.assign ((size_t) std::max<int64_t> (0, st.length), 0.0f);
    right.assign ((size_t) std::max<int64_t> (0, st.length), 0.0f);
    for (const auto& m : st.members)
    {
        if (m.audio == nullptr || m.audio->empty() || m.length <= 0)
            continue;
        float gl = 0.0f, gr = 0.0f;
        memberGains (st, m, gl, gr);
        const auto& l = (*m.audio)[0];
        const auto& r = (*m.audio)[std::min<size_t> (1, m.audio->size() - 1)];
        const auto period = m.exactLength > 0.0 ? m.exactLength : (double) m.length;
        SceneMerge::addRepeating (left, l, m.length, period, gl);
        SceneMerge::addRepeating (right, r, m.length, period, gr);
    }
}

LoopStack* find (const ProjectInfo& info, int track, int scene)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return nullptr;
    return info.loopStacks[(size_t) track][(size_t) scene].get();
}

//==============================================================================
std::unique_ptr<SceneDrop> prepareDrop (Engine& engine, const ProjectInfo& info, int sourceScene, int track, int scene,
                                        juce::String& error)
{
    const auto& ts = engine.transport();
    if (track < 0 || track >= ts.numTracks.load() || scene < 0 || scene >= ts.numScenes.load())
    {
        error = "No such cell.";
        return nullptr;
    }
    if (takeInProgress (engine.slotStatus (track, scene).getState()) || engine.slotStatus (track, scene).capturing.load())
    {
        error = "That slot is recording or overdubbing - drop it somewhere else.";
        return nullptr;
    }
    SceneMerge::Options options;
    options.targetTrack = track;
    options.keepSilent = true;
    auto prepared = SceneMerge::prepare (engine, info, sourceScene, false, error, options);
    if (prepared == nullptr)
        return nullptr;

    auto drop = std::make_unique<SceneDrop>();
    drop->track = track;
    drop->scene = scene;
    drop->inPlace = scene == sourceScene;
    const auto& sceneName = info.sceneNames[(size_t) sourceScene];
    drop->name = sceneName.isNotEmpty() ? sceneName : "Scene " + juce::String (sourceScene + 1);
    for (const auto& s : prepared->sources)
        drop->memberNames.push_back (trackName (info, s.track));
    drop->prepared = std::move (prepared);
    return drop;
}

void renderDrop (SceneDrop& d)
{
    auto& p = *d.prepared;
    auto st = std::make_shared<LoopStack>();
    st->refLeft = p.targetLeft;
    st->refRight = p.targetRight;
    st->length = p.length;
    st->exactLength = p.exactLength > 0.0 ? p.exactLength : (double) p.length;
    st->sourceScene = p.scene;
    for (size_t i = 0; i < p.sources.size(); ++i)
    {
        auto& s = p.sources[i];
        std::vector<float> l, r;
        SceneMerge::printSource (s, l, r);
        LoopStackMember m;
        m.name = i < d.memberNames.size() ? d.memberNames[i] : juce::String();
        m.sourceTrack = s.track;
        m.length = s.length;
        m.exactLength = s.exactLength;
        m.volume = s.volume;
        m.pan = s.pan;
        m.muted = s.silent;
        auto audio = std::make_shared<std::vector<std::vector<float>>>();
        audio->push_back (std::move (l));
        audio->push_back (std::move (r));
        m.audio = std::move (audio);
        st->members.push_back (std::move (m));
    }
    renderMix (*st, d.left, d.right);
    d.stack = std::move (st);
}

bool commitDrop (Engine& engine, ProjectInfo& info, SceneDrop& d, juce::String& error)
{
    auto& p = *d.prepared;
    if (d.stack == nullptr || (int64_t) d.left.size() != p.length || p.length <= 0)
    {
        error = "The stack did not render.";
        return false;
    }
    for (const auto& s : p.sources)
    {
        ClipSnapshot snap;
        if (! engine.readClip (s.track, p.scene, snap) || snap.gen != s.gen)
        {
            error = "The scene changed while it was stacking: nothing was changed.";
            return false;
        }
    }
    const auto busy = [&engine] (int t, int s)
    {
        return takeInProgress (engine.slotStatus (t, s).getState()) || engine.slotStatus (t, s).capturing.load();
    };
    if (busy (d.track, d.scene))
    {
        error = "That slot started recording: nothing was changed.";
        return false;
    }
    if (d.inPlace)
        for (const auto t : p.clearTracks)
            if (busy (t, p.scene))
            {
                error = "A loop in this scene started recording: nothing was changed.";
                return false;
            }

    const auto tag = newTag();
    const float* ptrs[2] = { d.left.data(), d.right.data() };
    if (! engine.installClip (d.track, d.scene, ptrs, 2, p.length, p.exactLength, 1, nullptr, true, tag))
    {
        error = "Not enough memory for the loop stack.";
        return false;
    }
    auto& st = *d.stack;
    st.pendingTag = tag;
    st.pendingBlock = engine.transport().blocksProcessed.load();
    st.pendingRevision = st.revision;
    info.loopStacks[(size_t) d.track][(size_t) d.scene] = d.stack;
    info.clipNames[(size_t) d.track][(size_t) d.scene] = d.name;

    if (d.inPlace)
    {
        const auto& ts = engine.transport();
        for (const auto t : p.clearTracks)
        {
            if (t == d.track)
                continue;
            post (engine, Command::Type::Clear, t, d.scene);
            info.clipNames[(size_t) t][(size_t) d.scene] = {};
            info.loopStacks[(size_t) t][(size_t) d.scene] = nullptr;
        }
        auto& params = engine.trackParams (d.track);
        if (p.targetResets)
        {
            params.volume.store (1.0f);
            params.pan.store (0.0f);
        }
        if (p.targetMuted)
        {
            // the stack stands in for the loops that were heard: it must be heard too (SceneMerge)
            engine.setSceneMute (d.track, d.scene, false);   // in the scene it stands in for
            bool anySolo = false;
            for (int t = 0, nt = ts.numTracks.load(); t < nt; ++t)
                anySolo = anySolo || engine.trackParams (t).solo.load();
            if (anySolo)
                params.solo.store (true);
        }
        if (ts.sceneLength[(size_t) d.scene].load() > 0)
            post (engine, Command::Type::SetSceneMaster, d.track, d.scene);
        if (p.anyPlaying)
            post (engine, Command::Type::Launch, d.track, d.scene);   // the install left it stopped: it plays on
    }
    return true;
}

bool dropScene (Engine& engine, ProjectInfo& info, int sourceScene, int track, int scene, juce::String& error)
{
    auto d = prepareDrop (engine, info, sourceScene, track, scene, error);
    if (d == nullptr)
        return false;
    renderDrop (*d);
    return commitDrop (engine, info, *d, error);
}

//==============================================================================
bool setMember (ProjectInfo& info, int track, int scene, int index, float volume, float pan, bool muted)
{
    auto* st = find (info, track, scene);
    if (st == nullptr || index < 0 || index >= (int) st->members.size())
        return false;
    auto& m = st->members[(size_t) index];
    volume = VolumeLaw::clampTrackGain (volume);
    pan = std::clamp (pan, -1.0f, 1.0f);
    if (m.volume == volume && m.pan == pan && m.muted == muted)
        return true;
    m.volume = volume;
    m.pan = pan;
    m.muted = muted;
    ++st->revision;
    return true;
}

bool installRemix (Engine& engine, ProjectInfo& info, int track, int scene, const std::shared_ptr<LoopStack>& stack,
                   uint64_t revision, const std::vector<float>& left, const std::vector<float>& right)
{
    if (stack == nullptr || info.loopStacks[(size_t) track][(size_t) scene] != stack)
        return false;   // moved, cleared or replaced meanwhile
    stack->rendering = false;
    if (! holds (view (engine, track, scene), stack->tag, *stack) || (int64_t) left.size() != stack->length)
        return false;
    const auto tag = newTag();
    const float* ptrs[2] = { left.data(), right.data() };
    if (! engine.fadeSwapClip (track, scene, ptrs, 2, stack->length, tag))
        return false;
    stack->pendingTag = tag;
    stack->pendingBlock = engine.transport().blocksProcessed.load();
    stack->pendingRevision = revision;
    return true;
}

bool remixNow (Engine& engine, ProjectInfo& info, int track, int scene)
{
    const auto stack = info.loopStacks[(size_t) track][(size_t) scene];
    if (stack == nullptr || stack->tag == 0 || stack->pendingTag != 0)
        return false;
    std::vector<float> l, r;
    renderMix (*stack, l, r);
    return installRemix (engine, info, track, scene, stack, stack->revision, l, r);
}

void service (const Engine& engine, ProjectInfo& info, std::vector<std::pair<int, int>>* flattened,
              std::vector<std::pair<int, int>>* keptMoves)
{
    const auto blocks = engine.transport().blocksProcessed.load();

    // 0. a grid move's source: its name goes once the engine has cleared it. One still there when
    //    the clear has surely been handled was kept (it changed first): the move became a copy.
    std::erase_if (info.pendingMoves, [&] (const ProjectInfo::PendingMove& m)
    {
        if (m.track < 0 || m.track >= kMaxTracks || m.scene < 0 || m.scene >= kMaxScenes)
            return true;
        if (engine.slotStatus (m.track, m.scene).getState() == ClipState::Empty)
        {
            info.clipNames[(size_t) m.track][(size_t) m.scene] = {};
            return true;
        }
        if (blocks - m.block < kPendingBlocks)
            return false;
        if (keptMoves != nullptr)
            keptMoves->push_back ({ m.track, m.scene });
        return true;
    });

    std::map<uint32_t, std::shared_ptr<LoopStack>> byTag;

    // 1. each stack against its slot
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& cell = info.loopStacks[(size_t) t][(size_t) s];
            if (cell == nullptr)
                continue;
            auto& st = *cell;
            const auto v = view (engine, t, s);
            if (st.pendingTag != 0 && holds (v, st.pendingTag, st))
            {
                st.tag = st.pendingTag;
                st.mixedRevision = st.pendingRevision;
                st.pendingTag = 0;
            }
            const bool live = holds (v, st.tag, st);
            const bool waiting = st.pendingTag != 0 && blocks - st.pendingBlock < kPendingBlocks;
            if (live || waiting)
            {
                if (st.pendingTag != 0 && ! waiting)
                    st.pendingTag = 0;   // the remix was refused: the next tick renders it again
                if (st.tag != 0)
                    byTag[st.tag] = cell;
                continue;
            }
            // not this stack's clip any more: cleared, replaced, moved away, or its audio was edited
            if (st.tag != 0)
            {
                byTag.emplace (st.tag, cell);
                if (flattened != nullptr && v.clip && (v.tag == st.tag || v.tag == 0))
                    flattened->push_back ({ t, s });   // its clip overdubbed or edited: a plain loop now
            }
            cell = nullptr;
        }

    // 2. a copy of a stack's clip (copy, move, duplicate) takes a copy of the stack
    if (byTag.empty())
        return;
    const auto nt = engine.transport().numTracks.load(), ns = engine.transport().numScenes.load();
    for (int t = 0; t < nt; ++t)
        for (int s = 0; s < ns; ++s)
        {
            auto& cell = info.loopStacks[(size_t) t][(size_t) s];
            if (cell != nullptr)
                continue;
            const auto v = view (engine, t, s);
            if (v.tag == 0)
                continue;
            const auto it = byTag.find (v.tag);
            if (it == byTag.end() || ! holds (v, v.tag, *it->second))
                continue;
            auto copy = it->second->clone();
            copy->tag = v.tag;
            copy->mixedRevision = it->second->mixedRevision;
            cell = std::move (copy);
        }
}

//==============================================================================
bool copyLoop (const Engine& engine, const ProjectInfo& info, int track, int scene, Clipboard& out, juce::String& error)
{
    ClipSnapshot snap;
    if (! engine.readClip (track, scene, snap) || (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
         || engine.slotStatus (track, scene).capturing.load())
    {
        error = "Only a playing or stopped loop can be copied.";
        return false;
    }
    Clipboard c;
    try
    {
        for (int ch = 0; ch < snap.channels; ++ch)
            c.audio.emplace_back (snap.audio->channel (ch), snap.audio->channel (ch) + snap.length);
        c.automation = std::make_shared<FxAutomation> (snap.audio->fxAutomation);
    }
    catch (const std::bad_alloc&)
    {
        error = "Not enough memory to copy the loop.";
        return false;
    }
    c.rate = engine.clipRate();
    c.length = snap.length;
    c.exactLength = snap.exactLength;
    c.layers = std::max (1, snap.layerCount);
    c.printedFx = snap.audio->printedFx;
    c.name = info.clipNames[(size_t) track][(size_t) scene];
    if (const auto* st = find (info, track, scene); st != nullptr && st->tag == snap.audio->stackTag && st->tag != 0)
        c.stack = st->clone();
    c.midi = MidiTakes::loopClip (engine, info, track, scene);
    if (engine.replaysTrackFx (track, scene, *snap.audio))
    {
        c.replaysSourceFx = true;
        c.sourceFx = ProjectIO::liveTrackFx (engine, info, track, scene);
        if (engine.sceneValues (track, scene).replayFxChanges && c.automation != nullptr)
            c.sourcePoints.assign (c.automation->points.begin(),
                                   c.automation->points.begin() + std::clamp (c.automation->count, 0, kMaxFxAutomationPoints));
        if (const auto plugins = SceneStates::plugins (engine, track, scene); plugins.isArray())
            c.sourcePlugins = plugins;
        c.sourceBpm = engine.transport().bpm.load();
    }
    out = std::move (c);
    return true;
}

namespace
{
/** pasteLoop; `posted` gets the installed clip's audio (a drag's move clears its source after it),
    `notDone` ends an error ("not pasted", "not moved", "not copied"). */
bool paste (Engine& engine, ProjectInfo& info, const Clipboard& c, int track, int scene, juce::String& error,
            const ClipBuffer** posted, const char* notDone)
{
    if (c.empty())
    {
        error = "Nothing copied.";
        return false;
    }
    if (std::abs (c.rate - engine.clipRate()) > 0.5)
    {
        error = "The loop was copied at another sample rate - copy it again.";
        return false;
    }
    const auto& ts = engine.transport();
    if (track < 0 || track >= ts.numTracks.load() || scene < 0 || scene >= ts.numScenes.load())
    {
        error = "No such cell.";
        return false;
    }
    if (takeInProgress (engine.slotStatus (track, scene).getState()) || engine.slotStatus (track, scene).capturing.load())
    {
        error = "That slot is recording or overdubbing - not replaced.";
        return false;
    }
    // An instrument loop that played through its track's FX, pasted on an audio track: audio
    // there is final, so print the source track's FX into it first (as 5.0's migration prints a
    // 4.x loop) and it sounds as it did. Its stack members are dry, so it lands as a plain loop.
    const bool print = c.replaysSourceFx && engine.getSceneInstrument (track, scene) == nullptr;
    std::vector<std::vector<float>> printed;
    if (print)
    {
        printed = c.audio;
        ProjectMigration::Bake bake;
        bake.track = track;
        bake.scene = scene;
        bake.audio = &printed;
        bake.layers = c.layers;
        bake.stack = c.sourceFx;
        bake.points = c.sourcePoints;
        bake.plugins = c.sourcePlugins;
        bake.bpm = c.sourceBpm;
        bake.rate = c.rate > 0.0 ? c.rate : 48000.0;
        std::vector<ProjectMigration::Bake> bakes { std::move (bake) };
        juce::StringArray notes;
        ProjectMigration::render (bakes, notes);
        if (! bakes.front().done || printed.empty() || (int64_t) printed[0].size() < c.length)
        {
            error = "Could not print the instrument track's effects into the loop - " + juce::String (notDone) + "."
                    + (notes.isEmpty() ? juce::String() : " " + notes.joinIntoString (" "));
            return false;
        }
    }
    const auto& audio = print ? printed : c.audio;
    const auto tag = c.stack != nullptr && ! print ? newTag() : 0u;
    const auto midiTag = c.midi != nullptr && c.stack == nullptr && ! print && c.length == c.midi->length ? MidiTakes::newTag() : 0u;
    const float* ptrs[2] = { audio[0].data(), audio[std::min<size_t> (1, audio.size() - 1)].data() };
    const auto* motion = ! print && c.automation != nullptr && c.automation->count > 0 ? c.automation.get() : nullptr;
    if (! engine.installClip (track, scene, ptrs, (int) audio.size(), c.length, c.exactLength, c.layers, motion,
                              c.printedFx || print, tag, posted, midiTag))
    {
        error = "Not enough memory (or the engine is busy) - " + juce::String (notDone) + ".";
        return false;
    }
    info.clipNames[(size_t) track][(size_t) scene] = c.name;
    info.loopStacks[(size_t) track][(size_t) scene] = nullptr;
    info.loopMidi[(size_t) track][(size_t) scene] = nullptr;
    if (midiTag != 0)
        MidiTakes::restoreLoop (info, track, scene, c.midi, midiTag);
    if (c.stack != nullptr && ! print)
    {
        auto st = c.stack->clone();
        st->pendingTag = tag;
        st->pendingBlock = ts.blocksProcessed.load();
        st->pendingRevision = st->mixedRevision;
        info.loopStacks[(size_t) track][(size_t) scene] = std::move (st);
    }
    return true;
}

} // namespace

bool pasteLoop (Engine& engine, ProjectInfo& info, const Clipboard& c, int track, int scene, juce::String& error)
{
    return paste (engine, info, c, track, scene, error, nullptr, "not pasted");
}

bool dropLoop (Engine& engine, ProjectInfo& info, int ft, int fs, int tt, int tsc, bool copy, juce::String& error,
               juce::String* note)
{
    const char* notDone = copy ? "not copied" : "not moved";
    const auto& ts = engine.transport();
    const auto cell = [&ts] (int t, int s)
    { return t >= 0 && t < ts.numTracks.load() && s >= 0 && s < ts.numScenes.load(); };
    if (! cell (ft, fs) || ! cell (tt, tsc) || (ft == tt && fs == tsc))
    {
        error = "No such cell.";
        return false;
    }
    if (takeInProgress (engine.slotStatus (tt, tsc).getState()) || engine.slotStatus (tt, tsc).capturing.load())
    {
        error = "That slot is recording or overdubbing - not replaced.";
        return false;
    }
    // read before the copy: a move clears its source only as it was copied (Engine::clearMovedClip)
    const auto version = engine.slotStatus (ft, fs).contentVersion.load (std::memory_order_acquire);
    ClipSnapshot snap;
    if (! engine.readClip (ft, fs, snap) || (snap.state != ClipState::Playing && snap.state != ClipState::Stopped)
         || engine.slotStatus (ft, fs).capturing.load())
    {
        error = "Only a playing or stopped clip can be moved or copied.";
        return false;
    }
    const ClipBuffer* posted = nullptr;
    const bool print = engine.replaysTrackFx (ft, fs, *snap.audio) && engine.getSceneInstrument (tt, tsc) == nullptr;
    // a stack's members are only carried by service, to a copy of the clip its stack is bound to
    const auto* stack = find (info, ft, fs);
    const bool bound = stack != nullptr && stack->tag != 0 && stack->tag == snap.audio->stackTag;
    const auto cellName = [&info] (int t, int s)
    {
        const auto& scene = info.sceneNames[(size_t) s];
        return trackName (info, t) + " / " + (scene.isNotEmpty() ? scene : "Scene " + juce::String (s + 1));
    };
    if (print)
    {
        // an instrument loop dropped on an audio track, where audio is final: printed through its
        // track's FX first, as Paste does, so it keeps its sound (paste names it, drops a stack)
        Clipboard c;
        if (! copyLoop (engine, info, ft, fs, c, error) || ! paste (engine, info, c, tt, tsc, error, &posted, notDone))
            return false;
    }
    else
    {
        if (! engine.copyClip (ft, fs, tt, tsc, &posted))
        {
            error = "Not enough memory (or the engine is busy) - " + juce::String (notDone) + ".";
            return false;
        }
        info.clipNames[(size_t) tt][(size_t) tsc] = info.clipNames[(size_t) ft][(size_t) fs];
        // a loop stack follows its clip (service gives the copy its own); what was here goes
        info.loopStacks[(size_t) tt][(size_t) tsc] = nullptr;
    }
    if (copy)
        return true;

    // A move never loses stack members: printed, the stack lands as one loop; not yet bound to
    // its clip, service could not carry it. Either way the source stays: the move is a copy.
    if (stack != nullptr && (print || ! bound))
    {
        if (note != nullptr)
            *note = print ? cellName (ft, fs) + " is a loop stack: it was copied to the audio track as one loop, printed"
                            " through its track's effects, and the stack stays where it was (not moved)."
                          : cellName (ft, fs) + " was copied, not moved: its loop stack was still being set up."
                            " Drag it again to move it.";
        return true;
    }
    // the source goes after the copy is in (commands keep their order), and only if it is still
    // what was copied; its name goes once it has (service)
    if (! engine.clearMovedClip (ft, fs, snap.audio, version, tt, tsc, posted))
    {
        if (note != nullptr)
            *note = cellName (ft, fs) + " was copied, not moved: the engine was busy. It is still here too.";
        return true;
    }
    info.pendingMoves.push_back ({ ft, fs, engine.transport().blocksProcessed.load() });
    return true;
}

int duplicateLoop (Engine& engine, ProjectInfo& info, int track, int scene, juce::String& error)
{
    for (int s = scene + 1; s < engine.transport().numScenes.load(); ++s)
        if (engine.slotStatus (track, s).getState() == ClipState::Empty)
            return dropLoop (engine, info, track, scene, track, s, true, error) ? s : -1;
    error = "No empty slot to the right on this track.";
    return -1;
}

//==============================================================================
juce::var save (const LoopStack& st, const juce::File& audioDir, const juce::String& baseName, double sampleRate,
                ProjectIO::SaveJob& job)
{
    auto* o = new juce::DynamicObject();
    const juce::var result (o);
    o->setProperty ("refLeft", st.refLeft);
    o->setProperty ("refRight", st.refRight);
    o->setProperty ("sourceScene", st.sourceScene);
    juce::Array<juce::var> members;
    for (size_t i = 0; i < st.members.size(); ++i)
    {
        const auto& m = st.members[i];
        if (m.audio == nullptr || m.audio->empty() || m.length <= 0)
            continue;
        const auto name = baseName + "_m" + juce::String ((int) i + 1) + ".wav";
        const auto file = audioDir.getChildFile (name);
        job.assets.emplace_back (file, [file, audio = m.audio, length = m.length, sampleRate] (juce::String& error)
        {
            const auto& a = *audio;
            const float* ptrs[2] = { a[0].data(), a[std::min<size_t> (1, a.size() - 1)].data() };
            const bool stereo = a.size() > 1 && a[1] != a[0];
            return ProjectIO::writeWav (file, ptrs, stereo ? 2 : 1, length, sampleRate, error);
        });
        auto* mo = new juce::DynamicObject();
        mo->setProperty ("name", m.name);
        mo->setProperty ("sourceTrack", m.sourceTrack);
        mo->setProperty ("file", name);
        mo->setProperty ("length", (juce::int64) m.length);
        if (m.exactLength != (double) m.length)
            mo->setProperty ("exactLength", m.exactLength);
        mo->setProperty ("volume", m.volume);
        mo->setProperty ("pan", m.pan);
        mo->setProperty ("mute", m.muted);
        members.add (juce::var (mo));
        job.referenced.add (name);
    }
    o->setProperty ("members", members);
    return result;
}

std::shared_ptr<LoopStack> load (const juce::var& v, const juce::File& folder, double rate, double ratio,
                                 int64_t length, double exactLength, juce::String& error)
{
    const auto* members = v.getProperty ("members", {}).getArray();
    if (members == nullptr || members->isEmpty() || length <= 0)
    {
        error = "The loop stack has no members.";
        return nullptr;
    }
    auto st = std::make_shared<LoopStack>();
    st->refLeft = std::max (1.0e-6f, (float) (double) v.getProperty ("refLeft", 1.0));
    st->refRight = std::max (1.0e-6f, (float) (double) v.getProperty ("refRight", 1.0));
    st->sourceScene = (int) v.getProperty ("sourceScene", -1);
    st->length = length;
    st->exactLength = exactLength > 0.0 ? exactLength : (double) length;
    const bool resample = std::abs (ratio - 1.0) > 1.0e-9;
    for (const auto& mv : *members)
    {
        const auto rel = mv.getProperty ("file", "").toString();
        const auto file = ProjectIO::projectAudioFile (folder, rel);   // {} for any path but audio/<name>.wav
        if (file == juce::File())
        {
            error = "Stack member file " + rel.quoted() + " is not a file in the project's audio folder";
            return nullptr;
        }
        const auto savedLength = (int64_t) (juce::int64) mv.getProperty ("length", (juce::int64) 0);
        const auto savedExact = (double) mv.getProperty ("exactLength", (double) savedLength);
        ProjectIO::ReadOptions opt;
        if (resample && savedLength > 0)
        {
            opt.exactLength = std::max<int64_t> (1, (int64_t) std::llround (savedExact * ratio));
            opt.cyclic = true;
        }
        auto data = std::make_shared<std::vector<std::vector<float>>>();
        if (! ProjectIO::readAudio (file, rate, *data, error, opt) || data->empty() || (*data)[0].empty())
        {
            if (error.isEmpty())
                error = "Cannot read " + file.getFileName();
            return nullptr;
        }
        if (data->size() == 1)
            data->push_back ((*data)[0]);
        LoopStackMember m;
        m.name = mv.getProperty ("name", "").toString();
        m.sourceTrack = (int) mv.getProperty ("sourceTrack", -1);
        m.length = (int64_t) (*data)[0].size();
        m.exactLength = resample ? savedExact * ratio : savedExact;
        if (std::abs (m.exactLength - (double) m.length) >= 1.0)
            m.exactLength = (double) m.length;
        m.volume = VolumeLaw::clampTrackGain ((float) (double) mv.getProperty ("volume", 1.0));
        m.pan = std::clamp ((float) (double) mv.getProperty ("pan", 0.0), -1.0f, 1.0f);
        m.muted = (bool) mv.getProperty ("mute", false);
        m.audio = std::move (data);
        st->members.push_back (std::move (m));
    }
    return st;
}

void referencedFiles (const juce::var& v, juce::StringArray& files)
{
    if (const auto* members = v.getProperty ("members", {}).getArray())
        for (const auto& m : *members)
            files.addIfNotAlreadyThere (m.getProperty ("file", "").toString());
}
}
} // namespace lm
