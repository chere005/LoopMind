#include "SongModel.h"
#include "../engine/VolumeLaw.h"

#include <algorithm>
#include <cmath>
#include <map>

namespace lm
{
namespace
{
bool sameEdit (const SongItem& a, const SongItem& b) noexcept
{
    return a.start == b.start && a.length == b.length && a.track == b.track && a.offset == b.offset
           && a.fadeIn == b.fadeIn && a.fadeOut == b.fadeOut && std::abs (a.gain - b.gain) < 1e-7f
           && a.reverse == b.reverse && a.muted == b.muted && std::abs (a.pan - b.pan) < 1e-7f
           && a.stack == b.stack && a.printed == b.printed;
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
    const auto rate = engine.getSampleRate() > 0.0 ? engine.getSampleRate() : 48000.0;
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

int SongModel::addClip (int track, int scene, int toTrack, int64_t start, int64_t length)
{
    if (toTrack < 0 || toTrack >= kMaxTracks)
        return 0;
    ClipSnapshot snap;
    if (! engine.readClip (track, scene, snap) || snap.length <= 0 || snap.audio == nullptr)
        return 0;
    auto take = std::make_shared<SongTake>();
    take->channels.resize ((size_t) juce::jlimit (1, 2, snap.channels));
    for (int c = 0; c < take->numChannels(); ++c)
    {
        const auto* src = snap.audio->channel (std::min (c, snap.audio->numChannels - 1));
        take->channels[(size_t) c].assign (src, src + snap.length);
    }
    remember();
    SongItem item;
    item.id = nextId();
    item.track = toTrack;
    item.start = std::max<int64_t> (0, start);
    item.length = length > 0 ? length : snap.length;
    item.sourceScene = scene;
    item.sourceTrack = track;
    item.gain = 1.0f / (float) std::max (1, snap.layerCount);   // as the loop plays (its layers averaged)
    item.take = take;
    info.songItems.push_back (item);
    changed();
    return item.id;
}

std::vector<int> SongModel::addScene (int scene, int64_t start)
{
    std::vector<int> ids;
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
    for (int t = 0; t < nt; ++t)
        if (const auto id = addClip (t, scene, t, start, longest); id != 0)
            ids.push_back (id);
    endGesture();
    return ids;
}

std::vector<int> SongModel::addSceneStack (int scene, int toTrack, int64_t start, bool* missedPlugins)
{
    std::vector<int> ids;
    if (missedPlugins != nullptr)
        *missedPlugins = false;
    if (toTrack < 0 || toTrack >= kMaxTracks)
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
        auto take = std::make_shared<SongTake>();
        float gain = 1.0f;   // a print carries the layer gain; a dry copy plays it like addClip
        const bool replay = params.replayFx.load() && ! snap.audio->legacyPrintedFx;
        std::vector<float> wetL, wetR;
        if (replay && engine.renderReplayPrint (t, scene, info.trackFxForScene (t, scene), wetL, wetR))
        {
            take->channels = { std::move (wetL), std::move (wetR) };
        }
        else
        {
            if (replay && missedPlugins != nullptr)
                *missedPlugins = true;   // plugin inserts: the loop comes in dry
            take->channels.resize ((size_t) juce::jlimit (1, 2, snap.channels));
            for (int c = 0; c < take->numChannels(); ++c)
            {
                const auto* src = snap.audio->channel (std::min (c, snap.audio->numChannels - 1));
                take->channels[(size_t) c].assign (src, src + snap.length);
            }
            gain = 1.0f / (float) std::max (1, snap.layerCount);
        }

        SongItem item;
        item.track = toTrack;
        item.start = std::max<int64_t> (0, start);
        item.length = longest;
        item.sourceScene = scene;
        item.sourceTrack = t;
        item.stack = stackId;
        item.printed = true;
        // it starts as the scene sounded: its source track's level and pan (muted if muted)
        item.gain = gain * VolumeLaw::clampTrackGain (params.volume.load());
        item.pan = juce::jlimit (-1.0f, 1.0f, params.pan.load());
        item.muted = params.mute.load();
        item.take = take;
        made.push_back (std::move (item));
    }
    if (made.empty())
        return ids;
    remember();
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
    item.track = juce::jlimit (0, kMaxTracks - 1, item.track);
    item.start = std::max<int64_t> (0, item.start);
    item.length = std::max<int64_t> (1, item.length);
    remember();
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
            next.track = juce::jlimit (0, kMaxTracks - 1, next.track);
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
    if (track >= 0 && track < kMaxTracks)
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

void SongModel::clear()
{
    if (info.songItems.empty())
        return;
    remember();
    info.songItems.clear();
    changed();
}

void SongModel::beginGesture()
{
    if (gestureDepth++ == 0)
    {
        undoStack.push_back (info.songItems);
        if (undoStack.size() > kMaxUndo)
            undoStack.erase (undoStack.begin());
        redoStack.clear();
    }
}

void SongModel::endGesture()
{
    if (gestureDepth > 0 && --gestureDepth == 0 && ! undoStack.empty()
        && undoStack.back().size() == info.songItems.size())
    {
        // nothing changed during the gesture: no undo step
        bool same = true;
        for (size_t i = 0; i < info.songItems.size() && same; ++i)
        {
            const auto& a = undoStack.back()[i];
            const auto& b = info.songItems[i];
            same = a.id == b.id && sameEdit (a, b);
        }
        if (same)
            undoStack.pop_back();
    }
}

void SongModel::remember()
{
    if (gestureDepth > 0)
        return;
    undoStack.push_back (info.songItems);
    if (undoStack.size() > kMaxUndo)
        undoStack.erase (undoStack.begin());
    redoStack.clear();
}

bool SongModel::undo()
{
    if (undoStack.empty())
        return false;
    redoStack.push_back (info.songItems);
    info.songItems = undoStack.back();
    undoStack.pop_back();
    changed();
    return true;
}

bool SongModel::redo()
{
    if (redoStack.empty())
        return false;
    undoStack.push_back (info.songItems);
    info.songItems = redoStack.back();
    redoStack.pop_back();
    changed();
    return true;
}

void SongModel::projectLoaded()
{
    undoStack.clear();
    redoStack.clear();
    gestureDepth = 0;
    publish();
    notify();
}

void SongModel::rescale (double ratio)
{
    if (! (ratio > 0.0) || std::abs (ratio - 1.0) < 1e-9 || info.songItems.empty())
        return;
    std::map<const SongTake*, std::shared_ptr<const SongTake>> done;
    const auto scale = [ratio] (int64_t v) { return (int64_t) std::llround ((double) v * ratio); };
    for (auto& item : info.songItems)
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
        item.start = scale (item.start);
        item.length = std::max<int64_t> (1, scale (item.length));
        item.offset = scale (item.offset);
        item.fadeIn = scale (item.fadeIn);
        item.fadeOut = scale (item.fadeOut);
    }
    undoStack.clear();
    redoStack.clear();
    changed();
}

void SongModel::publish()
{
    // Phase 1 stand-in (Phase 2 owns the song track list): a strip runs for every track an item uses.
    int needed = engine.getNumSongTracks();
    for (const auto& item : info.songItems)
        needed = std::max (needed, item.track + 1);
    engine.setNumSongTracks (needed);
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

juce::String item (const ProjectInfo& info, const SongItem& i)
{
    if (i.name.isNotEmpty())
        return i.name;
    if (i.sourceScene >= 0 && i.sourceScene < kMaxScenes)
    {
        // a stack member sits on the lane's track but belongs to the track it was copied from
        const auto own = i.stack != 0 && i.sourceTrack >= 0 && i.sourceTrack < kMaxTracks ? i.sourceTrack : i.track;
        const auto& clip = info.clipNames[(size_t) own][(size_t) i.sourceScene];
        if (clip.isNotEmpty())
            return clip;
        return track (info, own) + juce::String::fromUTF8 (" \xc2\xb7 ") + info.sceneNames[(size_t) i.sourceScene];
    }
    return track (info, i.track);
}
} // namespace SongNames

//==============================================================================
namespace SongIO
{
juce::var save (const ProjectInfo& info, const juce::File& audioDir, const juce::String& stamp, double sampleRate,
                juce::Array<juce::File>& written, juce::StringArray& referenced, juce::String& error)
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
            written.add (file);
            const float* ptrs[2] = { item.take->channels[0].data(),
                                     item.take->channels[(size_t) std::min (1, item.take->numChannels() - 1)].data() };
            if (! ProjectIO::writeWav (file, ptrs, item.take->numChannels(), item.take->length(), sampleRate, error))
                return {};
            auto* t = new juce::DynamicObject();
            t->setProperty ("id", id);
            t->setProperty ("file", "audio/" + name);
            t->setProperty ("length", (juce::int64) item.take->length());
            takes.add (juce::var (t));
            referenced.add ("audio/" + name);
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
        if (item.printed)
            o->setProperty ("printed", true);
        if (item.name.isNotEmpty())
            o->setProperty ("name", item.name);
        items.add (juce::var (o));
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
    info.songNextId = 1;
    if (! song.isObject())
        return;
    const auto songRate = (double) song.getProperty ("sampleRate", savedRate);
    const auto ratio = songRate > 0.0 && rate > 0.0 ? rate / songRate : 1.0;
    const auto scale = [ratio] (const juce::var& v) { return (int64_t) std::llround ((double) (juce::int64) v * ratio); };
    std::map<int, std::shared_ptr<const SongTake>> takes;
    if (const auto* list = song.getProperty ("takes", {}).getArray())
        for (const auto& t : *list)
        {
            const auto file = folder.getChildFile (t.getProperty ("file", "").toString());
            std::vector<std::vector<float>> data;
            juce::String err;
            if (! ProjectIO::readAudio (file, rate, data, err) || data.empty() || data[0].empty())
            {
                problems.add ("Song audio " + file.getFileName() + ": " + err);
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
                continue;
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
            item.printed = (bool) o.getProperty ("printed", false);
            item.name = o.getProperty ("name", {}).toString();
            maxId = std::max (maxId, item.id);
            info.songItems.push_back (item);
        }
    // ids stay unique even when a hand-edited file repeats one
    std::map<int, int> seen;
    for (auto& item : info.songItems)
        if (item.id <= 0 || seen[item.id]++ > 0)
            item.id = ++maxId;
    info.songNextId = std::max ((int) song.getProperty ("nextId", 1), maxId + 1);
}

void referencedFiles (const juce::var& song, juce::StringArray& out)
{
    if (const auto* list = song.getProperty ("takes", {}).getArray())
        for (const auto& t : *list)
            out.addIfNotAlreadyThere (t.getProperty ("file", "").toString());
}
} // namespace SongIO
} // namespace lm
