#include "MidiTakes.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace lm
{
namespace MidiTakes
{
namespace
{
    /** Blocks an edit's render may take to reach its slot before it counts as refused. */
    constexpr uint32_t kPendingBlocks = 64;
    /** Multitrack messages kept for takes not delivered yet (a stuck delivery never grows this for good). */
    constexpr size_t kMaxSongPending = 200000;

    /** What a take is played on: the instrument as it is now (the take started a moment ago). */
    void describeInstrument (MidiClip& c, const Instrument* inst, float inputTrim)
    {
        if (inst != nullptr)
        {
            if (inst->isPlugin())
                c.instrument = {};
            else
                c.instrument = inst->preset().id;
            c.instrumentName = inst->displayName();
            for (int i = 0; i < kInstrumentMacros; ++i)
                c.macros[(size_t) i] = inst->getMacro (i);
        }
        c.trim = std::isfinite (inputTrim) ? std::clamp (inputTrim, 0.0f, 4.0f) : 1.0f;
    }

    /** The same for a loop, with its own scene's preset and macros: another scene may play by now, and
        scenes with the same sound share one Instrument, which then has the other scene's. */
    void describeInstrument (MidiClip& c, const Engine& engine, int track, int scene)
    {
        const auto* inst = engine.getSceneInstrument (track, scene);   // (null outside the grid)
        describeInstrument (c, inst, track >= 0 && track < kMaxTracks ? engine.trackParams (track).inputTrim.load() : 1.0f);
        if (inst == nullptr)
            return;
        const auto values = engine.sceneValues (track, scene);
        c.macros = values.macros;
        if (! inst->isPlugin() && values.preset >= 0)
        {
            const auto& preset = InstrumentPresets::get (values.preset);
            c.instrument = preset.id;
            c.instrumentName = preset.name;
        }
    }

    /** The same sound: preset (or plugin), macros and trim. */
    bool sameSound (const MidiClip& a, const MidiClip& b)
    {
        return a.instrument == b.instrument && a.macros == b.macros && a.trim == b.trim
            && (a.instrument.isNotEmpty() || a.instrumentName == b.instrumentName);
    }

    std::shared_ptr<LoopMidi> findTag (const ProjectInfo& info, uint32_t tag, int track, int scene)
    {
        if (tag == 0)
            return {};
        if (track >= 0 && track < kMaxTracks && scene >= 0 && scene < kMaxScenes)
            if (const auto& cell = info.loopMidi[(size_t) track][(size_t) scene]; cell != nullptr && cell->tag == tag)
                return cell;
        for (const auto& row : info.loopMidi)
            for (const auto& cell : row)
                if (cell != nullptr && cell->tag == tag)
                    return cell;
        return {};
    }

    /** The cell's notes follow the clip's length (the take closed, double, halve, a rate change).
        `rate`: Engine::clipRate now. A length change that comes with a new rate is a conversion,
        whatever its ratio (48 to 96 kHz is not Double length). */
    void follow (LoopMidi& m, const SlotStatus& st, double rate)
    {
        m.layers = std::max (1, st.layerCount.load());
        const auto length = st.length.load();
        const auto state = st.getState();
        if (length <= 0 || state == ClipState::Recording || st.wrapPending.load())
            return;
        auto exact = st.exactLength.load();
        if (! (exact > 0.0))
            exact = (double) length;
        if (m.lengthSeen == 0)
        {
            m.clip.length = length;
            m.clip.exactLength = exact != (double) length ? exact : 0.0;
            m.recorder.fold (m.clip);
            m.lengthSeen = length;
            m.exactSeen = exact;
            m.rateSeen = rate;
            return;
        }
        if (length == m.lengthSeen)
            return;
        auto& c = m.clip;
        const auto oldPeriod = m.exactSeen > 0.0 ? m.exactSeen : (double) m.lengthSeen;
        const bool converted = m.rateSeen > 0.0 && rate > 0.0 && std::abs (rate - m.rateSeen) >= 0.5;
        if (converted)
            c.rescale (exact / oldPeriod);   // the same loop at another rate
        else if (std::abs (exact - 2.0 * oldPeriod) < 2.0)
        {
            // double length: the second pass plays the notes again
            const auto shift = (int64_t) std::llround (oldPeriod);
            const auto notes = c.notes;
            for (auto n : notes)
            {
                n.start += shift;
                c.add (n);
            }
            const auto controls = c.controls;
            for (auto k : controls)
            {
                k.at += shift;
                c.controls.push_back (k);
            }
        }
        else if (length < m.lengthSeen && std::abs (2.0 * exact - oldPeriod) < 2.0)
        {
            // halve: the first half stays
            std::erase_if (c.notes, [length] (const MidiNote& n) { return n.start >= length; });
            std::erase_if (c.controls, [length] (const MidiControl& k) { return k.at >= length; });
        }
        else
            c.rescale (exact / oldPeriod);   // the same loop at another rate
        c.length = length;
        c.exactLength = exact != (double) length ? exact : 0.0;
        c.sort();
        m.lengthSeen = length;
        m.exactSeen = exact;
        m.rateSeen = rate;
    }

    /** The slot's tag now (while a take records, from the buffer it writes). */
    uint32_t slotTag (const Engine& engine, int t, int s)
    {
        const auto& st = engine.slotStatus (t, s);
        if (st.getState() == ClipState::Empty)
            return 0;
        const auto* a = st.audio.load();
        return a != nullptr ? a->midiTag : 0u;
    }
}

uint32_t newTag()
{
    static std::atomic<uint32_t> next { 1 };
    auto t = next.fetch_add (1) & ~Engine::kMidiTagEngine;
    if (t == 0)
        t = next.fetch_add (1) & ~Engine::kMidiTagEngine;
    return t;
}

void drain (Engine& engine, ProjectInfo& info)
{
    Engine::MidiCaptureEvent e;
    while (engine.popMidiCapture (e))
    {
        using Kind = Engine::MidiCaptureEvent::Kind;
        switch (e.kind)
        {
            case Kind::TakeBegin:
            {
                if (e.track < 0 || e.track >= kMaxTracks || e.scene < 0 || e.scene >= kMaxScenes)
                    break;
                auto cell = std::make_shared<LoopMidi>();
                cell->tag = e.tag;
                cell->clip.cyclic = true;
                describeInstrument (cell->clip, engine, e.track, e.scene);
                info.loopMidi[(size_t) e.track][(size_t) e.scene] = std::move (cell);
                break;
            }
            case Kind::LoopMessage:
                if (auto cell = findTag (info, e.tag, e.track, e.scene))
                    cell->recorder.message (cell->clip, e.at, e.data.data(), e.size, e.layer, e.end);
                break;
            case Kind::LayerBegin:
                if (auto cell = findTag (info, e.tag, e.track, e.scene))
                {
                    std::erase_if (cell->clip.notes, [&e] (const MidiNote& n) { return n.layer >= e.layer; });
                    std::erase_if (cell->clip.controls, [&e] (const MidiControl& k) { return k.layer >= e.layer; });
                    // the loop's audio holds this layer as the track sounds now: another preset (or
                    // macros, or trim) than the take's makes the notes unrenderable by one instrument
                    if (cell->otherSoundLayer >= e.layer)
                    {
                        cell->otherSoundLayer = 0;
                        cell->otherSoundName = {};
                    }
                    MidiClip now;
                    describeInstrument (now, engine, e.track, e.scene);
                    if (cell->otherSoundLayer == 0 && ! sameSound (cell->clip, now))
                    {
                        cell->otherSoundLayer = e.layer;
                        cell->otherSoundName = now.instrumentName.isNotEmpty() ? now.instrumentName : juce::String ("another sound");
                    }
                }
                break;
            case Kind::SongMessage:
                if (info.songMidiPending.size() >= kMaxSongPending)
                    info.songMidiPending.erase (info.songMidiPending.begin(),
                                                info.songMidiPending.begin() + (std::ptrdiff_t) (kMaxSongPending / 4));
                info.songMidiPending.push_back (e);
                break;
        }
    }
}

void service (Engine& engine, ProjectInfo& info)
{
    drain (engine, info);
    const auto blocks = engine.transport().blocksProcessed.load();
    const auto rate = engine.clipRate();
    std::map<uint32_t, std::shared_ptr<LoopMidi>> byTag;

    // 1. each cell against its slot
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& cell = info.loopMidi[(size_t) t][(size_t) s];
            if (cell == nullptr)
                continue;
            auto& m = *cell;
            if (m.pendingFresh)
            {
                // a restored loop's clip was posted since the last tick: its wait starts now (a
                // stopped device runs no block, so it waits as long as the device does)
                m.pendingFresh = false;
                m.pendingBlock = blocks;
            }
            const auto tag = slotTag (engine, t, s);
            if (m.pendingTag != 0 && tag == m.pendingTag)
            {
                // an edit's render (or a restored loop) is in: its notes are the loop's, all on one layer now
                if (m.pendingClip != nullptr)
                {
                    m.clip = *m.pendingClip;
                    m.clip.flatten();
                }
                m.tag = m.pendingTag;
                m.pendingTag = 0;
                m.pendingClip = nullptr;
                m.restoring = false;
                m.recorder = {};
                m.recorder.folded = true;
                m.lengthSeen = m.clip.length;
                m.exactSeen = m.clip.exactLength > 0.0 ? m.clip.exactLength : (double) m.clip.length;
                m.rateSeen = rate;
                m.otherSoundLayer = 0;
                m.otherSoundName = {};
            }
            if (m.tag != 0 && tag == m.tag)
            {
                if (m.pendingTag != 0 && blocks - m.pendingBlock >= kPendingBlocks)
                {
                    m.pendingTag = 0;   // the engine refused the edit's render (the loop changed meanwhile)
                    m.pendingClip = nullptr;
                }
                follow (m, engine.slotStatus (t, s), rate);
                byTag[m.tag] = cell;
                continue;
            }
            if (m.pendingTag != 0 && blocks - m.pendingBlock < kPendingBlocks)
            {
                if (m.tag != 0)
                    byTag[m.tag] = cell;
                continue;
            }
            m.pendingTag = 0;   // a render the engine refused (the loop changed meanwhile)
            m.pendingClip = nullptr;
            m.restoring = false;
            if (m.tag != 0 && tag == 0 && engine.slotStatus (t, s).getState() == ClipState::Empty)
                byTag.emplace (m.tag, cell);   // cleared, or moved away: a copy elsewhere may hold it
            else if (m.tag != 0)
                byTag.emplace (m.tag, cell);
            cell = nullptr;
        }

    // 2. a copy of a clip (copy, move, duplicate) takes a copy of its MIDI
    if (byTag.empty())
        return;
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            auto& cell = info.loopMidi[(size_t) t][(size_t) s];
            if (cell != nullptr)
                continue;
            const auto tag = slotTag (engine, t, s);
            if (tag == 0)
                continue;
            const auto it = byTag.find (tag);
            if (it == byTag.end())
                continue;
            auto copy = std::make_shared<LoopMidi>();
            copy->clip = it->second->clip;
            copy->clip.closeHeld (copy->clip.length);
            copy->recorder.folded = true;
            copy->tag = tag;
            copy->lengthSeen = it->second->lengthSeen;
            copy->exactSeen = it->second->exactSeen;
            copy->rateSeen = it->second->rateSeen;
            copy->layers = it->second->layers;
            copy->otherSoundLayer = it->second->otherSoundLayer;
            copy->otherSoundName = it->second->otherSoundName;
            follow (*copy, engine.slotStatus (t, s), rate);
            cell = std::move (copy);
        }
}

std::shared_ptr<MidiClip> loopClip (const Engine& engine, const ProjectInfo& info, int t, int s)
{
    if (t < 0 || t >= kMaxTracks || s < 0 || s >= kMaxScenes)
        return {};
    const auto& cell = info.loopMidi[(size_t) t][(size_t) s];
    if (cell == nullptr)
        return {};
    const auto tag = slotTag (engine, t, s);
    if (cell->pendingTag != 0 && cell->pendingClip != nullptr && tag == cell->pendingTag)
    {
        // the slot holds the posted clip and the UI has not ticked yet: its notes are the loop's
        auto c = std::make_shared<MidiClip> (*cell->pendingClip);
        c->flatten();
        c->closeHeld (c->length);
        return c;
    }
    if (cell->tag == 0 || cell->lengthSeen <= 0 || tag != cell->tag)
        return {};
    auto c = std::make_shared<MidiClip> (cell->clip.visible (cell->layers));
    c->closeHeld (c->length);
    if (cell->otherSoundLayer > 0 && cell->otherSoundLayer <= cell->layers)
    {
        // an overdub on another sound: no one preset renders the loop again
        c->instrumentName = (c->instrumentName.isNotEmpty() ? c->instrumentName : juce::String ("a plugin"))
                          + " and " + cell->otherSoundName;
        c->instrument = {};
    }
    return c;
}

juce::String loopEditBlocked (const Engine& engine, const ProjectInfo& info, int t, int s)
{
    if (t < 0 || t >= kMaxTracks || s < 0 || s >= kMaxScenes)
        return "No such loop.";
    const auto& st = engine.slotStatus (t, s);
    const auto state = st.getState();
    if (state == ClipState::Empty)
        return "The cell is empty.";
    const auto& cell = info.loopMidi[(size_t) t][(size_t) s];
    if (cell != nullptr && cell->pendingTag != 0)
        return cell->restoring ? "The loop is still loading." : "The last edit is still being applied.";
    if (cell == nullptr || cell->tag == 0 || slotTag (engine, t, s) != cell->tag)
        return "This loop has no MIDI: only takes recorded on an instrument track keep it.";
    if (state != ClipState::Playing && state != ClipState::Stopped)
        return "Wait for the take or overdub to finish.";
    if (st.capturing.load() || st.wrapPending.load() || st.undoPending.load() || cell->lengthSeen <= 0)
        return "Wait for the take to finish.";
    return {};
}

bool installLoop (Engine& engine, ProjectInfo& info, int t, int s, std::shared_ptr<const MidiClip> edited,
                  const std::vector<float>& left, const std::vector<float>& right, juce::String& error)
{
    if (const auto why = loopEditBlocked (engine, info, t, s); why.isNotEmpty())
    {
        error = why;
        return false;
    }
    ClipSnapshot snap;
    if (edited == nullptr || ! engine.readClip (t, s, snap) || (int64_t) left.size() != snap.length
        || (int64_t) right.size() != snap.length)
    {
        error = "The loop changed while the edit was rendered.";
        return false;
    }
    const auto tag = newTag();
    const float* ptrs[] { left.data(), right.data() };
    if (! engine.fadeSwapClip (t, s, ptrs, 2, snap.length, 0, tag))
    {
        error = "The loop is busy. Try again.";
        return false;
    }
    auto& cell = *info.loopMidi[(size_t) t][(size_t) s];
    cell.pendingTag = tag;
    cell.pendingBlock = engine.transport().blocksProcessed.load();
    cell.pendingClip = std::move (edited);
    return true;
}

bool applyLoop (Engine& engine, ProjectInfo& info, int t, int s, const MidiClip& edited, juce::String& error)
{
    if (const auto why = loopEditBlocked (engine, info, t, s); why.isNotEmpty())
    {
        error = why;
        return false;
    }
    std::vector<float> l, r;
    if (! MidiRender::render (edited, engine.clipRate(), l, r, error))
        return false;
    return installLoop (engine, info, t, s, std::make_shared<const MidiClip> (edited), l, r, error);
}

juce::var saveLoop (const Engine& engine, const ProjectInfo& info, int t, int s)
{
    auto c = loopClip (engine, info, t, s);
    if (c == nullptr)
        return {};
    return MidiJson::toVar (*c);
}

void loadLoop (ProjectInfo& info, int t, int s, const juce::var& midi, uint32_t tag, double ratio)
{
    if (t < 0 || t >= kMaxTracks || s < 0 || s >= kMaxScenes)
        return;
    auto clip = MidiJson::fromVar (midi);
    if (clip == nullptr || tag == 0)
        return;
    clip->cyclic = true;
    clip->rescale (ratio);
    restoreLoop (info, t, s, std::move (clip), tag);
}

void restoreLoop (ProjectInfo& info, int t, int s, std::shared_ptr<const MidiClip> clip, uint32_t tag)
{
    if (t < 0 || t >= kMaxTracks || s < 0 || s >= kMaxScenes || clip == nullptr || tag == 0)
        return;
    // The engine takes the clip at its next block; a UI tick may come first (a 30 Hz timer, a large
    // buffer, a stopped device): the cell waits for its tag like an edit's render (service).
    auto pending = std::make_shared<MidiClip> (*clip);
    pending->flatten();
    auto cell = std::make_shared<LoopMidi>();
    cell->clip = *pending;
    cell->recorder.folded = true;
    cell->pendingTag = tag;
    cell->pendingFresh = true;
    cell->restoring = true;
    cell->pendingClip = std::move (pending);
    info.loopMidi[(size_t) t][(size_t) s] = std::move (cell);
}

std::shared_ptr<MidiClip> songTake (const Engine& engine, const ProjectInfo& info, const SongRecording& r,
                                    int64_t offset, int64_t length)
{
    const auto st = r.songTrack;
    if (st < 0 || st >= kMaxSongTracks || length <= 0 || r.serial == 0)
        return {};
    const auto* inst = engine.getSongInstrument (st);
    if (inst == nullptr)
        return {};
    auto c = std::make_shared<MidiClip>();
    c->cyclic = false;
    c->length = length;
    describeInstrument (*c, inst, engine.songTrackParams (st).inputTrim.load());
    MidiRecorder recorder;
    for (const auto& e : info.songMidiPending)
        if (e.serial == r.serial && e.track == st)
            recorder.message (*c, e.at - offset, e.data.data(), e.size, 1);
    recorder.release (*c, length);
    std::erase_if (c->notes, [length] (const MidiNote& n) { return n.start >= length; });
    std::erase_if (c->controls, [length] (const MidiControl& k) { return k.at >= length; });
    return c;
}

void forgetSong (ProjectInfo& info, uint32_t serial)
{
    std::erase_if (info.songMidiPending, [serial] (const Engine::MidiCaptureEvent& e) { return e.serial == serial; });
}
} // namespace MidiTakes
} // namespace lm
