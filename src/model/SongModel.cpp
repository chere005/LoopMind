#include "SongModel.h"
#include "InstrumentTracks.h"
#include "SceneState.h"
#include "../engine/VolumeLaw.h"
#include "../instruments/Instrument.h"
#include "MidiTakes.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace lm
{
namespace
{
uint32_t removeArm (uint32_t arms, int track) noexcept
{
    const auto before = songTrackBit (track) - 1u;
    return (arms & before) | ((arms >> 1) & ~before);
}

uint32_t moveArm (uint32_t arms, int from, int to) noexcept
{
    uint32_t moved = 0;
    for (int t = 0; t < kMaxSongTracks; ++t)
        if ((arms & songTrackBit (t)) != 0)
            moved |= songTrackBit (movedLane (t, from, to));
    return moved;
}

bool recording (const Engine& engine)
{
    const auto status = engine.songRecordStatus();
    return status.active || status.requested;
}

bool sameEdit (const SongItem& a, const SongItem& b) noexcept
{
    return a.start == b.start && a.length == b.length && a.track == b.track && a.offset == b.offset
           && a.fadeIn == b.fadeIn && a.fadeOut == b.fadeOut && std::abs (a.gain - b.gain) < 1e-7f
           && a.reverse == b.reverse && a.muted == b.muted && std::abs (a.pan - b.pan) < 1e-7f
           && a.stack == b.stack && a.printed == b.printed;
}

// ---- takes kept unread at open (ProjectInfo::unloadedSongTakes): {"take", "items"}, as saved
/** The sample positions of a saved item (scaled with the rate). */
constexpr const char* kItemPositions[] { "start", "length", "offset", "fadeIn", "fadeOut" };

/** A kept take's items (never null for an entry SongIO::load made). */
juce::Array<juce::var>* keptItems (const juce::var& kept)
{
    return kept.getProperty ("items", {}).getArray();
}

/** A deep copy (an undo snapshot must not share objects with the live list). */
juce::Array<juce::var> cloneKept (const juce::Array<juce::var>& kept)
{
    juce::Array<juce::var> out;
    for (const auto& k : kept)
        out.add (k.clone());
    return out;
}

int keptItemCount (const juce::Array<juce::var>& kept, int track = -1)
{
    int n = 0;
    for (const auto& k : kept)
        if (const auto* list = keptItems (k))
            for (const auto& o : *list)
                n += track < 0 || (int) o.getProperty ("track", 0) == track ? 1 : 0;
    return n;
}

/** Song track `track` is deleted: its kept items go, later ones move up a track. A kept take
    left without items stays in the list (save() no longer writes it, and its file is never
    deleted: an undo brings its items back). */
void moveKeptTrack (juce::Array<juce::var>& kept, int from, int to)
{
    for (auto& k : kept)
        if (auto* list = keptItems (k))
            for (auto& item : *list)
                if (auto* o = item.getDynamicObject())
                    o->setProperty ("track", movedLane ((int) item.getProperty ("track", 0), from, to));
}

void removeKeptTrack (juce::Array<juce::var>& kept, int track)
{
    for (auto& k : kept)
    {
        auto* list = keptItems (k);
        if (list == nullptr)
            continue;
        for (int i = list->size(); --i >= 0;)
        {
            const auto t = (int) list->getReference (i).getProperty ("track", 0);
            if (t == track)
                list->remove (i);
            else if (t > track)
                if (auto* o = list->getReference (i).getDynamicObject())
                    o->setProperty ("track", t - 1);
        }
    }
}

/** `sample` as m:ss.t at `rate` (the SONG view's clock). */
juce::String songClock (int64_t sample, double rate)
{
    const auto t = std::max (0.0, (double) sample / std::max (1.0, rate));
    const auto tenths = (int) std::floor (t * 10.0);
    return juce::String (tenths / 600) + ":" + juce::String ((tenths / 10) % 60).paddedLeft ('0', 2) + "." + juce::String (tenths % 10);
}

/** The device rate changed by `ratio`: the kept items' positions (and the take's length) follow,
    so a save stamped with the new rate puts them back where they were. */
void rescaleKept (juce::Array<juce::var>& kept, double ratio)
{
    const auto scale = [ratio] (const juce::var& v) { return (juce::int64) std::llround ((double) (juce::int64) v * ratio); };
    for (auto& k : kept)
    {
        const auto& take = k.getProperty ("take", {});
        if (auto* t = take.getDynamicObject(); t != nullptr && take.hasProperty ("length"))
            t->setProperty ("length", scale (take.getProperty ("length", 0)));
        if (auto* list = keptItems (k))
            for (auto& o : *list)
                if (auto* item = o.getDynamicObject())
                    for (const auto* key : kItemPositions)
                        if (o.hasProperty (key))
                            item->setProperty (key, scale (o.getProperty (key, 0)));
    }
}
} // namespace

SongModel::SongModel (Engine& e, ProjectInfo& i) : engine (e), info (i) {}

const SongItem* SongModel::find (int id) const noexcept
{
    for (const auto& item : info.songItems)
        if (item.id == id)
            return &item;
    return nullptr;
}

int64_t SongModel::end() const noexcept
{
    int64_t e = 0;
    for (const auto& item : info.songItems)
        e = std::max (e, item.end());
    return e;
}

int64_t SongModel::barSamples() const noexcept
{
    const auto& ts = engine.transport();
    const auto rate = engine.clipRate() > 0.0 ? engine.clipRate() : 48000.0;
    const auto bpm = ts.bpm.load();
    const auto num = std::max (1, ts.numerator.load());
    const auto den = std::max (1, ts.denominator.load());
    if (! (bpm > 1.0))
        return (int64_t) std::llround (2.0 * rate);
    const auto beat = 60.0 / bpm * 4.0 / (double) den;
    return std::max<int64_t> (1, (int64_t) std::llround (beat * num * rate));
}

int64_t SongModel::beatSamples() const noexcept
{
    return std::max<int64_t> (1, barSamples() / std::max (1, engine.transport().numerator.load()));
}

int64_t SongModel::clipLength (int track, int scene) const
{
    ClipSnapshot snap;
    return engine.readClip (track, scene, snap) ? std::max<int64_t> (0, snap.length) : 0;
}

int64_t SongModel::sceneLength (int scene) const
{
    int64_t longest = 0;
    for (int t = 0, n = engine.transport().numTracks.load(); t < n; ++t)
        longest = std::max (longest, clipLength (t, scene));
    return longest;
}

int64_t SongModel::snap (int64_t sample, bool beats) const noexcept
{
    auto grid = barSamples();
    if (beats)
        grid = std::max<int64_t> (1, grid / std::max (1, engine.transport().numerator.load()));
    const auto n = (int64_t) std::llround ((double) std::max<int64_t> (0, sample) / (double) grid);
    return n * grid;
}

juce::String SongModel::trackName (int track) const
{
    return SongNames::songTrack (info, track);
}

void SongModel::noteSource (SongItem& item, int track, int scene) const
{
    item.sourceTrack = track;
    item.sourceColour = track;
    const auto* instrument = engine.getSceneInstrument (track, scene);
    item.sourceInstrument = instrument != nullptr ? 1 : 0;
    const auto& loop = info.clipNames[(size_t) track][(size_t) scene];
    item.sourceName = loop.isNotEmpty() ? loop
                    : instrument != nullptr ? InstrumentTracks::describe (engine, track, scene)
                    : SongNames::track (info, track);
    const auto& sceneName = info.sceneNames[(size_t) scene];
    item.sourceSceneName = loop.isNotEmpty() ? juce::String()
                         : sceneName.isNotEmpty() ? sceneName : "Scene " + juce::String (scene + 1);
}

juce::String SongModel::sourceTitle (int track, int scene) const
{
    SongItem item;
    item.sourceScene = scene;
    noteSource (item, track, scene);
    return SongNames::item (info, item);
}

SongModel::Print SongModel::printLoop (int track, int scene, const ClipSnapshot& snap, bool& missedPlugins) const
{
    Print out;
    out.take = std::make_shared<SongTake>();
    const auto& params = engine.trackParams (track);
    // A playback override also processes audio whose input effects are already in the take.
    const bool replay = ! SceneStates::playbackFx (engine, info, track, scene).empty() || engine.replaysTrackFx (track, scene, *snap.audio);
    std::vector<float> wetL, wetR;
    if (replay && engine.renderReplayPrint (track, scene, ProjectIO::liveTrackFx (engine, info, track, scene), wetL, wetR))
    {
        // as it sounds in the LOOPER: through the instrument's replay effects (the print carries its layer gain)
        out.take->channels = { std::move (wetL), std::move (wetR) };
        out.printed = true;
        out.gain = 1.0f;
    }
    else
    {
        if (replay)
            missedPlugins = true;   // plugin inserts: the loop comes in dry
        out.take->channels.resize ((size_t) juce::jlimit (1, 2, snap.channels));
        for (int c = 0; c < out.take->numChannels(); ++c)
        {
            const auto* src = snap.audio->channel (std::min (c, snap.audio->numChannels - 1));
            out.take->channels[(size_t) c].assign (src, src + snap.length);
        }
        out.gain = 1.0f / (float) std::max (1, snap.layerCount);   // as the loop plays (its layers averaged)
    }
    out.gain *= VolumeLaw::clampTrackGain (params.volume.load());   // at its loop level
    return out;
}

int SongModel::addClip (int track, int scene, int toTrack, int64_t start, int64_t length, bool* missedPlugins)
{
    if (missedPlugins != nullptr)
        *missedPlugins = false;
    if (toTrack < 0 || toTrack >= kMaxSongTracks)
        return 0;
    ClipSnapshot snap;
    if (! engine.readClip (track, scene, snap) || snap.length <= 0 || snap.audio == nullptr)
        return 0;
    bool missed = false;
    const auto print = printLoop (track, scene, snap, missed);
    if (missedPlugins != nullptr)
        *missedPlugins = missed;
    remember();
    coverTrack (toTrack);
    SongItem item;
    item.id = nextId();
    item.track = toTrack;
    item.start = std::max<int64_t> (0, start);
    item.length = length > 0 ? length : snap.length;
    item.sourceScene = scene;
    noteSource (item, track, scene);
    item.gain = print.gain;
    item.pan = juce::jlimit (-1.0f, 1.0f, engine.trackParams (track).pan.load());
    item.printed = print.printed;
    item.take = print.take;
    info.songItems.push_back (item);
    changed();
    return item.id;
}

std::array<int, kMaxTracks> SongModel::sceneLanes (int scene) const
{
    std::array<int, kMaxTracks> lanes {};
    lanes.fill (-1);
    std::array<bool, kMaxSongTracks> taken {};
    const auto take = [&] (int t, int lane)
    {
        lanes[(size_t) t] = lane;
        taken[(size_t) lane] = true;
    };
    std::vector<int> loops;
    for (int t = 0; t < kMaxTracks; ++t)
        if (clipLength (t, scene) > 0)
            loops.push_back (t);
    // the lane that has the track's name already, else the lane of its number, else a new one
    for (const int t : loops)
        for (int lane = 0; lane < numTracks() && lanes[(size_t) t] < 0; ++lane)
            if (! taken[(size_t) lane] && trackName (lane) == SongNames::track (info, t))
                take (t, lane);
    int next = numTracks();
    for (const int t : loops)
    {
        if (lanes[(size_t) t] >= 0)
            continue;
        if (t < numTracks() && ! taken[(size_t) t])
            take (t, t);
        else if (next < kMaxSongTracks)
            take (t, next++);
        else
            take (t, t);   // no lane left: beside what is there
    }
    return lanes;
}

std::vector<int> SongModel::addScene (int scene, int64_t start, bool* missedPlugins)
{
    std::vector<int> ids;
    if (missedPlugins != nullptr)
        *missedPlugins = false;
    const auto nt = engine.transport().numTracks.load();
    int64_t longest = 0;
    for (int t = 0; t < nt; ++t)
    {
        ClipSnapshot snap;
        if (engine.readClip (t, scene, snap))
            longest = std::max (longest, snap.length);
    }
    if (longest <= 0)
        return ids;
    beginGesture();
    const auto lanes = sceneLanes (scene);
    for (int t = 0; t < nt; ++t)
    {
        const auto lane = lanes[(size_t) t];
        if (lane < 0)
            continue;
        coverTrack (lane, SongNames::track (info, t));   // a SONG track for each LOOPER track with a loop, named after it
        bool missed = false;
        if (const auto id = addClip (t, scene, lane, start, longest, &missed); id != 0)
            ids.push_back (id);
        if (missed && missedPlugins != nullptr)
            *missedPlugins = true;
    }
    endGesture();
    return ids;
}

std::vector<int> SongModel::addSceneStack (int scene, int toTrack, int64_t start, bool* missedPlugins)
{
    std::vector<int> ids;
    if (missedPlugins != nullptr)
        *missedPlugins = false;
    if (toTrack < 0 || toTrack >= kMaxSongTracks)
        return ids;
    const auto nt = engine.transport().numTracks.load();
    const auto longest = sceneLength (scene);
    if (longest <= 0)
        return ids;

    std::vector<SongItem> made;
    const auto stackId = nextId();
    for (int t = 0; t < nt; ++t)
    {
        ClipSnapshot snap;
        if (! engine.readClip (t, scene, snap) || snap.length <= 0 || snap.audio == nullptr)
            continue;
        const auto& params = engine.trackParams (t);
        bool missed = false;
        const auto print = printLoop (t, scene, snap, missed);
        if (missed && missedPlugins != nullptr)
            *missedPlugins = true;

        SongItem item;
        item.track = toTrack;
        item.start = std::max<int64_t> (0, start);
        item.length = longest;
        item.sourceScene = scene;
        noteSource (item, t, scene);
        item.stack = stackId;
        item.printed = true;
        // it starts as the scene sounded: its source track's level and pan (muted if muted)
        item.gain = print.gain;
        item.pan = juce::jlimit (-1.0f, 1.0f, params.pan.load());
        item.muted = engine.sceneMuted (t, scene);   // its mute in that scene
        item.take = print.take;
        made.push_back (std::move (item));
    }
    if (made.empty())
        return ids;
    remember();
    coverTrack (toTrack);
    for (auto& item : made)
    {
        item.id = nextId();
        ids.push_back (item.id);
        info.songItems.push_back (std::move (item));
    }
    changed();
    return ids;
}

int SongModel::insert (SongItem item)
{
    if (item.take == nullptr || item.take->length() <= 0)
        return 0;
    item.track = juce::jlimit (0, kMaxSongTracks - 1, item.track);
    item.start = std::max<int64_t> (0, item.start);
    item.length = std::max<int64_t> (1, item.length);
    remember();
    coverTrack (item.track);
    item.id = nextId();
    info.songItems.push_back (item);
    changed();
    return item.id;
}

std::vector<int> SongModel::addStems (int sourceId, const std::array<std::shared_ptr<const SongTake>, 4>& takes)
{
    std::vector<int> ids;
    const auto* source = find (sourceId);
    if (source == nullptr)
        return ids;
    for (const auto& t : takes)
        if (t == nullptr || t->length() <= 0)
            return ids;
    static const char* const names[4] { "Drums", "Bass", "Vocals", "Other" };
    const auto base = *source;   // copied: push_back below may move the vector
    const auto stackId = base.stack != 0 ? base.stack : newStackId();
    remember();
    for (auto& item : info.songItems)
        if (item.id == sourceId)
        {
            item.muted = true;
            item.stack = stackId;
        }
    for (size_t i = 0; i < 4; ++i)
    {
        auto item = base;
        item.id = nextId();
        item.muted = false;
        item.stack = stackId;
        item.take = takes[i];
        item.midi = nullptr;   // a stem is audio
        item.name = names[i];
        ids.push_back (item.id);
        info.songItems.push_back (std::move (item));
    }
    changed();
    return ids;
}

bool SongModel::update (const SongItem& changedItem)
{
    for (auto& item : info.songItems)
        if (item.id == changedItem.id)
        {
            auto next = changedItem;
            next.take = item.take;   // an item never changes its audio here
            next.start = std::max<int64_t> (0, next.start);
            next.length = std::max<int64_t> (1, next.length);
            next.track = juce::jlimit (0, kMaxSongTracks - 1, next.track);
            next.fadeIn = juce::jlimit<int64_t> (0, next.length, next.fadeIn);
            next.fadeOut = juce::jlimit<int64_t> (0, next.length - next.fadeIn, next.fadeOut);
            next.gain = juce::jlimit (0.0f, 4.0f, next.gain);
            if (next.take != nullptr && next.take->length() > 0)
                next.offset = ((next.offset % next.take->length()) + next.take->length()) % next.take->length();
            if (sameEdit (next, item))
                return true;
            remember();
            item = next;
            changed();
            return true;
        }
    return false;
}

bool SongModel::remove (int id)
{
    const auto it = std::find_if (info.songItems.begin(), info.songItems.end(), [id] (const SongItem& i) { return i.id == id; });
    if (it == info.songItems.end())
        return false;
    remember();
    info.songItems.erase (it);
    changed();
    return true;
}

int SongModel::duplicate (int id, int64_t start, int track, int stack)
{
    const auto* source = find (id);
    if (source == nullptr)
        return 0;
    auto copy = *source;
    remember();
    copy.id = nextId();
    copy.start = std::max<int64_t> (0, start);
    if (track >= 0 && track < kMaxSongTracks)
        copy.track = track;
    if (stack >= 0)
        copy.stack = stack;
    info.songItems.push_back (copy);
    changed();
    return copy.id;
}

std::vector<int> SongModel::stackMembers (int stack) const
{
    std::vector<int> ids;
    if (stack != 0)
        for (const auto& item : info.songItems)
            if (item.stack == stack)
                ids.push_back (item.id);
    return ids;
}

bool SongModel::isTakeStack (const std::vector<int>& ids) const
{
    int stack = 0;
    for (const auto id : ids)
    {
        const auto* item = find (id);
        if (item == nullptr || item->stack == 0 || (stack != 0 && item->stack != stack)
            || item->sourceScene >= 0 || ! item->name.startsWith ("Take "))
            return false;
        stack = item->stack;
    }
    return ids.size() > 1;
}

bool SongModel::selectionMuted (const std::vector<int>& ids) const
{
    const auto muted = [this] (int id) { const auto* item = find (id); return item == nullptr || item->muted; };
    if (isTakeStack (ids))
        return std::all_of (ids.begin(), ids.end(), muted);
    for (const auto id : ids)
        if (const auto* item = find (id))
            return item->muted;
    return false;
}

void SongModel::toggleMuted (const std::vector<int>& ids)
{
    const bool unmute = selectionMuted (ids);
    const bool takes = isTakeStack (ids);
    int only = 0;   // unmuting takes none of which is remembered: the longest, newest among equals
    if (takes && unmute
        && std::none_of (ids.begin(), ids.end(), [this] (int id) { return heardBeforeMute.count (id) != 0; }))
    {
        int64_t longest = 0;
        for (const auto id : ids)
            if (const auto* item = find (id); item != nullptr && item->length >= longest)
            {
                longest = item->length;
                only = id;
            }
    }
    beginGesture();
    for (const auto id : ids)
        if (const auto* item = find (id))
        {
            auto copy = *item;
            if (takes && ! unmute)
            {
                if (copy.muted)
                    heardBeforeMute.erase (id);
                else
                    heardBeforeMute.insert (id);
            }
            copy.muted = ! unmute || (takes && (only != 0 ? id != only : heardBeforeMute.count (id) == 0));
            update (copy);
        }
    endGesture();
}

std::vector<int> SongModel::duplicateStack (int stack, int64_t start, int track)
{
    std::vector<int> ids;
    const auto members = stackMembers (stack);
    if (members.empty())
        return ids;
    int64_t earliest = find (members.front())->start;
    for (const auto id : members)
        earliest = std::min (earliest, find (id)->start);
    const auto fresh = newStackId();
    beginGesture();
    for (const auto id : members)
        if (const auto made = duplicate (id, std::max<int64_t> (0, start) + (find (id)->start - earliest), track, fresh); made != 0)
            ids.push_back (made);
    endGesture();
    return ids;
}

int SongModel::split (int id, int64_t at)
{
    const auto* source = find (id);
    if (source == nullptr || at <= source->start || at >= source->end())
        return 0;
    auto left = *source;
    auto right = *source;
    const auto cut = at - source->start;
    left.length = cut;
    left.fadeOut = 0;
    right.id = 0;
    right.start = at;
    right.length = source->length - cut;
    right.fadeIn = 0;
    if (! source->reverse)
        right.offset = source->offset + cut;
    else
    {
        // reversed: the left half plays the take's later samples, the right half the earlier
        right.offset = source->offset;
        left.offset = source->offset + right.length;
    }
    if (right.take != nullptr && right.take->length() > 0)
    {
        right.offset %= right.take->length();
        left.offset %= left.take->length();
    }
    remember();
    for (auto& item : info.songItems)
        if (item.id == id)
            item = left;
    right.id = nextId();
    info.songItems.push_back (right);
    changed();
    return right.id;
}

bool SongModel::replaceTake (int id, std::shared_ptr<const SongTake> take, bool bake)
{
    if (take == nullptr || take->length() <= 0)
        return false;
    for (auto& item : info.songItems)
        if (item.id == id)
        {
            remember();
            item.take = std::move (take);
            item.midi = nullptr;   // a bounce: the audio is no longer its MIDI played
            if (bake)
            {
                item.offset = 0;
                item.fadeIn = item.fadeOut = 0;
                item.gain = 1.0f;
                item.reverse = false;
            }
            else
                item.offset %= item.take->length();
            changed();
            return true;
        }
    return false;
}

bool SongModel::replaceMidi (int id, std::shared_ptr<const MidiClip> midi, std::shared_ptr<const SongTake> take)
{
    if (midi == nullptr || take == nullptr || take->length() <= 0)
        return false;
    for (auto& item : info.songItems)
        if (item.id == id)
        {
            if (item.take == nullptr || item.take->length() != take->length())
                return false;
            remember();
            item.take = std::move (take);
            item.midi = std::move (midi);
            changed();
            return true;
        }
    return false;
}

juce::String SongModel::midiEditBlocked (int id) const
{
    const auto* item = find (id);
    if (item == nullptr)
        return "The item is gone.";
    if (item->midi == nullptr)
        return "This item has no MIDI: only takes recorded on an instrument track keep it.";
    if (item->reverse)
        return "Turn Reverse off to edit the MIDI.";
    if (item->take == nullptr || item->take->length() <= 0)
        return "The item has no audio.";
    return {};
}

void SongModel::clear()
{
    if (info.songItems.empty() && keptItemCount (info.unloadedSongTakes) == 0)
        return;
    remember();
    info.songItems.clear();
    for (auto& kept : info.unloadedSongTakes)   // takes kept unread at open lose their items, keep their files
        if (auto* list = keptItems (kept))
            list->clear();
    changed();
}

int SongModel::itemCount (int track) const
{
    int n = keptItemCount (info.unloadedSongTakes, track);
    for (const auto& item : info.songItems)
        n += item.track == track ? 1 : 0;
    return n;
}

SongModel::Snapshot SongModel::snapshot (int deletedTrack, int movedFrom, int movedTo)
{
    captureTracks();
    return { info.songItems, info.songTracks, armedMask(), deletedTrack, movedFrom, movedTo, cloneKept (info.unloadedSongTakes) };
}

void SongModel::beginGesture()
{
    if (gestureDepth++ == 0)
    {
        undoStack.push_back (snapshot());
        if (undoStack.size() > kMaxUndo)
            undoStack.erase (undoStack.begin());
        redoStack.clear();
    }
}

void SongModel::endGesture()
{
    if (gestureDepth > 0 && --gestureDepth == 0 && ! undoStack.empty()
        && undoStack.back().items.size() == info.songItems.size()
        && undoStack.back().tracks.size() == info.songTracks.size()
        && keptItemCount (undoStack.back().kept) == keptItemCount (info.unloadedSongTakes))   // edits only remove kept items
    {
        // nothing changed during the gesture: no undo step
        bool same = true;
        for (size_t i = 0; i < info.songItems.size() && same; ++i)
        {
            const auto& a = undoStack.back().items[i];
            const auto& b = info.songItems[i];
            same = a.id == b.id && sameEdit (a, b);
        }
        if (same && ! changesTracks (undoStack.back()))
            undoStack.pop_back();
    }
}

void SongModel::remember (int deletedTrack, int movedFrom, int movedTo)
{
    if (gestureDepth > 0)
        return;
    undoStack.push_back (snapshot (deletedTrack, movedFrom, movedTo));
    if (undoStack.size() > kMaxUndo)
        undoStack.erase (undoStack.begin());
    redoStack.clear();
}

bool SongModel::changesTracks (const Snapshot& s) const
{
    if (s.tracks.size() != info.songTracks.size() || s.movedFrom >= 0)
        return true;
    for (size_t i = 0; i < s.tracks.size(); ++i)
    {
        const auto& before = s.tracks[i];
        const auto& now = info.songTracks[i];
        if (before.name != now.name || before.colour != now.colour || before.captureScene != now.captureScene
             || before.instrumentPreset != now.instrumentPreset)
            return true;
    }
    return false;
}

void SongModel::restore (Snapshot&& s)
{
    info.songItems = std::move (s.items);
    info.unloadedSongTakes = std::move (s.kept);
    if (changesTracks (s))
    {
        // A source or name change leaves the strip in place. Keep subsequent
        // mixer edits, restoring MON only on the strip changing source.
        if (s.tracks.size() == info.songTracks.size())
            for (size_t i = 0; i < s.tracks.size(); ++i)
            {
                auto& dest = s.tracks[i];
                // (a lane that moved is live where the step put it)
                const auto& live = info.songTracks[s.movedFrom >= 0 ? (size_t) movedLane ((int) i, s.movedFrom, s.movedTo) : i];
                const bool monitor = dest.settings.monitor;
                dest.settings = live.settings;
                dest.fx = live.fx;
                if (live.instrumentPreset != dest.instrumentPreset)
                    dest.settings.monitor = monitor;
            }

        // Arms are live. Preserve later toggles on surviving lanes, even across a delete/undo.
        auto arms = armedMask();
        uint32_t back = 0;   // lanes that return, or whose source does: they lose to the others
        if (s.movedFrom >= 0)
        {
            arms = moveArm (arms, s.movedTo, s.movedFrom);
            selected = movedLane (selected, s.movedTo, s.movedFrom);
        }
        else if (s.deletedTrack >= 0)
        {
            const auto bit = songTrackBit (s.deletedTrack), before = bit - 1u;
            if (s.tracks.size() > info.songTracks.size())
            {
                arms = (arms & before) | ((arms & ~before) << 1) | (s.arms & bit);
                back = bit;
            }
            else
                arms = removeArm (arms, s.deletedTrack);
        }
        else if (s.tracks.size() != info.songTracks.size())
        {
            // All other track additions are at the end (including captures and scene drops).
            const auto common = (1u << std::min (s.tracks.size(), info.songTracks.size())) - 1u;
            arms = (arms & common) | (s.arms & ~common);
            back = ~common;
        }
        else
        {
            for (size_t i = 0; i < s.tracks.size(); ++i)
                if (s.tracks[i].instrumentPreset != info.songTracks[i].instrumentPreset)
                    back |= songTrackBit ((int) i);
        }
        info.songTracks = std::move (s.tracks);
        installTracks (s.movedFrom >= 0);
        setArms (arms, ~back);
    }
}

bool SongModel::undo()
{
    if (undoStack.empty() || (recording (engine) && changesTracks (undoStack.back())))
        return false;
    redoStack.push_back (opposite (undoStack.back()));
    auto s = std::move (undoStack.back());
    undoStack.pop_back();
    restore (std::move (s));
    changed();
    return true;
}

bool SongModel::redo()
{
    if (redoStack.empty() || (recording (engine) && changesTracks (redoStack.back())))
        return false;
    undoStack.push_back (opposite (redoStack.back()));
    auto s = std::move (redoStack.back());
    redoStack.pop_back();
    restore (std::move (s));
    changed();
    return true;
}

//==============================================================================
void SongModel::captureTracks()
{
    for (size_t i = 0; i < info.songTracks.size() && i < (size_t) kMaxSongTracks; ++i)
        info.songTracks[i].settings = SongTrackSettings::from (engine.songTrackParams ((int) i));
}

void SongModel::installTracks (bool renumbered)
{
    ProjectIO::installSongTracks (engine, info);
    selected = std::clamp (selected, 0, std::max (0, numTracks() - 1));
    if (renumbered)
        engine.moveSelectedSongTrack (selected);   // the same lane under another number: MON stays put
    else
        engine.setSelectedSongTrack (selected);
    engine.enforceMonitorRule();
}

bool SongModel::coverTrack (int track, const juce::String& hint)
{
    if (track < 0 || track >= kMaxSongTracks)
        return false;
    if (track < numTracks())
        return true;
    captureTracks();
    while (numTracks() <= track)
    {
        const auto index = numTracks();
        info.songTracks.push_back (ProjectIO::makeSongTrack (index, index == track && hint.isNotEmpty() ? hint
                                                                                                           : "Track " + juce::String (index + 1)));
    }
    installTracks();
    return true;
}

int SongModel::addTrack (const juce::String& name)
{
    if (numTracks() >= kMaxSongTracks || recording (engine))
        return -1;
    remember();
    const auto index = appendTrack (name);
    selected = index;
    installTracks();
    setArms (armedMask() | songTrackBit (index), songTrackBit (index));
    changed();
    return index;
}

int SongModel::appendTrack (const juce::String& name)
{
    if (numTracks() >= kMaxSongTracks)
        return -1;
    captureTracks();
    const auto index = numTracks();
    auto track = ProjectIO::makeSongTrack (index, name.isNotEmpty() ? name : "Track " + juce::String (index + 1));
    // it starts on the input of the last SONG track, else the live LOOPER track's
    track.settings = index > 0 ? info.songTracks.back().settings : SongTrackSettings::from (engine.trackParams (engine.transport().selectedTrack.load()));
    track.settings.mute = track.settings.solo = false;
    track.settings.volume = 1.0f;
    track.settings.pan = 0.0f;
    track.settings.monitor = true;
    info.songTracks.push_back (std::move (track));
    return index;
}

bool SongModel::removeTrack (int track)
{
    if (track < 0 || track >= numTracks())
        return false;
    if (recording (engine))
    {
        if (onMessage)
            onMessage ("Stop recording before deleting a track");
        return false;
    }
    serviceRecording();   // install a finished punch on the original lanes before renumbering
    remember (track);
    const auto arms = removeArm (armedMask(), track);
    captureTracks();
    std::erase_if (info.songItems, [track] (const SongItem& i) { return i.track == track; });
    for (auto& item : info.songItems)
        if (item.track > track)
            --item.track;
    removeKeptTrack (info.unloadedSongTakes, track);   // takes kept unread at open: the same
    info.songTracks.erase (info.songTracks.begin() + track);
    const bool renumbered = selected > track;
    if (renumbered || (selected == track && selected >= numTracks()))
        --selected;
    installTracks (renumbered);
    engine.setSongArmMask (arms);
    changed();
    return true;
}

bool SongModel::moveTrack (int from, int to)
{
    if (from == to || std::min (from, to) < 0 || std::max (from, to) >= numTracks())
        return false;
    if (recording (engine))
    {
        if (onMessage)
            onMessage ("Stop recording before moving a track");
        return false;
    }
    serviceRecording();   // a finished punch lands on the lanes it was recorded on
    remember (-1, from, to);
    const auto arms = moveArm (armedMask(), from, to);
    captureTracks();
    auto& tracks = info.songTracks;
    if (from < to)
        std::rotate (tracks.begin() + from, tracks.begin() + from + 1, tracks.begin() + to + 1);
    else
        std::rotate (tracks.begin() + to, tracks.begin() + from, tracks.begin() + from + 1);
    for (auto& item : info.songItems)
        item.track = movedLane (item.track, from, to);
    moveKeptTrack (info.unloadedSongTakes, from, to);
    selected = movedLane (selected, from, to);
    installTracks (true);
    engine.setSongArmMask (arms);
    changed();
    return true;
}

int SongModel::addInstrumentTrack (int presetIndex)
{
    if (numTracks() >= kMaxSongTracks || recording (engine) || presetIndex < 0 || presetIndex >= InstrumentPresets::count())
        return -1;
    remember();
    selected = appendTrack ({});
    info.songTracks.back().instrumentPreset = presetIndex;
    installTracks();
    setArms (armedMask() | songTrackBit (selected), songTrackBit (selected));
    changed();
    return selected;
}

bool SongModel::renameTrack (int track, const juce::String& name)
{
    if (track < 0 || track >= numTracks() || info.songTracks[(size_t) track].name == name)
        return false;
    remember();
    info.songTracks[(size_t) track].name = name;
    changed();
    return true;
}

bool SongModel::setInstrumentPreset (int track, int presetIndex)
{
    if (track < 0 || track >= numTracks() || presetIndex < -1 || presetIndex >= InstrumentPresets::count()
        || info.songTracks[(size_t) track].instrumentPreset == presetIndex || recording (engine))
        return false;
    remember();
    const bool wasAudio = info.songTracks[(size_t) track].instrumentPreset < 0;
    info.songTracks[(size_t) track].instrumentPreset = presetIndex;
    engine.setSongInstrumentPreset (track, presetIndex);
    // A new instrument is heard alongside other sources. Returning to hardware follows
    // the input picker's rule, so an existing monitor on that input keeps it.
    if (wasAudio)
        engine.setSongTrackMonitor (track, true);
    else if (presetIndex < 0)
    {
        const auto& params = engine.songTrackParams (track);
        engine.setSongTrackInput (track, params.inputChannel.load(), params.stereoInput.load());
    }
    inputChanged (track);
    changed();
    return true;
}

void SongModel::selectTrack (int track)
{
    selected = std::clamp (track, 0, std::max (0, numTracks() - 1));
    engine.setSelectedSongTrack (selected);
}

bool SongModel::isArmed (int track) const noexcept
{
    return (armedMask() & songTrackBit (track)) != 0;
}

bool SongModel::toggleArm (int track)
{
    if (track < 0 || track >= numTracks() || recording (engine))
        return false;
    setArms (armedMask() ^ songTrackBit (track), songTrackBit (track));
    return true;
}

void SongModel::inputChanged (int track)
{
    if (track >= 0 && track < numTracks() && ! recording (engine))
        setArms (armedMask(), songTrackBit (track));
}

void SongModel::setArms (uint32_t arms, uint32_t first)
{
    const auto shares = [this] (int a, int b)
    {
        const bool keysA = engine.getSongInstrument (a) != nullptr, keysB = engine.getSongInstrument (b) != nullptr;
        return keysA || keysB ? keysA && keysB   // every armed instrument plays, and records, the same keys
                              : engine.songSharesMonitorInput (a, b);
    };
    uint32_t kept = 0;
    for (const auto group : { arms & first, arms & ~first })
        for (int t = 0; t < numTracks(); ++t)
        {
            bool free = (group & songTrackBit (t)) != 0;
            for (int k = 0; k < numTracks() && free; ++k)
                free = (kept & songTrackBit (k)) == 0 || ! shares (t, k);
            if (free)
                kept |= songTrackBit (t);
        }
    engine.setSongArmMask (kept);
}

bool SongModel::startArmedRecording()
{
    if (numTracks() == 0 || recording (engine))
        return false;
    const auto arms = armedMask();
    return arms != 0 ? engine.startSongRecordMask (arms) : engine.startSongRecord (selected);
}

void SongModel::discardNextTake (int track)
{
    discardTracks |= songTrackBit (track);
}

void SongModel::serviceRecording()
{
    if (gestureDepth != 0)
        return;   // finish a drag first, so the punch gets its own undo step
    MidiTakes::drain (engine, info);   // the takes' MIDI, up to their last message
    SongRecording rec;
    while (engine.pollSongRecording (rec))
    {
        // The engine makes all results of a punch available together, with loop spans on the
        // first result only. Publish once so the views and player never see a partial group.
        std::vector<SongRecording> group;
        do
        {
            group.push_back (std::move (rec));
        }
        while (group.back().moreTracks && engine.pollSongRecording (rec));
        struct ForgetMidi
        {
            ProjectInfo& info;
            uint32_t serial;
            ~ForgetMidi() { MidiTakes::forgetSong (info, serial); }
        } forgetMidi { info, group.front().serial };
        if (discardPreviousProject)
        {
            discardPreviousProject = false;
            continue;
        }
        const auto& first = group.front();
        bool keep = false, haveTake = false;
        for (auto& part : group)
        {
            const auto bit = songTrackBit (part.songTrack);
            if ((discardTracks & bit) != 0)
            {
                discardTracks &= ~bit;
                part.take.reset();
                continue;
            }
            keep = true;
            if (part.songTrack < 0 || part.songTrack >= numTracks() || (part.take && part.take->length() <= 0))
                part.take.reset();
            haveTake = haveTake || part.take != nullptr;
        }
        if (! keep)
            continue;
        const bool haveLoops = ! first.loops.empty();
        if (haveTake || haveLoops)
        {
            beginGesture();
            LastTake finished;
            finished.multitrack = group.size() > 1;
            for (const auto& part : group)
            {
                if (! part.take)
                    continue;
                if (! part.passes.empty())
                {
                    // Loop-region recording: every pass is its own take, all in one stack on the
                    // track. The newest whole pass sounds; the earlier ones are kept, muted.
                    const auto stack = nextId();
                    for (size_t i = 0; i < part.passes.size(); ++i)
                    {
                        const auto& pass = part.passes[i];
                        if (pass.take == nullptr || pass.take->length() <= 0)
                            continue;
                        SongItem item;
                        item.id = nextId();
                        item.track = part.songTrack;
                        item.start = std::max<int64_t> (0, pass.start);
                        item.length = pass.take->length();
                        item.take = pass.take;
                        item.stack = stack;
                        item.muted = (int) i != part.newestPass;
                        item.name = "Take " + juce::String ((int) i + 1);
                        item.midi = MidiTakes::songTake (engine, info, part, pass.offset, pass.take->length());
                        if ((int) i == part.newestPass)
                            finished.itemIds[(size_t) item.track] = item.id;
                        info.songItems.push_back (std::move (item));
                    }
                    continue;
                }
                SongItem item;
                item.id = nextId();
                item.track = part.songTrack;
                item.start = std::max<int64_t> (0, part.start);
                item.length = part.take->length();
                item.take = part.take;
                item.midi = MidiTakes::songTake (engine, info, part, 0, part.take->length());
                finished.itemIds[(size_t) item.track] = item.id;
                info.songItems.push_back (std::move (item));
            }
            if (haveLoops)
            {
                const auto captured = captureLoops (first);
                if (! haveTake && ! finished.multitrack)
                    if (const auto* item = find (captured))
                        finished.itemIds[(size_t) item->track] = captured;
            }
            endGesture();
            finished.depth = undoStack.size();
            lastTake = finished;
            changed();
        }
        if (! onMessage)
            continue;
        if (first.loopsDropped)
            onMessage ("Some loop starts and stops were missed while recording");
        switch (first.end)
        {
            case SongRecordEnd::Starved:
                onMessage ("Recording stopped: out of record buffers (what was recorded is kept)");
                break;
            case SongRecordEnd::Cancelled:
                if (! haveTake)
                    onMessage ("Nothing was recorded");
                break;
            case SongRecordEnd::TransportStopped:
                onMessage ("Recording ended when Multitrack stopped");
                break;
            case SongRecordEnd::Located:
                onMessage ("Recording ended: the playhead moved");
                break;
            case SongRecordEnd::Punched:
                break;
        }
    }
}

int SongModel::captureLoops (const SongRecording& rec)
{
    std::map<int, std::vector<SongLoopSpan>> byScene;
    for (const auto& span : rec.loops)
        if (span.track >= 0 && span.track < kMaxTracks && span.scene >= 0 && span.scene < kMaxScenes)
            byScene[span.scene].push_back (span);

    struct Printed { Print print; int64_t length = 0; bool ok = false; };
    std::map<std::pair<int, int>, Printed> prints;   // each loop is printed once per take, its spans share it
    const auto printed = [this, &prints] (int track, int scene, bool& missed) -> const Printed&
    {
        auto [it, fresh] = prints.try_emplace ({ track, scene });
        if (fresh)
        {
            ClipSnapshot snap;
            if (engine.readClip (track, scene, snap) && snap.length > 0 && snap.audio != nullptr)
            {
                it->second.print = printLoop (track, scene, snap, missed);   // the clip as it is now (its final content)
                it->second.length = snap.length;
                it->second.ok = true;
            }
        }
        return it->second;
    };

    int firstId = 0, scenesCaptured = 0;
    bool missed = false, noRoom = false;
    for (auto& [scene, spans] : byScene)
    {
        std::stable_sort (spans.begin(), spans.end(), [] (const SongLoopSpan& a, const SongLoopSpan& b)
        {
            return a.start != b.start ? a.start < b.start : a.track < b.track;
        });

        // the scene's own SONG track: the one that captured it before, else a new one named after it
        int st = -1;
        for (int i = 0; i < numTracks(); ++i)
            if (info.songTracks[(size_t) i].captureScene == scene)
            {
                st = i;
                break;
            }
        const bool freshTrack = st < 0;
        if (freshTrack)
        {
            const auto& named = info.sceneNames[(size_t) scene];
            st = appendTrack (named.isNotEmpty() ? named : "Scene " + juce::String (scene + 1));
            if (st < 0)
            {
                noRoom = true;
                continue;
            }
            info.songTracks[(size_t) st].captureScene = scene;
        }

        std::vector<SongItem> made;
        int stack = 0;
        int64_t activeEnd = -1;
        for (const auto& span : spans)
        {
            if (stack == 0 || span.start > activeEnd)   // all its loops had stopped: a new activation
            {
                stack = nextId();
                activeEnd = span.end;
            }
            activeEnd = std::max (activeEnd, span.end);
            const auto& p = printed (span.track, scene, missed);
            if (! p.ok)
                continue;
            const auto& params = engine.trackParams (span.track);
            SongItem item;
            item.track = st;
            item.start = span.start;
            item.length = span.end - span.start;
            item.offset = span.readPos % p.length;
            item.sourceScene = scene;
            noteSource (item, span.track, scene);
            item.stack = stack;
            item.printed = true;
            item.gain = p.print.gain;
            item.pan = juce::jlimit (-1.0f, 1.0f, params.pan.load());
            item.muted = engine.sceneMuted (span.track, scene);   // its mute in that scene
            item.take = p.print.take;
            made.push_back (std::move (item));
        }
        if (freshTrack)
            installTracks();
        if (made.empty())
            continue;
        ++scenesCaptured;
        for (auto& item : made)
        {
            item.id = nextId();
            if (firstId == 0)
                firstId = item.id;
            info.songItems.push_back (std::move (item));
        }
    }
    if (onMessage)
    {
        if (missed)
            onMessage ("Some replay plug-ins could not be printed: those loops came in dry");
        if (noRoom)
            onMessage ("No free Multitrack lane to capture the scene");
        if (scenesCaptured > 0)
            onMessage ("Captured " + juce::String (scenesCaptured) + (scenesCaptured == 1 ? " scene" : " scenes") + " into Multitrack");
    }
    return firstId;
}

bool SongModel::undoLastTake (int track)
{
    if (track < 0 || track >= numTracks() || recording (engine))
        return false;
    const auto take = lastTake;
    const auto id = take.itemIds[(size_t) track];
    if (id == 0)
        return false;
    lastTake = {};
    if (find (id) == nullptr || undoStack.empty() || undoStack.size() != take.depth
         || ! redoStack.empty())
        return false;
    // A pedal hold addresses one lane. Only a normal Undo takes a whole multitrack punch back.
    if (! take.multitrack)
        return undo();
    // That lane's loop-region passes went in together, as one stack: they go together.
    const auto* item = find (id);
    if (item == nullptr || item->stack == 0)
        return remove (id);
    const auto members = stackMembers (item->stack);
    beginGesture();
    bool removed = false;
    for (const auto member : members)
        removed = remove (member) || removed;
    endGesture();
    return removed;
}

void SongModel::projectLoaded()
{
    undoStack.clear();
    redoStack.clear();
    gestureDepth = 0;
    lastTake = {};
    discardTracks = 0;
    // A device reset or stop may still have a punch from the previous project in flight.
    SongRecording old;
    while (engine.pollSongRecording (old)) {}
    discardPreviousProject = recording (engine);
    if (discardPreviousProject)
        engine.stopSongRecord();
    engine.setSongArmMask (0);
    selected = 0;
    engine.setSelectedSongTrack (0);
    publish();
    notify();
}

void SongModel::looperTracksMoved (const std::array<int, kMaxTracks>& places)
{
    const auto place = [&] (int t) { return t >= 0 && t < kMaxTracks ? places[(size_t) t] : t; };
    for (auto* stack : { &undoStack, &redoStack })
        for (auto& step : *stack)
        {
            for (auto& item : step.items)
                item.sourceTrack = place (item.sourceTrack);
            for (const auto& take : step.kept)   // (each step has its own copy)
                if (const auto items = take.getProperty ("items", {}); const auto* entries = items.getArray())
                    for (const auto& entry : *entries)
                        if (auto* o = entry.getDynamicObject(); o != nullptr && entry.hasProperty ("sourceTrack"))
                            o->setProperty ("sourceTrack", place ((int) entry.getProperty ("sourceTrack", -1)));
        }
    notify();   // the views show the names and colours of the tracks the items came from
}

void SongModel::rescale (double ratio)
{
    if (! (ratio > 0.0) || std::abs (ratio - 1.0) < 1e-9 || (info.songItems.empty() && info.unloadedSongTakes.isEmpty()))
        return;
    rescaleKept (info.unloadedSongTakes, ratio);
    rescaleItems (info.songItems, ratio);
    undoStack.clear();
    redoStack.clear();
    changed();
}

void SongModel::rescaleItems (std::vector<SongItem>& items, double ratio)
{
    std::map<const SongTake*, std::shared_ptr<const SongTake>> done;
    const auto scale = [ratio] (int64_t v) { return (int64_t) std::llround ((double) v * ratio); };
    for (auto& item : items)
    {
        if (item.take != nullptr)
        {
            auto& fresh = done[item.take.get()];
            if (fresh == nullptr)
            {
                auto t = std::make_shared<SongTake>();
                const auto oldLen = item.take->length();
                const auto newLen = std::max<int64_t> (1, scale (oldLen));
                for (const auto& ch : item.take->channels)
                {
                    std::vector<float> out ((size_t) newLen);
                    for (int64_t i = 0; i < newLen; ++i)
                    {
                        // linear interpolation: a rate change mid-session (the saved
                        // project is re-read with the sinc resampler)
                        const auto x = (double) i / ratio;
                        const auto i0 = std::min<int64_t> (oldLen - 1, (int64_t) x);
                        const auto i1 = std::min<int64_t> (oldLen - 1, i0 + 1);
                        const auto f = (float) (x - (double) i0);
                        out[(size_t) i] = ch[(size_t) i0] + (ch[(size_t) i1] - ch[(size_t) i0]) * f;
                    }
                    t->channels.push_back (std::move (out));
                }
                fresh = t;
            }
            item.take = fresh;
        }
        if (item.midi != nullptr)
        {
            auto m = std::make_shared<MidiClip> (*item.midi);
            m->rescale (ratio);
            if (item.take != nullptr)
                m->length = item.take->length();
            item.midi = std::move (m);
        }
        item.start = scale (item.start);
        item.length = std::max<int64_t> (1, scale (item.length));
        item.offset = scale (item.offset);
        item.fadeIn = scale (item.fadeIn);
        item.fadeOut = scale (item.fadeOut);
    }
}

std::vector<SongItem>& SongClipboard::at (double clipRate)
{
    if (rate > 0.0 && clipRate > 0.0 && std::abs (clipRate - rate) > 0.5)
        SongModel::rescaleItems (items, clipRate / rate);
    rate = clipRate;
    return items;
}

void SongModel::publish()
{
    engine.setNumSongTracks (numTracks());
    engine.song().publish (SongSnapshot::build (info.songItems));
}

void SongModel::changed()
{
    publish();
    notify();
}

void SongModel::notify()
{
    if (onChanged) onChanged();
    for (auto copy = listeners; auto& l : copy)   // a listener may add or remove listeners
        if (l.second) l.second();
}

int SongModel::addListener (std::function<void()> f)
{
    listeners.emplace_back (nextListener, std::move (f));
    return nextListener++;
}

void SongModel::removeListener (int id)
{
    std::erase_if (listeners, [id] (const auto& l) { return l.first == id; });
}

//==============================================================================
namespace SongNames
{
juce::String track (const ProjectInfo& info, int t)
{
    const auto& n = info.trackNames[(size_t) std::clamp (t, 0, kMaxTracks - 1)];
    return n.isEmpty() ? "Track " + juce::String (t + 1) : n;
}

juce::String songTrack (const ProjectInfo& info, int st)
{
    if (st >= 0 && (size_t) st < info.songTracks.size() && info.songTracks[(size_t) st].name.isNotEmpty())
        return info.songTracks[(size_t) st].name;
    return "Track " + juce::String (std::max (0, st) + 1);
}

juce::String item (const ProjectInfo& info, const SongItem& i)
{
    if (i.name.isNotEmpty())
        return i.name;
    if (i.sourceName.isNotEmpty())
        // what its loop, or its track and scene, were called then: the looper may have changed
        return i.sourceSceneName.isEmpty() ? i.sourceName
                                           : i.sourceName + juce::String::fromUTF8 (" \xc2\xb7 ") + i.sourceSceneName;
    if (i.sourceScene >= 0 && i.sourceScene < kMaxScenes)
    {
        // an item from before that was kept is named after the LOOPER track it was copied from
        const auto own = i.sourceTrack >= 0 && i.sourceTrack < kMaxTracks ? i.sourceTrack : i.track;
        const auto& clip = info.clipNames[(size_t) own][(size_t) i.sourceScene];
        if (clip.isNotEmpty())
            return clip;
        return track (info, own) + juce::String::fromUTF8 (" \xc2\xb7 ") + info.sceneNames[(size_t) i.sourceScene];
    }
    return songTrack (info, i.track);
}
} // namespace SongNames

//==============================================================================
namespace SongIO
{
bool keptInUse (const juce::var& kept)
{
    const auto* list = keptItems (kept);
    return list != nullptr && ! list->isEmpty();
}

juce::var save (const ProjectInfo& info, const juce::File& audioDir, const juce::String& stamp, double sampleRate,
                ProjectIO::SaveJob& job)
{
    auto* root = new juce::DynamicObject();
    juce::var rootVar (root);
    root->setProperty ("sampleRate", sampleRate);
    std::map<const SongTake*, int> takeIds;
    juce::Array<juce::var> takes, items;
    for (const auto& item : info.songItems)
    {
        if (item.take == nullptr || item.take->length() <= 0)
            continue;
        auto found = takeIds.find (item.take.get());
        if (found == takeIds.end())
        {
            const auto id = (int) takeIds.size() + 1;
            const auto name = "song-take-" + juce::String (id) + "-" + stamp + ".wav";
            const auto file = audioDir.getChildFile (name);
            job.assets.emplace_back (file, [file, take = item.take, sampleRate] (juce::String& error)
            {
                const float* ptrs[2] = { take->channels[0].data(),
                                         take->channels[(size_t) std::min (1, take->numChannels() - 1)].data() };
                return ProjectIO::writeWav (file, ptrs, take->numChannels(), take->length(), sampleRate, error);
            });
            auto* t = new juce::DynamicObject();
            t->setProperty ("id", id);
            t->setProperty ("file", name);
            t->setProperty ("length", (juce::int64) item.take->length());
            takes.add (juce::var (t));
            job.referenced.add (name);
            found = takeIds.emplace (item.take.get(), id).first;
        }
        auto* o = new juce::DynamicObject();
        o->setProperty ("id", item.id);
        o->setProperty ("take", found->second);
        o->setProperty ("track", item.track);
        o->setProperty ("start", (juce::int64) item.start);
        o->setProperty ("length", (juce::int64) item.length);
        o->setProperty ("offset", (juce::int64) item.offset);
        o->setProperty ("fadeIn", (juce::int64) item.fadeIn);
        o->setProperty ("fadeOut", (juce::int64) item.fadeOut);
        o->setProperty ("gain", item.gain);
        o->setProperty ("reverse", item.reverse);
        o->setProperty ("muted", item.muted);
        o->setProperty ("scene", item.sourceScene);
        if (item.pan != 0.0f)
            o->setProperty ("pan", item.pan);
        if (item.stack != 0)
            o->setProperty ("stack", item.stack);
        if (item.sourceTrack >= 0)
            o->setProperty ("sourceTrack", item.sourceTrack);
        if (item.sourceName.isNotEmpty())
            o->setProperty ("sourceName", item.sourceName);
        if (item.sourceSceneName.isNotEmpty())
            o->setProperty ("sourceSceneName", item.sourceSceneName);
        if (item.sourceColour >= 0)
            o->setProperty ("sourceColour", item.sourceColour);
        if (item.sourceInstrument >= 0)
            o->setProperty ("sourceKind", item.sourceInstrument > 0 ? "instrument" : "audio");
        if (item.printed)
            o->setProperty ("printed", true);
        if (item.name.isNotEmpty())
            o->setProperty ("name", item.name);
        if (item.midi != nullptr)
            o->setProperty ("midi", MidiJson::toVar (*item.midi));   // an older LoopMind ignores it
        items.add (juce::var (o));
    }
    // takes that could not be read at open: back in as they were, under fresh take ids
    for (const auto& kept : info.unloadedSongTakes)
    {
        if (! keptInUse (kept))
            continue;   // no item plays it any more: not written (ProjectIO::save still keeps its file)
        const auto id = takes.size() + 1;
        auto take = kept.getProperty ("take", {}).clone();
        if (auto* t = take.getDynamicObject())
            t->setProperty ("id", id);
        const auto rel = take.getProperty ("file", "").toString();
        if (rel.isNotEmpty())
            job.referenced.add (rel);
        takes.add (take);
        if (const auto* list = kept.getProperty ("items", {}).getArray())
            for (const auto& o : *list)
            {
                auto item = o.clone();
                if (auto* i = item.getDynamicObject())
                    i->setProperty ("take", id);
                items.add (item);
            }
    }
    root->setProperty ("takes", takes);
    root->setProperty ("items", items);
    root->setProperty ("nextId", info.songNextId);
    return rootVar;
}

void load (ProjectInfo& info, const juce::var& song, const juce::File& folder, double rate, double savedRate,
           juce::StringArray& problems)
{
    info.songItems.clear();
    info.unloadedSongTakes.clear();
    info.songNextId = 1;
    if (! song.isObject())
        return;
    const auto songRate = (double) song.getProperty ("sampleRate", savedRate);
    const auto ratio = songRate > 0.0 && rate > 0.0 ? rate / songRate : 1.0;
    const auto scale = [ratio] (const juce::var& v) { return (int64_t) std::llround ((double) (juce::int64) v * ratio); };
    std::map<int, std::shared_ptr<const SongTake>> takes;
    // a take that cannot be read stays in the project, its items with it (a save writes them back)
    std::map<int, int> unreadable;   // take id -> index in info.unloadedSongTakes
    std::vector<std::pair<int, juce::String>> reports;   // index in info.unloadedSongTakes -> what failed
    const auto keep = [&] (const juce::var& t, const juce::String& why)
    {
        reports.emplace_back (info.unloadedSongTakes.size(), why);
        auto take = t.clone();
        if (auto* o = take.getDynamicObject(); o != nullptr && t.hasProperty ("length"))
            o->setProperty ("length", (juce::int64) scale (t.getProperty ("length", 0)));
        auto* kept = new juce::DynamicObject();
        kept->setProperty ("take", take);
        kept->setProperty ("items", juce::Array<juce::var>());
        unreadable[(int) t.getProperty ("id", 0)] = info.unloadedSongTakes.size();
        info.unloadedSongTakes.add (juce::var (kept));
    };
    if (const auto* list = song.getProperty ("takes", {}).getArray())
        for (const auto& t : *list)
        {
            const auto rel = t.getProperty ("file", "").toString();
            const auto file = ProjectIO::projectAudioFile (folder, rel);
            if (file == juce::File())
            {
                keep (t, "Multitrack audio " + rel.quoted() + " is not a file in the project's audio folder");
                continue;
            }
            std::vector<std::vector<float>> data;
            juce::String err;
            if (! ProjectIO::readAudio (file, rate, data, err) || data.empty() || data[0].empty())
            {
                keep (t, "Multitrack audio " + file.getFileName() + ": " + err);
                continue;
            }
            auto take = std::make_shared<SongTake>();
            take->channels = std::move (data);
            takes[(int) t.getProperty ("id", 0)] = take;
        }
    int maxId = 0;
    if (const auto* list = song.getProperty ("items", {}).getArray())
        for (const auto& o : *list)
        {
            const auto take = takes.find ((int) o.getProperty ("take", 0));
            if (take == takes.end())
            {
                if (const auto kept = unreadable.find ((int) o.getProperty ("take", 0)); kept != unreadable.end())
                {
                    auto item = o.clone();
                    if (auto* i = item.getDynamicObject())
                        for (const auto* key : kItemPositions)
                            if (o.hasProperty (key))
                                i->setProperty (key, (juce::int64) scale (o.getProperty (key, 0)));
                    if (auto* keptList = keptItems (info.unloadedSongTakes.getReference (kept->second)))
                        keptList->add (item);
                    maxId = std::max (maxId, (int) o.getProperty ("id", 0));   // new items never take its id
                }
                continue;
            }
            SongItem item;
            item.id = (int) o.getProperty ("id", 0);
            item.take = take->second;
            item.track = juce::jlimit (0, kMaxTracks - 1, (int) o.getProperty ("track", 0));
            item.start = std::max<int64_t> (0, scale (o.getProperty ("start", 0)));
            item.length = std::max<int64_t> (1, scale (o.getProperty ("length", 1)));
            item.offset = std::max<int64_t> (0, scale (o.getProperty ("offset", 0))) % item.take->length();
            item.fadeIn = juce::jlimit<int64_t> (0, item.length, scale (o.getProperty ("fadeIn", 0)));
            item.fadeOut = juce::jlimit<int64_t> (0, item.length - item.fadeIn, scale (o.getProperty ("fadeOut", 0)));
            item.gain = juce::jlimit (0.0f, 4.0f, (float) (double) o.getProperty ("gain", 1.0));
            item.reverse = (bool) o.getProperty ("reverse", false);
            item.muted = (bool) o.getProperty ("muted", false);
            item.sourceScene = juce::jlimit (-1, kMaxScenes - 1, (int) o.getProperty ("scene", -1));
            item.pan = juce::jlimit (-1.0f, 1.0f, (float) (double) o.getProperty ("pan", 0.0));
            item.stack = std::max (0, (int) o.getProperty ("stack", 0));
            item.sourceTrack = juce::jlimit (-1, kMaxTracks - 1, (int) o.getProperty ("sourceTrack", -1));
            item.sourceName = o.getProperty ("sourceName", {}).toString();
            item.sourceSceneName = o.getProperty ("sourceSceneName", {}).toString();
            item.sourceColour = juce::jlimit (-1, kMaxTracks - 1, (int) o.getProperty ("sourceColour", -1));
            item.sourceInstrument = o.hasProperty ("sourceKind") ? (o.getProperty ("sourceKind", {}).toString() == "instrument" ? 1 : 0) : -1;
            item.printed = (bool) o.getProperty ("printed", false);
            item.name = o.getProperty ("name", {}).toString();
            if (auto midi = MidiJson::fromVar (o.getProperty ("midi", {})))
            {
                midi->cyclic = false;
                midi->rescale (ratio);
                midi->length = item.take->length();
                item.midi = std::move (midi);
            }
            maxId = std::max (maxId, item.id);
            info.songItems.push_back (item);
        }
    // ids stay unique even when a hand-edited file repeats one
    std::map<int, int> seen;
    for (auto& item : info.songItems)
        if (item.id <= 0 || seen[item.id]++ > 0)
            item.id = ++maxId;
    info.songNextId = std::max ((int) song.getProperty ("nextId", 1), maxId + 1);

    // the takes that could not be read: their items are not drawn, so the report says where they are
    const auto* savedTracks = song.getProperty ("tracks", {}).getArray();
    for (const auto& [index, why] : reports)
    {
        std::map<int, std::vector<int64_t>> starts;   // SONG track -> item starts
        if (const auto* list = keptItems (info.unloadedSongTakes.getReference (index)))
            for (const auto& o : *list)
                starts[(int) o.getProperty ("track", 0)].push_back ((juce::int64) o.getProperty ("start", 0));
        juce::StringArray where;
        for (auto& [track, at] : starts)
        {
            auto label = "SONG track " + juce::String (track + 1);
            if (savedTracks != nullptr && track >= 0 && track < savedTracks->size())
                if (const auto name = (*savedTracks)[track].getProperty ("name", "").toString();
                    name.isNotEmpty() && name != "Track " + juce::String (track + 1))
                    label << " " << name.quoted();
            std::sort (at.begin(), at.end());
            juce::StringArray times;
            for (const auto s : at)
                times.add (songClock (s, rate > 0.0 ? rate : songRate));
            where.add (label + " at " + times.joinIntoString (", "));
        }
        problems.add (why + " (the take stays in the project, not shown"
                      + (where.isEmpty() ? juce::String() : " on " + where.joinIntoString ("; "))
                      + ", and loads when the file can be read)");
    }
}

void referencedFiles (const juce::var& song, juce::StringArray& out)
{
    if (const auto* list = song.getProperty ("takes", {}).getArray())
        for (const auto& t : *list)
            out.addIfNotAlreadyThere (t.getProperty ("file", "").toString());
}
} // namespace SongIO
} // namespace lm
