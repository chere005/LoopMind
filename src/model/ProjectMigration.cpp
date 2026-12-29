#include "ProjectMigration.h"

#include "engine/AmpCab.h"
#include "engine/CabIrLibrary.h"
#include "engine/MixerFx.h"
#include "engine/NamModel.h"

#include <atomic>
#include <thread>

namespace lm
{
namespace ProjectMigration
{
Fate fateOf (const Track& track, int scene, bool printed, bool automated)
{
    if (printed || ! track.replayFx || track.playbackFx)
        return Fate::MarkFinal;
    const bool moves = automated && track.replayFxChanges;
    if (! moves && ! track.hasPlugins() && fxStackIsDry (track.fxFor (scene)))
        return Fate::MarkFinal;   // the replay rack passed it through
    return Fate::Print;
}

int inputSource (const std::vector<Track>& tracks)
{
    if (! tracks.empty() && ! tracks.front().instrument)
        return 0;
    for (size_t t = 0; t < tracks.size(); ++t)
        if (! tracks[t].instrument && tracks[t].monitor)
            return (int) t;
    for (size_t t = 0; t < tracks.size(); ++t)
        if (! tracks[t].instrument)
            return (int) t;
    return -1;
}

namespace
{
constexpr int kInsertSlots = 32;   // (more than a track can have)
std::array<int, kInsertSlots> slotStates (const FxInserts& inserts)
{
    std::array<int, kInsertSlots> states {};
    for (int i = 0; i < kInsertSlots; ++i)
        states[(size_t) i] = inserts.slotState (i);
    return states;
}

/** Engine::renderPrint. A plugin that breaks down on the way switched itself off (HostedPlugin), and the
    loop would stop having it at some sample: it is rendered again without that plugin from its start, and
    `broken` names it. False when the plugin cannot be told. */
bool print (const Engine::PrintSource& source, std::vector<float>& left, std::vector<float>& right, juce::StringArray& broken)
{
    auto* inserts = source.inserts;
    if (inserts == nullptr)
        return Engine::renderPrint (source, left, right);
    for (int pass = 0; pass <= kInsertSlots; ++pass)
    {
        const auto before = slotStates (*inserts);
        if (! Engine::renderPrint (source, left, right))
            return false;
        if (! inserts->failed())
            return true;
        const auto after = slotStates (*inserts);
        bool more = false;
        for (int i = 0; i < kInsertSlots; ++i)
            if (before[(size_t) i] == 1 && after[(size_t) i] != 1)
            {
                broken.addIfNotAlreadyThere (inserts->slotName (i));
                more = true;
            }
        if (! more)
            return ! broken.isEmpty();   // whole, without the ones that failed before this pass
    }
    return false;
}

bool renderOne (Bake& bake, FxInserts* inserts, juce::StringArray& broken)
{
    if (bake.audio == nullptr || bake.audio->empty() || (*bake.audio)[0].empty())
        return false;
    try
    {
        auto& audio = *bake.audio;
        const auto length = (int64_t) audio[0].size();
        const auto layers = (float) std::max (1, bake.layers);
        Engine::PrintSource source;
        source.left = audio[0].data();
        source.right = audio.size() > 1 && (int64_t) audio[1].size() >= length ? audio[1].data() : nullptr;
        source.length = length;
        source.gain = 1.0f / layers;   // as the loop played: its layers averaged, then the rack
        source.bpm = bake.bpm;
        source.rate = bake.rate;
        source.stack = bake.stack;
        source.points = bake.points;
        source.inserts = inserts;
        std::vector<float> left, right;
        if (! print (source, left, right, broken))
            return false;
        for (const auto* channel : { &left, &right })
            for (const auto v : *channel)
                if (! std::isfinite (v))
                    return false;   // never a loop with holes in it
        if (bake.hasNotes)
        {
            MixerFxStack chain (bake.stack);
            chain.prepare (bake.rate, 512);
            bake.latency = std::max (0, chain.signalLatencySamples()) + (inserts != nullptr ? std::max (0, inserts->latencySamples()) : 0);
        }
        // the clip keeps its layer count (a later overdub averages as before): stored at the
        // level its playback gain (1 / layers) brings back to the print
        for (auto* channel : { &left, &right })
            for (auto& v : *channel)
                v *= layers;
        audio.resize (2);
        audio[0] = std::move (left);
        audio[1] = std::move (right);
        return true;
    }
    catch (const std::bad_alloc&)
    {
        return false;
    }
}
} // namespace

std::function<bool (const Bake&)>& renderFault()
{
    static std::function<bool (const Bake&)> fault;
    return fault;
}

/** The amp model and cabinet IR files `stack` plays that are not on this computer. Calling thread. */
juce::StringArray missingModels (const FxStackConfig& stack, double rate)
{
    juce::StringArray missing;
    for (const auto& slot : stack)
    {
        if (slot.bypassed)
            continue;
        if (slot.type == FxType::Amp && (int) std::lround (slot.values[AmpParam::Voicing]) == kNamVoicing)
        {
            NamLibrary::instance().scan();   // cheap when nothing changed
            if (NamLibrary::instance().find ((uint32_t) std::lround (slot.values[AmpParam::Model])) == nullptr)
                missing.addIfNotAlreadyThere ("amp model (NAM file)");
        }
        if (slot.type == FxType::Cab)
        {
            const bool main = (int) std::lround (slot.values[CabParam::Cabinet]) == kUserIrCabinet;
            const bool right = slot.values[CabParam::Stereo] > 0.0f
                               && (int) std::lround (slot.values[CabParam::RightCabinet]) == kUserIrCabinet;
            if (! main && ! right)
                continue;
            CabIrLibrary::instance().prepareRate (rate);
            if (CabIrLibrary::instance().find ((uint32_t) std::lround (slot.values[CabParam::UserIr]), rate) == nullptr)
                missing.addIfNotAlreadyThere ("cabinet IR");
        }
    }
    return missing;
}

void render (std::vector<Bake>& bakes, juce::StringArray& notes)
{
    // 0. an amp model or a cabinet IR that is not on this computer: the loop is rendered as
    //    LoopMind 4 would play it here (without it), and the user is told
    for (auto& bake : bakes)
    {
        auto missing = missingModels (bake.stack, bake.rate);
        for (const auto& point : bake.points)   // its recorded effect changes
        {
            const auto count = std::clamp (point.state.count, 0, kMaxFxSlots);
            missing.mergeArray (missingModels ({ point.state.slots.begin(), point.state.slots.begin() + count }, bake.rate));
        }
        for (const auto& what : missing)
        {
            bake.missing.addIfNotAlreadyThere ("the " + what);
            notes.addIfNotAlreadyThere ("Track " + juce::String (bake.track + 1) + ": its " + what
                                        + " is not on this computer, so its loops were rendered without it");
        }
    }

    // The model and IR libraries load here, once, on the calling thread: the racks the worker
    // threads prepare below then find everything loaded.
    if (! bakes.empty())
        NamLibrary::instance().scan();
    for (const auto& bake : bakes)
    {
        CabIrLibrary::instance().prepareBuiltIns (bake.rate);   // cheap after the first call for a rate
        CabIrLibrary::instance().prepareRate (bake.rate);
    }

    // 1. loops with plugins: here, one after another, each through instances of its own
    std::vector<Bake*> plain;
    for (auto& bake : bakes)
    {
        if (! bake.plugins.isArray() || bake.plugins.size() == 0)
        {
            plain.push_back (&bake);
            continue;
        }
        std::shared_ptr<FxInserts> inserts;
        juce::StringArray missing;
        if (const auto& offline = ProjectIO::pluginHooks().offline)
            inserts = offline (bake.plugins, bake.rate, missing);
        else
            missing.add ("its plugins");
        juce::StringArray broken;
        bake.done = renderOne (bake, inserts.get(), broken);
        for (const auto& name : broken)
            missing.addIfNotAlreadyThere ("a working " + name);
        bake.missing.mergeArray (missing);
        for (const auto& name : missing)
            notes.addIfNotAlreadyThere ("Track " + juce::String (bake.track + 1) + ": " + name
                                        + " is not available here, so its loops were rendered without it");
    }

    // 2. the others on worker threads (the DSP is offline: any thread)
    if (! plain.empty())
    {
        std::atomic<size_t> next { 0 };
        const auto work = [&]
        {
            for (auto i = next.fetch_add (1); i < plain.size(); i = next.fetch_add (1))
            {
                juce::StringArray none;
                plain[i]->done = renderOne (*plain[i], nullptr, none);
            }
        };
        const auto workers = std::min<size_t> ({ plain.size(), (size_t) std::max (1u, std::thread::hardware_concurrency()), (size_t) 8 });
        std::vector<std::thread> threads;
        try
        {
            for (size_t i = 1; i < workers; ++i)
                threads.emplace_back (work);
        }
        catch (const std::system_error&)
        {
            // no more threads: this one does the rest
        }
        work();
        for (auto& thread : threads)
            thread.join();
    }

    if (const auto& fault = renderFault())
        for (auto& bake : bakes)
            if (fault (bake))
                bake.done = false;
}

bool playedOn (const MidiClip& clip, const juce::String& plugin)
{
    // (an overdub on the same plugin with its knobs moved names it twice: MidiTakes::loopClip)
    // Up to 6.5 a take read the name's bytes as single characters.
    const juce::String asBytes (juce::CharPointer_ASCII (plugin.toRawUTF8()));
    const auto names = [&clip] (const juce::String& name)
    { return clip.instrumentName == name || clip.instrumentName == name + " and " + name; };
    return plugin.isNotEmpty() && clip.instrument.isEmpty() && (names (plugin) || names (asBytes));
}

void alignNotes (MidiClip& clip, const Instrument* now, bool older, const Track* was, int printLatency)
{
    int64_t later = printLatency;
    if (older || clip.early)
    {
        if (now != nullptr && now->isPlugin() && playedOn (clip, juce::String::fromUTF8 (now->displayName())))
        {
            later += std::max (0, now->latencySamples());
            clip.early = false;
        }
        else if (older)
            clip.early = was != nullptr && playedOn (clip, was->pluginInstrument);
    }
    clip.shift (later);
}

/** "Track 1, scene 2; Track 3, scene 1" */
static juce::String placesOf (const std::vector<std::pair<int, int>>& loops)
{
    juce::StringArray places;
    for (const auto& [track, scene] : loops)
        places.add ("Track " + juce::String (track + 1) + ", scene " + juce::String (scene + 1));
    return places.joinIntoString ("; ");
}

juce::String missingMessage (const ProjectInfo& info)
{
    const auto& all = info.convertedWithout;
    if (all.empty())
        return {};
    juce::String text;
    for (const auto& entry : all)
        text << (text.isEmpty() ? "" : "\n\n") << "These loops were converted without " << entry.piece << ": "
             << placesOf (entry.loops) << ".";
    return text + (all.size() == 1 ? " " : "\n\n") + "The original project is unchanged. Open it on a computer that has "
           + (all.size() == 1 ? all.front().piece : juce::String ("them")) + " to convert them fully.";
}

juce::String openMessage (const ProjectInfo& info)
{
    juce::StringArray parts;
    if (! info.unconverted.empty())
        parts.add ("These loops could not be converted and are not in the grid: " + placesOf (info.unconverted)
                   + ". They stay in the project and are converted when it is opened again.");
    if (! info.unplaced.empty())
        parts.add ("These loops have no free cell on their track and are not in the grid: " + placesOf (info.unplaced)
                   + ". They stay in the project. Clear a cell on that track, or add the track if it is gone, then save the project and open it again.");
    if (! info.relocated.empty())
    {
        juce::StringArray moves;
        for (const auto& loop : info.relocated)
            moves.add (placesOf ({ { loop.track, loop.scene } }) + " (now in scene " + juce::String (loop.now + 1) + ")");
        parts.add ("These loops could not be loaded before, and their cell is taken or gone. They are in a free cell now: "
                   + moves.joinIntoString ("; ") + ".");
    }
    if (! info.flattenedStacks.empty())
        parts.add ("These loop stacks are one loop each now: " + placesOf (info.flattenedStacks)
                   + ". Their separate layers stay in the original project.");
    if (const auto missing = missingMessage (info); missing.isNotEmpty())
        parts.add (missing);
    return parts.joinIntoString ("\n\n");
}
} // namespace ProjectMigration
} // namespace lm
