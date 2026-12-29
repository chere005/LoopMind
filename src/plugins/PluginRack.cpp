#include "PluginRack.h"
#include "../model/FxPresets.h"
#include "../model/InstrumentTracks.h"

#include <algorithm>

namespace lm
{
namespace
{
constexpr int kParamSyncLimit = 512;   // parameters followed per poll (live -> replay)

juce::MemoryBlock stateOf (const HostedPlugin* plugin)
{
    juce::MemoryBlock state;
    if (plugin != nullptr && plugin->instance() != nullptr)
        plugin->instance()->getStateInformation (state);
    return state;
}

void applyState (HostedPlugin* plugin, const juce::MemoryBlock& state)
{
    if (plugin != nullptr && plugin->instance() != nullptr && state.getSize() > 0)
        plugin->instance()->setStateInformation (state.getData(), (int) state.getSize());
}
} // namespace

PluginRack::PluginRack (Engine& e, juce::AudioPluginFormatManager& f, PluginCatalog& c)
    : engine (e), formats (f), catalog (c)
{
}

PluginRack::~PluginRack()
{
    if (hooksInstalled)
    {
        ProjectIO::pluginHooks() = {};
        FxPresets::pluginHooks() = {};
        InstrumentTracks::pluginHooks() = {};
    }
    // the engine lets go of every plugin set (they are freed by its housekeeping)
    if (! input.empty())
        engine.setInputInserts (nullptr);
    for (int t = 0; t < kMaxTracks; ++t)
        if (std::any_of (tracks[(size_t) t].begin(), tracks[(size_t) t].end(), [] (const Strip& s) { return ! s.empty(); }))
        {
            engine.setTrackInserts (t, nullptr, nullptr);
            engine.dropKeptState (t);
        }
    for (int i = 0; i < kMixerBusCount; ++i)
        if (! buses[(size_t) i].empty())
            engine.setBusInserts (i, nullptr);
    for (int i = 0; i < kMixerOutputCount; ++i)
        if (! outputs[(size_t) i].empty())
            engine.setOutputInserts (i, nullptr);
}

void PluginRack::installHooks()
{
    hooksInstalled = true;
    ProjectIO::pluginHooks().save = [this] (MixerStripKind kind, int index) { return toVar (kind, index); };
    ProjectIO::pluginHooks().load = [this] (MixerStripKind kind, int index, const juce::var& v) { fromVar (kind, index, v); };
    ProjectIO::pluginHooks().copyTrack = [this] (int source, int target) { copyTrack (source, target); };
    ProjectIO::pluginHooks().saveScene = [this] (int t, int s) { return sceneToVar (t, s); };
    ProjectIO::pluginHooks().loadScene = [this] (int t, int s, const juce::var& v) { sceneFromVar (t, s, v); };
    ProjectIO::pluginHooks().shareScene = [this] (int t, int from, int to) { tracks[(size_t) t][(size_t) to] = tracks[(size_t) t][(size_t) from]; };
    ProjectIO::pluginHooks().copyScene = [this] (int t, int s, int toT, int toS) { sceneFromVar (toT, toS, sceneToVar (t, s)); };
    ProjectIO::pluginHooks().keepScene = [this] (int t, int s) { tracks[(size_t) t][kKept] = tracks[(size_t) t][(size_t) s]; };
    ProjectIO::pluginHooks().restoreScene = [this] (int t, int s)
    {
        tracks[(size_t) t][(size_t) s] = std::move (tracks[(size_t) t][kKept]);
        tracks[(size_t) t][kKept].clear();
        changed();
    };
    ProjectIO::pluginHooks().dropKept = [this] (int t) { tracks[(size_t) t][kKept].clear(); };
    ProjectIO::pluginHooks().offline = [this] (const juce::var& v, double rate, juce::StringArray& missing) { return offlineSet (v, rate, missing); };
    // a preset's plugins are the input chain's
    FxPresets::pluginHooks().capture = [this] { return toVar (MixerStripKind::Input, 0); };
    FxPresets::pluginHooks().apply = [this] (const juce::var& v) { fromVar (MixerStripKind::Input, 0, v); };
    FxPresets::pluginHooks().count = [this] { return slotCount (MixerStripKind::Input, 0); };
    InstrumentTracks::pluginHooks().save = [this] (const Instrument& i) { return instrumentToVar (i); };
    InstrumentTracks::pluginHooks().load = [this] (const juce::var& v) { return instrumentFromVar (v); };
}

const char* PluginRack::pointId (InsertPoint p) noexcept
{
    switch (p)
    {
        case InsertPoint::PreAmp:  return "preAmp";
        case InsertPoint::PostCab: return "postCab";
        case InsertPoint::End:     break;
    }
    return "end";
}

InsertPoint PluginRack::pointFromId (const juce::String& id) noexcept
{
    if (id == "preAmp")  return InsertPoint::PreAmp;
    if (id == "postCab") return InsertPoint::PostCab;
    return InsertPoint::End;
}

juce::String PluginRack::pointName (InsertPoint p)
{
    switch (p)
    {
        case InsertPoint::PreAmp:  return "Pre-amp (after Comp)";
        case InsertPoint::PostCab: return "Post-cab (after Cab)";
        case InsertPoint::End:     break;
    }
    return "End (after Reverb)";
}

PluginRack::Strip* PluginRack::strip (MixerStripKind kind, int index)
{
    switch (kind)
    {
        case MixerStripKind::Track:  return index >= 0 && index < kMaxTracks ? &tracks[(size_t) index][(size_t) engine.stateScene()] : nullptr;
        case MixerStripKind::Bus:    return index >= 0 && index < kMixerBusCount ? &buses[(size_t) index] : nullptr;
        case MixerStripKind::Output: return index >= 0 && index < kMixerOutputCount ? &outputs[(size_t) index] : nullptr;
        case MixerStripKind::Input:  return &input;
        case MixerStripKind::Master:
        case MixerStripKind::SongTrack: break;
    }
    return nullptr;
}

const PluginRack::Strip* PluginRack::strip (MixerStripKind kind, int index) const
{
    return const_cast<PluginRack*> (this)->strip (kind, index);
}

double PluginRack::sampleRate() const
{
    const auto rate = engine.getSampleRate();
    return rate > 0.0 ? rate : 48000.0;
}

void PluginRack::changed()
{
    if (onChanged)
        onChanged();
}

juce::String PluginRack::stripLabel (MixerStripKind kind, int index) const
{
    switch (kind)
    {
        case MixerStripKind::Track:  return "Track " + juce::String (index + 1);
        case MixerStripKind::Bus:    return "Bus " + juce::String (index + 1);
        case MixerStripKind::Output: return "Output " + juce::String (index * 2 + 1) + "/" + juce::String (index * 2 + 2);
        case MixerStripKind::Input:  return "Input FX";
        case MixerStripKind::Master:
        case MixerStripKind::SongTrack: break;
    }
    return "Master";
}

std::unique_ptr<juce::AudioPluginInstance> PluginRack::instantiate (const PluginIdentity& id, juce::String& error)
{
    juce::PluginDescription description;
    if (! catalog.find (id.uid, id.format, id.name, description))
        description = id.description;   // not scanned (yet): the stored description still loads it
    if (description.fileOrIdentifier.isEmpty() || catalog.isBlacklisted ({}, description.fileOrIdentifier))
    {
        error = id.name + " is not installed";
        return {};
    }
    auto instance = formats.createPluginInstance (description, sampleRate(), kBlockSize, error);
    if (instance == nullptr && error.isEmpty())
        error = "Could not load " + id.name;
    return instance;
}

bool PluginRack::makeSlot (MixerStripKind kind, const PluginIdentity& id, const juce::MemoryBlock* state, Slot& out,
                           juce::String& error, bool allowMissing)
{
    out.id = id;
    out.control = std::make_shared<PluginSlotControl>();
    out.control->name = id.name;
    auto live = instantiate (id, error);
    std::unique_ptr<juce::AudioPluginInstance> replay;
    if (live != nullptr && kind == MixerStripKind::Track)
        replay = instantiate (id, error);
    if (live == nullptr || (kind == MixerStripKind::Track && replay == nullptr))
    {
        if (! allowMissing)
            return false;
        // a placeholder: passes audio, keeps the state for the next save
        live.reset();
        replay.reset();
        if (state != nullptr)
            out.keptState = *state;
    }
    out.live = std::make_shared<HostedPlugin> (std::move (live), out.control, false);
    if (kind == MixerStripKind::Track)
        out.replay = std::make_shared<HostedPlugin> (std::move (replay), out.control, false);
    if (state != nullptr)
    {
        applyState (out.live.get(), *state);
        applyState (out.replay.get(), *state);
    }
    return true;
}

void PluginRack::install (MixerStripKind kind, int index)
{
    auto* s = strip (kind, index);
    if (s == nullptr)
        return;
    std::vector<PluginInsertSet::Entry> live, replay;
    for (size_t i = 0; i < s->size(); ++i)
    {
        const auto& slot = (*s)[i];
        const auto point = hasInsertPoints (kind) ? slot.point : InsertPoint::End;
        live.push_back ({ slot.live, point, (int) i });
        if (slot.replay != nullptr)
            replay.push_back ({ slot.replay, point, (int) i });
    }
    switch (kind)
    {
        case MixerStripKind::Input:
            if (! live.empty() || engine.getInputInserts() != nullptr)
                engine.setInputInserts (live.empty() ? nullptr : std::make_unique<PluginInsertSet> (std::move (live)));
            break;
        case MixerStripKind::Track:
            installTrack (index, engine.stateScene());
            break;
        case MixerStripKind::Bus:
            if (! live.empty() || engine.getBusInserts (index) != nullptr)
                engine.setBusInserts (index, live.empty() ? nullptr : std::make_unique<PluginInsertSet> (std::move (live)));
            break;
        case MixerStripKind::Output:
            if (! live.empty() || engine.getOutputInserts (index) != nullptr)
                engine.setOutputInserts (index, live.empty() ? nullptr : std::make_unique<PluginInsertSet> (std::move (live)));
            break;
        case MixerStripKind::Master:
        case MixerStripKind::SongTrack:
            break;
    }
}

void PluginRack::installTrack (int track, int scene)
{
    const auto& s = tracks[(size_t) track][(size_t) scene];
    if (s.empty())
    {
        if (engine.getSceneInserts (track, scene) != nullptr || engine.getSceneReplayInserts (track, scene) != nullptr)
            engine.setSceneInserts (track, scene, nullptr, nullptr);
        return;
    }
    std::vector<PluginInsertSet::Entry> live, replay;
    for (size_t i = 0; i < s.size(); ++i)
    {
        live.push_back ({ s[i].live, s[i].point, (int) i });
        replay.push_back ({ s[i].replay, s[i].point, (int) i });
    }
    engine.setSceneInserts (track, scene, std::make_shared<PluginInsertSet> (std::move (live)),
                            std::make_shared<PluginInsertSet> (std::move (replay)));
}

void PluginRack::own (MixerStripKind kind, int index)
{
    if (kind != MixerStripKind::Track || index < 0 || index >= kMaxTracks)
        return;
    auto& row = tracks[(size_t) index];
    auto& mine = row[(size_t) engine.stateScene()];
    const auto shares = [&mine] (const Strip& other)
    {
        return &other != &mine && std::any_of (mine.begin(), mine.end(), [&other] (const Slot& a)
        { return std::any_of (other.begin(), other.end(), [&a] (const Slot& b) { return a.live == b.live; }); });
    };
    if (! std::any_of (row.begin(), row.end(), shares))
        return;
    mine = readStrip (kind, toVar (kind, index));
    install (kind, index);
}

void PluginRack::ownInstrument (int track)
{
    const auto scene = engine.stateScene();
    const auto mine = engine.sceneInstrument (track, scene);
    const auto* plugin = dynamic_cast<const PluginInstrument*> (mine.get());
    if (plugin == nullptr || plugin->isMissing())
        return;
    for (int s = 0; s <= kMaxScenes; ++s)
        if (s != scene && (s < kMaxScenes ? engine.sceneInstrument (track, s).get() : engine.keptInstrument (track)) == mine.get())
        {
            const auto values = engine.sceneValues (track, scene);
            engine.setSceneInstrument (track, scene, std::shared_ptr<InputProcessor> (instrumentFromVar (instrumentToVar (*plugin))));
            engine.setSceneValues (track, scene, values);
            return;
        }
}

int PluginRack::slotCount (MixerStripKind kind, int index) const
{
    const auto* s = strip (kind, index);
    return s != nullptr ? (int) s->size() : 0;
}

PluginRack::SlotView PluginRack::slot (MixerStripKind kind, int index, int which) const
{
    SlotView view;
    const auto* s = strip (kind, index);
    if (s == nullptr || which < 0 || which >= (int) s->size())
        return view;
    const auto& slot = (*s)[(size_t) which];
    view.name = slot.id.name;
    view.format = slot.id.format;
    view.point = slot.point;
    view.bypassed = slot.control->bypassed.load();
    view.faulted = slot.control->faulted.load();
    view.missing = slot.live->instance() == nullptr;
    view.boardSwitch = slot.control->boardSwitch.load();
    view.latency = slot.live->latencySamples();
    view.load = slot.load;
    if (view.missing)
        view.status = "Missing: " + slot.id.name;
    else if (slot.live->problem().isNotEmpty())
        view.status = slot.id.name + " " + slot.live->problem();
    else if (view.faulted)
        view.status = "Auto-bypassed: invalid output";
    else if (slot.load > 0.8f)
        view.status = "Overload: too slow for the buffer";
    return view;
}

bool PluginRack::addPlugin (MixerStripKind kind, int index, const juce::PluginDescription& description, InsertPoint point,
                            juce::String& error)
{
    auto* s = strip (kind, index);
    if (s == nullptr)
    {
        error = "Plugins cannot go there";
        return false;
    }
    if ((int) s->size() >= kMaxSlots)
    {
        error = "A strip holds up to " + juce::String (kMaxSlots) + " plugins";
        return false;
    }
    Slot slot;
    if (! makeSlot (kind, PluginIdentity::from (description), nullptr, slot, error, false))
        return false;
    slot.point = hasInsertPoints (kind) ? point : InsertPoint::End;
    own (kind, index);
    s->push_back (std::move (slot));
    install (kind, index);
    changed();
    return true;
}

void PluginRack::removePlugin (MixerStripKind kind, int index, int which)
{
    auto* s = strip (kind, index);
    if (s == nullptr || which < 0 || which >= (int) s->size())
        return;
    own (kind, index);
    s->erase (s->begin() + which);
    install (kind, index);
    changed();
}

void PluginRack::setBypassed (MixerStripKind kind, int index, int which, bool bypassed)
{
    auto* s = strip (kind, index);
    if (s == nullptr || which < 0 || which >= (int) s->size())
        return;
    own (kind, index);
    auto& slot = (*s)[(size_t) which];
    if (! bypassed)
    {
        slot.control->faulted.store (false);   // the user switches a guarded slot back on
        slot.reportedFault = false;
    }
    slot.control->bypassed.store (bypassed);
    changed();
}

void PluginRack::setInsertPoint (MixerStripKind kind, int index, int which, InsertPoint point)
{
    auto* s = strip (kind, index);
    if (! hasInsertPoints (kind) || s == nullptr || which < 0 || which >= (int) s->size())
        return;
    own (kind, index);
    (*s)[(size_t) which].point = point;
    install (kind, index);
    changed();
}

void PluginRack::setBoardSwitch (int which, int code)
{
    auto* s = &input;   // the board plays the input chain
    if (which < 0 || which >= (int) s->size())
        return;
    for (auto& slot : *s)
        if (code >= 0 && slot.control->boardSwitch.load() == code)
            slot.control->boardSwitch.store (-1);
    (*s)[(size_t) which].control->boardSwitch.store (code);
    changed();
}

std::shared_ptr<HostedPlugin> PluginRack::editorPlugin (MixerStripKind kind, int index, int which) const
{
    const auto* s = strip (kind, index);
    if (s == nullptr || which < 0 || which >= (int) s->size() || (*s)[(size_t) which].live->instance() == nullptr)
        return {};
    return (*s)[(size_t) which].live;
}

void PluginRack::syncReplay (MixerStripKind kind, int index, int which)
{
    auto* s = strip (kind, index);
    if (s == nullptr || which < 0 || which >= (int) s->size())
        return;
    auto& slot = (*s)[(size_t) which];
    if (slot.replay != nullptr)
        applyState (slot.replay.get(), stateOf (slot.live.get()));
}

void PluginRack::syncReplay (const HostedPlugin* live)
{
    for (auto& row : tracks)
        for (auto& scene : row)
            for (auto& slot : scene)
                if (slot.live.get() == live && slot.replay != nullptr)
                {
                    applyState (slot.replay.get(), stateOf (live));
                    return;
                }
}

juce::var PluginRack::slotToVar (const Slot& slot) const
{
    auto v = slot.id.toVar();
    auto* o = v.getDynamicObject();
    const auto state = slot.live->instance() != nullptr ? stateOf (slot.live.get()) : slot.keptState;
    if (state.getSize() > 0)
        o->setProperty ("state", state.toBase64Encoding());
    o->setProperty ("point", pointId (slot.point));
    o->setProperty ("bypassed", slot.control->bypassed.load());
    if (slot.control->boardSwitch.load() >= 0)
        o->setProperty ("switch", slot.control->boardSwitch.load());
    return v;
}

juce::var PluginRack::toVar (MixerStripKind kind, int index) const
{
    const auto* s = strip (kind, index);
    if (s == nullptr || s->empty())
        return {};
    juce::Array<juce::var> list;
    for (const auto& slot : *s)
        list.add (slotToVar (slot));
    return list;
}

PluginRack::Strip PluginRack::readStrip (MixerStripKind kind, const juce::var& v)
{
    Strip fresh;
    if (const auto* list = v.getArray())
        for (const auto& entry : *list)
        {
            if ((int) fresh.size() >= kMaxSlots || ! entry.isObject())
                continue;
            const auto id = PluginIdentity::fromVar (entry);
            juce::MemoryBlock state;
            if (entry.hasProperty ("state"))
                state.fromBase64Encoding (entry.getProperty ("state", "").toString());
            Slot slot;
            juce::String error;
            makeSlot (kind, id, &state, slot, error, true);
            slot.point = hasInsertPoints (kind) ? pointFromId (entry.getProperty ("point", "end").toString())
                                                : InsertPoint::End;
            slot.control->bypassed.store ((bool) entry.getProperty ("bypassed", false));
            slot.control->boardSwitch.store (kind == MixerStripKind::Input ? (int) entry.getProperty ("switch", -1) : -1);
            fresh.push_back (std::move (slot));
        }
    return fresh;
}

void PluginRack::fromVar (MixerStripKind kind, int index, const juce::var& v)
{
    auto* s = strip (kind, index);
    if (s == nullptr || ((! v.isArray() || v.size() == 0) && s->empty()))
        return;
    *s = readStrip (kind, v);
    install (kind, index);
    changed();
}

juce::var PluginRack::sceneToVar (int track, int scene) const
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return {};
    juce::Array<juce::var> list;
    for (const auto& slot : tracks[(size_t) track][(size_t) scene])
        list.add (slotToVar (slot));
    return list.isEmpty() ? juce::var() : juce::var (list);
}

void PluginRack::sceneFromVar (int track, int scene, const juce::var& v)
{
    if (track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return;
    auto& s = tracks[(size_t) track][(size_t) scene];
    if ((! v.isArray() || v.size() == 0) && s.empty())
        return;
    s = readStrip (MixerStripKind::Track, v);
    installTrack (track, scene);
    changed();
}

void PluginRack::copyTrack (int source, int target)
{
    if (source == target)
        return;
    fromVar (MixerStripKind::Track, target, toVar (MixerStripKind::Track, source));
}

std::shared_ptr<FxInserts> PluginRack::offlineSet (const juce::var& v, double rate, juce::StringArray& missing)
{
    const auto* list = v.getArray();
    if (list == nullptr || rate <= 0.0)
        return {};
    std::vector<PluginInsertSet::Entry> entries;
    for (const auto& entry : *list)
    {
        if ((int) entries.size() >= kMaxSlots || ! entry.isObject())
            continue;
        const auto id = PluginIdentity::fromVar (entry);
        juce::String error;
        auto instance = instantiate (id, error);
        const bool bypassed = (bool) entry.getProperty ("bypassed", false);
        if (instance == nullptr)
        {
            if (! bypassed)   // switched off, the sound is whole without it
                missing.addIfNotAlreadyThere (id.name);   // it passed audio through where it is missing, too
            continue;
        }
        auto control = std::make_shared<PluginSlotControl>();
        control->name = id.name;
        control->bypassed.store (bypassed);
        auto hosted = std::make_shared<HostedPlugin> (std::move (instance), control, false);
        if (entry.hasProperty ("state"))
        {
            juce::MemoryBlock state;
            state.fromBase64Encoding (entry.getProperty ("state", "").toString());
            applyState (hosted.get(), state);
        }
        entries.push_back ({ std::move (hosted), pointFromId (entry.getProperty ("point", "end").toString()), (int) entries.size() });
    }
    if (entries.empty())
        return {};
    auto set = std::make_shared<PluginInsertSet> (std::move (entries));
    set->restart (rate, kBlockSize, true);
    return set;
}

std::unique_ptr<Instrument> PluginRack::createInstrument (const juce::PluginDescription& description, juce::String& error)
{
    const auto id = PluginIdentity::from (description);
    auto instance = instantiate (id, error);
    if (instance == nullptr)
        return {};
    auto control = std::make_shared<PluginSlotControl>();
    control->name = id.name;
    return std::make_unique<PluginInstrument> (std::make_shared<HostedPlugin> (std::move (instance), control, true), id);
}

std::unique_ptr<Instrument> PluginRack::instrumentFromVar (const juce::var& v)
{
    if (! v.isObject())
        return {};
    const auto id = PluginIdentity::fromVar (v);
    juce::MemoryBlock state;
    if (v.hasProperty ("state"))
        state.fromBase64Encoding (v.getProperty ("state", "").toString());
    juce::String error;
    auto control = std::make_shared<PluginSlotControl>();
    control->name = id.name;
    auto instance = instantiate (id, error);
    if (instance == nullptr)
        return std::make_unique<PluginInstrument> (std::make_shared<HostedPlugin> (nullptr, control, true), id, state);
    auto hosted = std::make_shared<HostedPlugin> (std::move (instance), control, true);
    applyState (hosted.get(), state);
    return std::make_unique<PluginInstrument> (std::move (hosted), id);
}

juce::var PluginRack::instrumentToVar (const Instrument& instrument) const
{
    const auto* plugin = dynamic_cast<const PluginInstrument*> (&instrument);
    if (plugin == nullptr)
        return {};
    auto v = plugin->identity().toVar();
    const auto state = plugin->isMissing() ? plugin->keptState() : stateOf (plugin->hosted().get());
    if (state.getSize() > 0)
        v.getDynamicObject()->setProperty ("state", state.toBase64Encoding());
    return v;
}

bool PluginRack::choosePluginInstrument (int track, const juce::PluginDescription& description, juce::String& error)
{
    if (track < 0 || track >= kMaxTracks)
        return false;
    auto instrument = createInstrument (description, error);
    if (instrument == nullptr)
        return false;
    engine.setSceneInstrument (track, engine.stateScene(), std::shared_ptr<InputProcessor> (std::move (instrument)));
    changed();
    return true;
}

juce::StringArray PluginRack::poll()
{
    juce::StringArray notices;
    const auto check = [&] (MixerStripKind kind, int index, Slot& slot)
    {
        // replay follows the live instance's parameters (the editor edits the live one)
        if (slot.replay != nullptr && slot.live->instance() != nullptr && slot.replay->instance() != nullptr)
        {
            const auto& from = slot.live->instance()->getParameters();
            const auto& to = slot.replay->instance()->getParameters();
            const auto count = std::min ({ from.size(), to.size(), kParamSyncLimit });
            slot.paramCache.resize ((size_t) count, -1.0f);
            for (int p = 0; p < count; ++p)
            {
                const auto value = from[p]->getValue();
                if (value != slot.paramCache[(size_t) p])
                {
                    slot.paramCache[(size_t) p] = value;
                    if (to[p]->getValue() != value)
                        to[p]->setValue (value);
                }
            }
        }
        slot.load = std::max (slot.live->takePeakLoad(), slot.replay != nullptr ? slot.replay->takePeakLoad() : 0.0f);
        const auto overloads = slot.live->overloadCount() + (slot.replay != nullptr ? slot.replay->overloadCount() : 0u);
        if (slot.control->faulted.load() && ! slot.reportedFault)
        {
            slot.reportedFault = true;
            notices.add (slot.id.name + " on " + stripLabel (kind, index) + " produced invalid audio and was bypassed");
        }
        if (overloads > slot.reportedOverloads)
        {
            if (slot.reportedOverloads == 0 || overloads - slot.reportedOverloads > 8)
                notices.add (slot.id.name + " on " + stripLabel (kind, index) + " is too slow for the audio buffer (overload)");
            slot.reportedOverloads = overloads;
        }
    };
    for (auto& slot : input)
        check (MixerStripKind::Input, 0, slot);
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            for (auto& slot : tracks[(size_t) t][(size_t) s])
            {
                bool seen = false;   // (shared with an earlier scene)
                for (int before = 0; before < s && ! seen; ++before)
                    for (const auto& other : tracks[(size_t) t][(size_t) before])
                        seen = seen || other.live == slot.live;
                if (! seen)
                    check (MixerStripKind::Track, t, slot);
            }
    for (int i = 0; i < kMixerBusCount; ++i)
        for (auto& slot : buses[(size_t) i])
            check (MixerStripKind::Bus, i, slot);
    for (int i = 0; i < kMixerOutputCount; ++i)
        for (auto& slot : outputs[(size_t) i])
            check (MixerStripKind::Output, i, slot);

    // plugin instruments: macros <-> the first five parameters, faults
    for (int t = 0; t < kMaxTracks; ++t)
    {
        auto* plugin = dynamic_cast<PluginInstrument*> (engine.getTrackInstrument (t));
        if (plugin == nullptr || plugin->isMissing())
            continue;
        const auto& params = plugin->hosted()->instance()->getParameters();
        for (int i = 0; i < kInstrumentMacros && i < params.size(); ++i)
        {
            auto& sent = plugin->sentMacros[(size_t) i];
            const auto macro = plugin->getMacro (i);
            const auto value = params[i]->getValue();
            if (macro != sent)
            {
                params[i]->setValueNotifyingHost (macro);   // a knob moved
                sent = macro;
            }
            else if (value != sent)
            {
                plugin->setMacro (i, value);   // the plugin's own editor moved it
                sent = plugin->getMacro (i);
            }
        }
        auto& control = plugin->hosted()->control();
        if (control.faulted.load() && ! plugin->faultReported)
            notices.add (juce::String (plugin->displayName()) + " on Track " + juce::String (t + 1)
                         + " produced invalid audio and was silenced (open its editor to switch it back on)");
        plugin->faultReported = control.faulted.load();
    }
    return notices;
}
} // namespace lm
