// User plugin hosting (src/plugins): scanning, insert points, state, missing plugins,
// latency compensation, the output guard, real-time safety and plugin instruments.
// Everything runs on a fake in-process plugin format ("LoopMindFake": *.fakeplugin text
// files), so no VST3 / AU has to be installed.

#include "TestRig.h"
#include "plugins/PluginRack.h"
#include "plugins/PluginScanner.h"
#include "midi/MidiDevices.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/MidiTakes.h"
#include "model/ProjectMigration.h"
#include "model/SceneState.h"

#include <cmath>
#include <cstdlib>
#include <limits>

namespace lmtest
{
namespace
{
constexpr const char* kCategory = "Plugins";
constexpr const char* kFakeFormat = "LoopMindFake";

std::atomic<int> scanCalls { 0 };
std::atomic<int> notesReceived { 0 };
bool scanChild = false;   // LoopMindTests --plugin-scan (the out-of-process scanner's child)

struct FakeSpec
{
    juce::String name = "Fake", mode = "gain", scan = "ok";
    bool instrument = false;
    int latency = 0;
    float amount = 0.0f;
};

FakeSpec readSpec (const juce::File& file)
{
    FakeSpec spec;
    spec.name = file.getFileNameWithoutExtension();
    for (const auto& line : juce::StringArray::fromLines (file.loadFileAsString()))
    {
        const auto key = line.upToFirstOccurrenceOf ("=", false, false).trim();
        const auto value = line.fromFirstOccurrenceOf ("=", false, false).trim();
        if (key == "name") spec.name = value;
        else if (key == "mode") spec.mode = value;
        else if (key == "scan") spec.scan = value;
        else if (key == "instrument") spec.instrument = value.getIntValue() != 0;
        else if (key == "latency") spec.latency = value.getIntValue();
        else if (key == "amount") spec.amount = value.getFloatValue();
    }
    return spec;
}

void describe (const FakeSpec& spec, const juce::String& file, juce::PluginDescription& d)
{
    d.name = spec.name;
    d.descriptiveName = spec.name;
    d.pluginFormatName = kFakeFormat;
    d.category = spec.instrument ? "Instrument" : "Effect";
    d.manufacturerName = "LoopMind Tests";
    d.version = "1.0";
    d.fileOrIdentifier = file;
    d.lastFileModTime = juce::File (file).getLastModificationTime();
    d.uniqueId = d.deprecatedUid = spec.name.hashCode();
    d.isInstrument = spec.instrument;
    d.numInputChannels = spec.instrument ? 0 : 2;
    d.numOutputChannels = 2;
}

struct FakeParam final : juce::HostedAudioProcessorParameter
{
    FakeParam (juce::String i, juce::String n, float initial) : id (std::move (i)), label (std::move (n)), value (initial), initialValue (initial) {}
    float getValue() const override { return value.load(); }
    void setValue (float v) override { value.store (v); }
    float getDefaultValue() const override { return initialValue; }
    juce::String getName (int maximumLength) const override { return label.substring (0, maximumLength); }
    juce::String getLabel() const override { return {}; }
    float getValueForText (const juce::String& text) const override { return text.getFloatValue(); }
    juce::String getParameterID() const override { return id; }

    juce::String id, label;
    std::atomic<float> value;
    float initialValue;
};

/** A well-behaved plugin (no allocation, no locks in processBlock) with test behaviours:
    mode gain (gain parameter only), mul / add (amount), nan (NaN from sample `amount` on),
    slow (spins `amount` ms per block), drift (each note turns its tone up, and its level with it);
    `latency` samples of real delay; an instrument
    outputs its last note-on velocity as DC until the note-off. */
class FakePlugin final : public juce::AudioPluginInstance
{
public:
    FakePlugin (FakeSpec s, juce::String file)
        : juce::AudioPluginInstance (s.instrument
                                         ? BusesProperties().withOutput ("Out", juce::AudioChannelSet::stereo())
                                         : BusesProperties().withInput ("In", juce::AudioChannelSet::stereo())
                                                            .withOutput ("Out", juce::AudioChannelSet::stereo())),
          spec (std::move (s)), fileName (std::move (file))
    {
        auto g = std::make_unique<FakeParam> ("gain", "Gain", 0.5f);
        gain = g.get();
        addHostedParameter (std::move (g));
        auto t = std::make_unique<FakeParam> ("tone", "Tone", 0.25f);
        tone = t.get();
        addHostedParameter (std::move (t));
    }

    const juce::String getName() const override { return spec.name; }
    void fillInPluginDescription (juce::PluginDescription& d) const override { describe (spec, fileName, d); }

    void prepareToPlay (double rate, int) override
    {
        ring.assign (2, std::vector<float> ((size_t) spec.latency + 1, 0.0f));
        writePos = 0;
        processed = 0;
        setLatencySamples (spec.latency);
        preparedRate = rate;
        preparedOffline = isNonRealtime();
        preparedTempo = hostTempo();
        firstTempo = 0.0;
        ++prepares;
    }
    void releaseResources() override {}

    void processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi) override
    {
        const auto n = buffer.getNumSamples();
        if (firstTempo == 0.0)
            firstTempo = hostTempo();
        if (spec.instrument)
        {
            for (const auto event : midi)
            {
                const auto message = event.getMessage();
                if (message.isNoteOn())
                {
                    notesReceived.fetch_add (1);
                    level = message.getFloatVelocity();
                    if (spec.mode == "drift")
                    {
                        tone->setValue (std::min (1.0f, tone->getValue() + 0.1f));
                        level *= tone->getValue();
                    }
                }
                else if (message.isNoteOff())
                    level = 0.0f;
            }
            for (int c = 0; c < buffer.getNumChannels(); ++c)
                std::fill_n (buffer.getWritePointer (c), n, level * gain->getValue() * 2.0f);
            return;
        }
        if (spec.mode == "slow")
        {
            const auto start = juce::Time::getMillisecondCounterHiRes();
            while (juce::Time::getMillisecondCounterHiRes() - start < (double) spec.amount) {}
        }
        const auto g = gain->getValue() * 2.0f;
        const auto size = spec.latency + 1;
        for (int c = 0; c < std::min (2, buffer.getNumChannels()); ++c)
        {
            auto* data = buffer.getWritePointer (c);
            auto& line = ring[(size_t) c];
            auto w = writePos;
            for (int i = 0; i < n; ++i)
            {
                auto x = data[i];
                if (spec.mode == "mul") x *= spec.amount;
                else if (spec.mode == "add") x += spec.amount;
                else if (spec.mode == "nan" && processed + i >= (int64_t) spec.amount) x = std::numeric_limits<float>::quiet_NaN();
                line[(size_t) w] = x;
                auto r = w - spec.latency;
                if (r < 0) r += size;
                data[i] = line[(size_t) r] * g;
                if (++w == size) w = 0;
            }
        }
        writePos = (writePos + n) % size;
        processed += n;
    }

    double getTailLengthSeconds() const override { return 0.0; }
    bool acceptsMidi() const override { return spec.instrument; }
    bool producesMidi() const override { return false; }
    juce::AudioProcessorEditor* createEditor() override { return nullptr; }
    bool hasEditor() const override { return false; }
    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock& dest) override
    {
        juce::MemoryOutputStream out (dest, false);
        out.writeFloat (gain->getValue());
        out.writeFloat (tone->getValue());
    }
    void setStateInformation (const void* data, int size) override
    {
        juce::MemoryInputStream in (data, (size_t) size, false);
        gain->setValue (in.readFloat());
        tone->setValue (in.readFloat());
    }

    FakeSpec spec;
    juce::String fileName;
    FakeParam* gain = nullptr;
    FakeParam* tone = nullptr;
    std::vector<std::vector<float>> ring;
    int writePos = 0;
    int64_t processed = 0;
    float level = 0.0f;
    double preparedRate = 0.0;
    int prepares = 0;
    double hostTempo() const
    {
        const auto at = getPlayHead() != nullptr ? getPlayHead()->getPosition() : juce::Optional<juce::AudioPlayHead::PositionInfo>();
        return at.hasValue() ? at->getBpm().orFallback (0.0) : 0.0;
    }
    bool preparedOffline = false;
    double preparedTempo = 0.0, firstTempo = 0.0;   // the host's while it was prepared, and in its first block
};

class FakeFormat final : public juce::AudioPluginFormat
{
public:
    juce::String getName() const override { return kFakeFormat; }

    void findAllTypesForFile (juce::OwnedArray<juce::PluginDescription>& results, const juce::String& fileOrId) override
    {
        scanCalls.fetch_add (1);
        const juce::File file (fileOrId);
        const auto spec = readSpec (file);
        if (spec.scan != "ok")
        {
            if (! scanChild)
                return;
            if (spec.scan == "crash")
                std::_Exit (3);   // what a plugin crashing the scanner looks like from outside
            juce::Thread::sleep (60000);   // hangs
        }
        auto* d = new juce::PluginDescription();
        describe (spec, file.getFullPathName(), *d);
        results.add (d);
    }

    bool fileMightContainThisPluginType (const juce::String& f) override { return juce::File (f).hasFileExtension ("fakeplugin"); }
    juce::String getNameOfPluginFromIdentifier (const juce::String& f) override { return juce::File (f).getFileNameWithoutExtension(); }
    bool pluginNeedsRescanning (const juce::PluginDescription&) override { return false; }
    bool doesPluginStillExist (const juce::PluginDescription& d) override { return juce::File (d.fileOrIdentifier).existsAsFile(); }
    bool canScanForPlugins() const override { return true; }
    bool isTrivialToScan() const override { return false; }
    juce::StringArray searchPathsForPlugins (const juce::FileSearchPath& path, bool recursive, bool) override
    {
        juce::StringArray files;
        for (int i = 0; i < path.getNumPaths(); ++i)
            for (const auto& f : path[i].findChildFiles (juce::File::findFiles, recursive, "*.fakeplugin"))
                files.add (f.getFullPathName());
        files.sort (true);
        return files;
    }
    juce::FileSearchPath getDefaultLocationsToSearch() override { return {}; }
    bool requiresUnblockedMessageThreadDuringCreation (const juce::PluginDescription&) const override { return false; }

protected:
    void createPluginInstance (const juce::PluginDescription& d, double, int, PluginCreationCallback callback) override
    {
        const juce::File file (d.fileOrIdentifier);
        if (! file.existsAsFile())
            return callback (nullptr, d.name + " is not installed");
        callback (std::make_unique<FakePlugin> (readSpec (file), file.getFullPathName()), {});
    }
};

/** A temp folder of fake plugins, a format manager and a catalog over it. */
struct Fixture
{
    Fixture()
    {
        dir.createDirectory();
        formats.addFormat (std::make_unique<FakeFormat>());
        catalog.setStorage (dir.getChildFile ("plugins.xml"));
        catalog.setUserFolders ({ dir.getFullPathName() });
    }
    ~Fixture() { dir.deleteRecursively(); }

    juce::File add (const juce::String& name, const juce::String& text = {})
    {
        auto file = dir.getChildFile (name + ".fakeplugin");
        file.replaceWithText ("name=" + name + "\n" + text);
        return file;
    }
    void scan (bool full = false)
    {
        PluginScanner::Options options;
        options.outOfProcess = false;
        PluginScanner scanner (formats, catalog, options);
        scanner.scanNow (full);
    }
    juce::PluginDescription find (const juce::String& name) const
    {
        for (const auto& d : catalog.getTypes())
            if (d.name == name)
                return d;
        return {};
    }
    /** Adds, scans and returns one plugin. */
    juce::PluginDescription plugin (const juce::String& name, const juce::String& text = {})
    {
        add (name, text);
        scan();
        return find (name);
    }
    std::shared_ptr<HostedPlugin> host (const juce::String& name, const juce::String& text = {}, bool instrument = false)
    {
        juce::String error;
        auto instance = formats.createPluginInstance (plugin (name, text), 48000.0, 512, error);
        return std::make_shared<HostedPlugin> (std::move (instance), std::make_shared<PluginSlotControl>(), instrument);
    }

    juce::File dir = juce::File::getSpecialLocation (juce::File::tempDirectory)
                         .getChildFile ("LoopMindPluginTests_" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
    juce::AudioPluginFormatManager formats;
    PluginCatalog catalog;
};

FakePlugin* fakeOf (const std::shared_ptr<HostedPlugin>& p)
{
    return p != nullptr ? dynamic_cast<FakePlugin*> (p->instance()) : nullptr;
}

FakePlugin* fakeOf (const PluginInsertSet* set, size_t entry)
{
    return set != nullptr && entry < set->getEntries().size() ? fakeOf (set->getEntries()[entry].plugin) : nullptr;
}

std::vector<float> runBlock (FxInsertTap& tap, InputProcessor& chain, float value, int n)
{
    std::vector<float> left ((size_t) n, value), right ((size_t) n, value);
    float* channels[] { left.data(), right.data() };
    chain.processWithInserts (channels, 2, n, &tap);
    return left;
}

/** Records the signal at each insert point. */
struct TapRecorder final : FxInsertTap
{
    void processPoint (int point, float* const* channels, int, int numSamples) noexcept override
    {
        order.push_back (point);
        seen[(size_t) point].assign (channels[0], channels[0] + numSamples);
    }
    std::vector<int> order;
    std::array<std::vector<float>, kInsertPointCount> seen;
};

float rmsDifference (const std::vector<float>& a, const std::vector<float>& b)
{
    double sum = 0.0;
    for (size_t i = 0; i < std::min (a.size(), b.size()); ++i)
        sum += (double) (a[i] - b[i]) * (a[i] - b[i]);
    return (float) std::sqrt (sum / (double) std::max<size_t> (1, a.size()));
}

FxStackConfig allOff()
{
    auto chain = trackChain();
    for (auto& slot : chain)
        slot.bypassed = true;
    return chain;
}
} // namespace

/** LoopMindTests --plugin-scan <format> <file> <result>: the scanner's child process. */
int runFakePluginScanChild (int argc, char* argv[])
{
    scanChild = true;
    juce::AudioPluginFormatManager formats;
    formats.addFormat (std::make_unique<FakeFormat>());
    juce::StringArray args;
    for (int i = 2; i < argc; ++i)
        args.add (juce::String::fromUTF8 (argv[i]));
    return PluginScanner::runChild (formats, args);
}

//==============================================================================
class PluginScanTest : public juce::UnitTest
{
public:
    PluginScanTest() : juce::UnitTest ("PluginScan", kCategory) {}

    void runTest() override
    {
        beginTest ("scan finds effects and instruments; the startup scan skips unchanged files");
        {
            Fixture fx;
            const auto crunch = fx.add ("Crunch");
            fx.add ("Keys", "instrument=1");
            scanCalls = 0;
            fx.scan();
            expectEquals (fx.catalog.getTypes().size(), 2);
            expectEquals (fx.catalog.getEffects().size(), 1);
            expectEquals (fx.catalog.getInstruments().size(), 1);
            expectEquals (scanCalls.load(), 2);
            fx.scan();
            expectEquals (scanCalls.load(), 2);   // incremental: nothing new
            crunch.setLastModificationTime (juce::Time::getCurrentTime() + juce::RelativeTime::minutes (5));
            fx.scan();
            expectEquals (scanCalls.load(), 3);   // only the changed file
            fx.scan (true);
            expectEquals (scanCalls.load(), 5);   // Rescan: everything

            crunch.deleteFile();
            fx.scan();
            expectEquals (fx.catalog.getTypes().size(), 1);   // gone files leave the list

            expect (fx.catalog.save());
            PluginCatalog reloaded (fx.dir.getChildFile ("plugins.xml"));
            expect (reloaded.load());
            expectEquals (reloaded.getTypes().size(), 1);
            expectEquals (reloaded.getTypes()[0].name, juce::String ("Keys"));
            expect (reloaded.getUserFolders().contains (fx.dir.getFullPathName()));
        }

        beginTest ("out of process: a crashing or hanging plugin is blacklisted, retry rescans it");
        {
            Fixture fx;
            fx.add ("Clean");
            const auto boom = fx.add ("Boom", "scan=crash");
            fx.add ("Stuck", "scan=hang");
            PluginScanner::Options options;
            options.outOfProcess = true;
            options.timeoutMs = 4000;
            PluginScanner scanner (fx.formats, fx.catalog, options);
            scanner.scanNow (true);

            expectEquals (fx.catalog.getTypes().size(), 1);
            expectEquals (fx.find ("Clean").name, juce::String ("Clean"));
            const auto blocked = fx.catalog.getBlacklist();
            expectEquals (blocked.size(), 2);
            for (const auto& b : blocked)
            {
                if (b.file == boom.getFullPathName())
                    expect (b.reason.startsWith ("Crashed"), b.reason);
                else
                    expect (b.reason.startsWith ("Timed out"), b.reason);
            }
            // blacklisted files are not tried again by the startup scan
            scanner.scanNow (false);
            expectEquals (fx.catalog.getBlacklist().size(), 2);

            // the user fixed it and pressed Retry
            boom.replaceWithText ("name=Boom\n");
            fx.catalog.unblacklist (boom.getFullPathName());
            scanner.scanNow (false);
            expectEquals (fx.find ("Boom").name, juce::String ("Boom"));
            expectEquals (fx.catalog.getBlacklist().size(), 1);
        }
    }
};

//==============================================================================
class PluginInsertOrderTest : public juce::UnitTest
{
public:
    PluginInsertOrderTest() : juce::UnitTest ("PluginInsertOrder", kCategory) {}

    void runTest() override
    {
        beginTest ("each insert point runs at its place in the track chain");
        {
            TapRecorder tap;
            const auto run = [&] (FxStackConfig config)
            {
                MixerFxStack stack (config);
                stack.prepare (48000.0, 512);
                std::vector<float> left (512), right (512);
                for (int block = 0; block < 8; ++block)
                {
                    for (int i = 0; i < 512; ++i)
                        left[(size_t) i] = right[(size_t) i] = 0.4f * std::sin (0.07f * (float) (block * 512 + i));
                    const auto input = left;
                    float* channels[] { left.data(), right.data() };
                    tap.order.clear();
                    stack.processWithInserts (channels, 2, 512, &tap);
                    if (block == 7)
                        return input;
                }
                return std::vector<float>();
            };

            auto chain = allOff();
            auto input = run (chain);
            expect (tap.order == std::vector<int> ({ 0, 1, 2 }));
            for (int p = 0; p < kInsertPointCount; ++p)
                expectLessThan (rmsDifference (tap.seen[(size_t) p], input), 1.0e-4f);

            chain = allOff();
            chain[(size_t) TrackSlot::Drive1].bypassed = false;   // between pre-amp and post-cab
            input = run (chain);
            expectLessThan (rmsDifference (tap.seen[0], input), 1.0e-4f);
            expectGreaterThan (rmsDifference (tap.seen[1], input), 0.01f);

            chain = allOff();
            chain[(size_t) TrackSlot::Tremolo].bypassed = false;   // between post-cab and the end
            input = run (chain);
            expectLessThan (rmsDifference (tap.seen[1], input), 1.0e-4f);
            expectGreaterThan (rmsDifference (tap.seen[2], input), 0.01f);

            chain = allOff();
            chain[(size_t) TrackSlot::Compressor].bypassed = false;   // before pre-amp
            chain[(size_t) TrackSlot::Compressor].values[0] = -40.0f;
            input = run (chain);
            expectGreaterThan (rmsDifference (tap.seen[0], input), 0.001f);
        }

        beginTest ("plugins run in insert-point order, whatever order they were added in");
        {
            Fixture fx;
            std::vector<PluginInsertSet::Entry> entries {
                { fx.host ("Triple", "mode=mul\namount=3"), InsertPoint::End, 0 },
                { fx.host ("Double", "mode=mul\namount=2"), InsertPoint::PreAmp, 1 },
                { fx.host ("PlusOne", "mode=add\namount=1"), InsertPoint::PostCab, 2 } };
            PluginInsertSet set (std::move (entries));
            set.prepare (48000.0, 512);
            MixerFxStack stack (allOff());
            stack.prepare (48000.0, 512);
            const auto out = runBlock (set, stack, 0.25f, 300);
            expectWithinAbsoluteError (out[299], (0.25f * 2.0f + 1.0f) * 3.0f, 1.0e-4f);
            // a bus / output (no fixed points): all of them, in point order
            std::vector<float> left (64, 0.25f), right (64, 0.25f);
            float* channels[] { left.data(), right.data() };
            set.process (channels, 2, 64);
            expectWithinAbsoluteError (left[63], 4.5f, 1.0e-4f);
        }

        beginTest ("the rack moves a slot between points");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Double", "mode=mul\namount=2"), InsertPoint::End, error), error);
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("PlusOne", "mode=add\namount=1"), InsertPoint::PreAmp, error), error);
            auto* live = dynamic_cast<PluginInsertSet*> (r.engine->getTrackInserts (0));
            expect (live != nullptr && live->getEntries()[0].point == InsertPoint::PreAmp);
            rack.setInsertPoint (MixerStripKind::Track, 0, 1, InsertPoint::End);
            live = dynamic_cast<PluginInsertSet*> (r.engine->getTrackInserts (0));
            expect (live->getEntries()[0].slot == 0 && live->getEntries()[1].slot == 1);
            expect (rack.slot (MixerStripKind::Track, 0, 1).point == InsertPoint::End);
            expect (r.engine->getReplayInserts (0) != nullptr);
            // a bus and an output take plugins too (always at the end)
            expect (rack.addPlugin (MixerStripKind::Bus, 2, fx.plugin ("Double"), InsertPoint::PreAmp, error), error);
            expect (rack.slot (MixerStripKind::Bus, 2, 0).point == InsertPoint::End);
            expect (rack.addPlugin (MixerStripKind::Output, 0, fx.plugin ("Double"), InsertPoint::End, error), error);
            expect (r.engine->getBusInserts (2) != nullptr && r.engine->getOutputInserts (0) != nullptr);
            for (int i = 0; i < 2; ++i)
                expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Double"), InsertPoint::End, error), error);
            expect (! rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Double"), InsertPoint::End, error));
            expectEquals (rack.slotCount (MixerStripKind::Track, 0), PluginRack::kMaxSlots);
            rack.removePlugin (MixerStripKind::Track, 0, 0);
            expectEquals (rack.slotCount (MixerStripKind::Track, 0), 3);
            expectEquals (rack.slot (MixerStripKind::Track, 0, 0).name, juce::String ("PlusOne"));
        }
    }
};

//==============================================================================
class PluginStateTest : public juce::UnitTest
{
public:
    PluginStateTest() : juce::UnitTest ("PluginState", kCategory) {}

    void runTest() override
    {
        beginTest ("a slot's identity, state, point, bypass and FBV switch survive JSON");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            juce::String error;
            // an instrument track's plugins: a live and a replay instance, no board switch
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Crunch"), InsertPoint::PostCab, error), error);
            rack.editorPlugin (MixerStripKind::Track, 0, 0)->instance()->getParameters()[0]->setValue (0.8f);
            rack.setBypassed (MixerStripKind::Track, 0, 0, true);

            const auto json = juce::JSON::toString (rack.toVar (MixerStripKind::Track, 0));
            expect (json.contains ("\"state\"") && json.contains ("postCab"));
            rack.fromVar (MixerStripKind::Track, 1, juce::JSON::parse (json));
            const auto view = rack.slot (MixerStripKind::Track, 1, 0);
            expectEquals (view.name, juce::String ("Crunch"));
            expect (view.point == InsertPoint::PostCab && view.bypassed && ! view.missing);
            expectEquals (view.boardSwitch, -1);
            const auto* live = dynamic_cast<PluginInsertSet*> (r.engine->getTrackInserts (1));
            const auto* replay = dynamic_cast<PluginInsertSet*> (r.engine->getReplayInserts (1));
            expectWithinAbsoluteError (fakeOf (live, 0)->gain->getValue(), 0.8f, 1.0e-6f);
            expectWithinAbsoluteError (fakeOf (replay, 0)->gain->getValue(), 0.8f, 1.0e-6f);

            // the input chain's plugins: one instance (loops are recorded through it), its insert
            // point and its board switch
            expect (rack.addPlugin (MixerStripKind::Input, 0, fx.plugin ("Crunch"), InsertPoint::PreAmp, error), error);
            rack.editorPlugin (MixerStripKind::Input, 0, 0)->instance()->getParameters()[0]->setValue (0.7f);
            rack.setBoardSwitch (0, PluginInsertSet::switchCode (Engine::kFirstEffectsBank + 1, 1));
            rack.setBypassed (MixerStripKind::Input, 0, 0, true);
            const auto inputJson = juce::JSON::toString (rack.toVar (MixerStripKind::Input, 0));
            expect (inputJson.contains ("preAmp") && inputJson.contains ("\"switch\""));
            rack.removePlugin (MixerStripKind::Input, 0, 0);
            expectEquals (rack.slotCount (MixerStripKind::Input, 0), 0);
            expect (r.engine->getInputInserts() == nullptr);
            rack.fromVar (MixerStripKind::Input, 0, juce::JSON::parse (inputJson));
            const auto inputView = rack.slot (MixerStripKind::Input, 0, 0);
            expectEquals (inputView.name, juce::String ("Crunch"));
            expect (inputView.point == InsertPoint::PreAmp && inputView.bypassed && ! inputView.missing);
            expectEquals (inputView.boardSwitch, 5);
            auto* set = r.engine->getInputInserts();
            expect (set != nullptr);
            expectWithinAbsoluteError (fakeOf (dynamic_cast<PluginInsertSet*> (set), 0)->gain->getValue(), 0.7f, 1.0e-6f);
            // a track's saved slot never takes a board switch, even from a 4.x file
            rack.fromVar (MixerStripKind::Track, 2, juce::JSON::parse (inputJson));
            expectEquals (rack.slot (MixerStripKind::Track, 2, 0).boardSwitch, -1);
            rack.removePlugin (MixerStripKind::Track, 2, 0);

            beginTest ("the FBV switch flips the input chain's slot");
            expectEquals (set->boardSwitchState (Engine::kFirstEffectsBank + 1, 1), 0);
            expectEquals (set->toggleBoardSwitch (Engine::kFirstEffectsBank + 1, 1), 0);
            expectEquals (set->boardSwitchState (Engine::kFirstEffectsBank + 1, 1), 1);
            expectEquals (set->boardSwitchName (Engine::kFirstEffectsBank + 1, 1), juce::String ("Crunch"));
            expectEquals (set->toggleBoardSwitch (Engine::kFirstEffectsBank, 0), -1);
            expectEquals (r.engine->getTrackInserts (1)->boardSwitchState (Engine::kFirstEffectsBank + 1, 1), -1);

            beginTest ("a board switch assigned Plugin 1 flips that insert on the input chain, whatever track is selected");
            expectEquals (set->slotState (0), 1);
            expectEquals (set->slotName (0), juce::String ("Crunch"));
            expectEquals (set->slotState (3), -1);
            expectEquals (set->toggleSlot (3), -1);
            const auto trackSlotBefore = r.engine->getTrackInserts (1)->slotState (0);
            r.post (Command::Type::Select, 1, 0);   // the track with plugins of its own is selected
            r.block (1);
            r.engine->setBoardMode (BoardMode::Pedalboard);
            r.engine->setStompAssignment (BoardMode::Pedalboard, BoardSlot::B, BoardStomps::kPluginBase);
            {
                juce::MidiBuffer pressB;
                pressB.addEvent (juce::MidiMessage::controllerEvent (1, 29, 127), 0);
                r.block (1, &pressB);
                juce::MidiBuffer releaseB;
                releaseB.addEvent (juce::MidiMessage::controllerEvent (1, 29, 0), 0);
                r.block (1, &releaseB);
            }
            expectEquals (set->slotState (0), 0);
            expectEquals (r.engine->getTrackInserts (1)->slotState (0), trackSlotBefore);   // not the track's
            expectEquals (r.engine->getReplayInserts (1)->slotState (0), trackSlotBefore);
            ProjectInfo info;
            BoardController board (*r.engine, info, fx.dir.getChildFile ("presets"));
            int edits = 0;
            bool reported = false;
            board.onFxChanged = [&] { ++edits; };
            board.onPluginSwitched = [&] (const Engine::UiRequest& switched)
            {
                reported = switched.instance == 0 && switched.done && switched.bypassed;
            };
            board.update();
            expect (reported, "the message thread hears which plugin went off");
            expectEquals (edits, 1, "the FBV bypass change belongs in project history");
            board.toggleStomp (BoardStomps::kPluginBase + 3);
            expectEquals (edits, 1, "an empty insert leaves the project alone");
            r.engine->setBoardMode (BoardMode::Loop);

            beginTest ("edits in the editor follow to loop playback");
            rack.editorPlugin (MixerStripKind::Track, 1, 0)->instance()->getParameters()[1]->setValue (0.6f);
            rack.poll();
            expectWithinAbsoluteError (fakeOf (replay, 0)->tone->getValue(), 0.6f, 1.0e-6f);

            beginTest ("user FX presets carry the input chain's plugins");
            const auto preset = FxPresets::fromJson (FxPresets::toJson ("With plugin", trackChain(),
                                                                        FxPresets::pluginHooks().capture()));
            expect (preset.has_value() && preset->plugins.isArray());
            expectEquals (FxPresets::pluginHooks().count(), 1);
            rack.removePlugin (MixerStripKind::Input, 0, 0);
            expectEquals (FxPresets::pluginHooks().count(), 0);
            FxPresets::applyPreset (*r.engine, info, *preset);
            expectEquals (rack.slot (MixerStripKind::Input, 0, 0).name, juce::String ("Crunch"));
            expectEquals (rack.slotCount (MixerStripKind::Track, 3), 0);   // never a track
            const auto factory = FxPresets::factory().front();
            FxPresets::applyPreset (*r.engine, info, factory);
            expectEquals (rack.slotCount (MixerStripKind::Input, 0), 1);   // no plugins in it: left alone

            beginTest ("a plugin instrument round-trips through the instrument-track JSON");
            auto instrument = rack.createInstrument (fx.plugin ("Keys", "instrument=1"), error);
            expect (instrument != nullptr, error);
            dynamic_cast<PluginInstrument&> (*instrument).hosted()->instance()->getParameters()[0]->setValue (0.3f);
            r.engine->setTrackInstrument (4, std::move (instrument));
            const auto saved = InstrumentTracks::toVar (*r.engine, info, 4);
            expect (saved.getProperty ("plugin", {}).isObject());
            InstrumentTracks::fromVar (*r.engine, info, 5, juce::JSON::parse (juce::JSON::toString (saved)));
            auto* copy = dynamic_cast<PluginInstrument*> (r.engine->getTrackInstrument (5));
            expect (copy != nullptr && ! copy->isMissing());
            expectEquals (juce::String (copy->displayName()), juce::String ("Keys"));
            expectEquals (InstrumentTracks::describe (*r.engine, 5), juce::String ("Keys"));
            expectWithinAbsoluteError (copy->hosted()->instance()->getParameters()[0]->getValue(), 0.3f, 1.0e-6f);
            expectEquals (juce::String (copy->macroName (0)), juce::String ("Gain"));

            beginTest ("projects: resetMixer clears every plugin");
            ProjectIO::resetMixer (*r.engine);
            expectEquals (rack.slotCount (MixerStripKind::Track, 1), 0);
            expect (r.engine->getTrackInserts (1) == nullptr);
            expectEquals (rack.slotCount (MixerStripKind::Input, 0), 0);
            expect (r.engine->getInputInserts() == nullptr);
        }

        beginTest ("scenes set alike share a track's plugins until one is edited; a scene's own never reach another");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            ProjectInfo info;
            juce::String error;
            InstrumentTracks::chooseSlot (*r.engine, info, 0, InstrumentPresets::indexOf ("grand"));
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Crunch"), InsertPoint::End, error), error);
            r.block (64);
            SceneStates::share (*r.engine, info, 0, 0, 1);
            expect (r.engine->getSceneInserts (0, 0) == r.engine->getSceneInserts (0, 1), "the same instances");
            std::vector<float> loop (4800, 0.0f);
            const float* data[] { loop.data() };
            r.engine->installClip (0, 1, data, 1, 4800);
            r.block (64);
            r.post (Command::Type::LaunchScene, 0, 1);
            r.run (9600);
            expectEquals (r.engine->stateScene(), 1);
            expectEquals (rack.slotCount (MixerStripKind::Track, 0), 1);
            rack.setBypassed (MixerStripKind::Track, 0, 0, true);
            expect (r.engine->getSceneInserts (0, 0) != r.engine->getSceneInserts (0, 1), "scene 2 has its own now");
            expect (rack.slot (MixerStripKind::Track, 0, 0).bypassed);
            const auto one = rack.sceneToVar (0, 0), two = rack.sceneToVar (0, 1);
            expect (! (bool) one[0].getProperty ("bypassed", true) && (bool) two[0].getProperty ("bypassed", false));
            rack.removePlugin (MixerStripKind::Track, 0, 0);
            expect (rack.sceneToVar (0, 0).size() == 1 && rack.sceneToVar (0, 1).isVoid());

            // a plugin instrument: its editor opens on the scene's own copy
            expect (rack.choosePluginInstrument (0, fx.plugin ("Synth"), error), error);
            SceneStates::share (*r.engine, info, 0, 1, 2);
            expect (r.engine->getSceneInstrument (0, 1) == r.engine->getSceneInstrument (0, 2));
            rack.ownInstrument (0);
            expect (r.engine->getSceneInstrument (0, 1) != r.engine->getSceneInstrument (0, 2) && r.engine->getSceneInstrument (0, 1)->isPlugin());
            expect (! r.engine->getSceneInstrument (0, 0)->isPlugin(), "scene 1 still plays its piano");
            r.run (4800);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class PluginMissingTest : public juce::UnitTest
{
public:
    PluginMissingTest() : juce::UnitTest ("PluginMissing", kCategory) {}

    void runTest() override
    {
        beginTest ("an uninstalled plugin is a placeholder that passes audio and keeps its state");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            juce::MemoryBlock state ("opaque plugin state", 19);
            auto* o = new juce::DynamicObject();
            o->setProperty ("format", kFakeFormat);
            o->setProperty ("uid", "LoopMindFake-Ghost-1-1");
            o->setProperty ("name", "Ghost");
            o->setProperty ("file", fx.dir.getChildFile ("Ghost.fakeplugin").getFullPathName());
            o->setProperty ("state", state.toBase64Encoding());
            o->setProperty ("point", "preAmp");
            juce::Array<juce::var> list { juce::var (o) };
            rack.fromVar (MixerStripKind::Track, 0, list);

            const auto view = rack.slot (MixerStripKind::Track, 0, 0);
            expect (view.missing);
            expectEquals (view.status, juce::String ("Missing: Ghost"));
            auto* set = r.engine->getTrackInserts (0);
            expect (set != nullptr);
            std::vector<float> left (200, 0.3f), right (200, -0.2f);
            float* channels[] { left.data(), right.data() };
            set->process (channels, 2, 200);
            expectEquals (left[199], 0.3f);
            expectEquals (right[199], -0.2f);

            const auto again = rack.toVar (MixerStripKind::Track, 0);
            expectEquals (again[0].getProperty ("state", "").toString(), state.toBase64Encoding());
            expectEquals (again[0].getProperty ("name", "").toString(), juce::String ("Ghost"));

            beginTest ("once installed, the same JSON loads the real plugin with that state");
            fx.add ("Ghost");
            fx.scan();
            // the fake's state is two floats: give it a valid one
            juce::MemoryBlock real;
            {
                juce::MemoryOutputStream out (real, false);
                out.writeFloat (0.7f);
                out.writeFloat (0.1f);
            }
            o->setProperty ("state", real.toBase64Encoding());
            rack.fromVar (MixerStripKind::Track, 0, list);
            expect (! rack.slot (MixerStripKind::Track, 0, 0).missing);
            expectWithinAbsoluteError (fakeOf (rack.editorPlugin (MixerStripKind::Track, 0, 0))->gain->getValue(), 0.7f, 1.0e-6f);
        }

        beginTest ("a missing plugin instrument is silent, named, and keeps its state");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            auto* plugin = new juce::DynamicObject();
            plugin->setProperty ("format", kFakeFormat);
            plugin->setProperty ("name", "Ghost Keys");
            plugin->setProperty ("instrument", true);
            plugin->setProperty ("state", juce::MemoryBlock ("abc", 3).toBase64Encoding());
            auto* track = new juce::DynamicObject();
            track->setProperty ("plugin", juce::var (plugin));
            track->setProperty ("preset", "grand");
            ProjectInfo info;
            InstrumentTracks::fromVar (*r.engine, info, 0, juce::var (track));
            auto* inst = dynamic_cast<PluginInstrument*> (r.engine->getTrackInstrument (0));
            expect (inst != nullptr && inst->isMissing());
            expectEquals (juce::String (inst->displayName()), juce::String ("Missing: Ghost Keys"));
            std::vector<float> left (64, 1.0f), right (64, 1.0f);
            float* channels[] { left.data(), right.data() };
            inst->process (channels, 2, 64);
            expectEquals (left[10], 0.0f);
            const auto saved = InstrumentTracks::toVar (*r.engine, info, 0);
            expectEquals (saved.getProperty ("plugin", {}).getProperty ("state", "").toString(),
                          juce::MemoryBlock ("abc", 3).toBase64Encoding());
        }
    }
};

//==============================================================================
class PluginLatencyTest : public juce::UnitTest
{
public:
    PluginLatencyTest() : juce::UnitTest ("PluginLatency", kCategory) {}

    void runTest() override
    {
        beginTest ("a latent plugin on the input chain: the wet take is compensated and stays on the loop grid");
        {
            constexpr int kLatency = 100;
            constexpr int kLoop = 4800;
            Fixture fx;
            Rig r (48000.0, 5.0, 0, 1);
            r.sizes = { 64, 13, 200 };
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.addPlugin (MixerStripKind::Input, 0, fx.plugin ("Lookahead", "latency=" + juce::String (kLatency)),
                                    InsertPoint::PostCab, error), error);
            expectEquals (rack.slot (MixerStripKind::Input, 0, 0).latency, kLatency);
            expectEquals (r.engine->getInputInserts()->latencySamples(), kLatency);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->trackParams (0).monitor.store (false);
            r.run (512);   // the plugin's delay line holds the input
            expectEquals (r.engine->boardLatencySamples(), kLatency);
            r.cycle (0, 0);
            r.run (1);
            r.runTo (kLoop);
            r.cycle (0, 0);
            r.run (1);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) kLoop);

            std::vector<float> heard ((size_t) kLoop * 4, 0.0f);
            r.onBlock = [&] (int n)
            {
                const auto start = r.pos() - n;
                for (int i = 0; i < n; ++i)
                    if (start + i >= 0 && start + i < (int64_t) heard.size())
                        heard[(size_t) (start + i)] = r.out[0][(size_t) i];
            };
            r.runTo (kLoop * 3);
            r.onBlock = nullptr;

            // the plugin's output is kLatency late and the take is written that much earlier:
            // each input sample sits exactly where it was played ...
            // (with the take's 5 ms fade-in and the fold of what was played just past its end)
            const auto anchor = r.anchor (0, 0);
            const auto played = [&] (int64_t i) { return r.rampAt (anchor + i); };
            int bad = 0;
            for (int64_t w = 0; w < kLoop; ++w)
                if (! Rig::same (r.sample (0, 0, w), r.takeSample (w, kLoop, played))
                     || (w >= r.declick() && r.sample (0, 0, w) != played (w)))
                    ++bad;
            expectEquals (bad, 0);
            // ... and plays back there: nothing runs on playback, so nothing shifts it again
            bad = 0;
            for (int64_t k = 0; k < kLoop; ++k)
                if (std::abs (heard[(size_t) (2 * kLoop + k)] - r.sample (0, 0, k)) > 0.01f)
                    ++bad;
            expectEquals (bad, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a latent plugin on an instrument track: the take through it is compensated and plays back sample-aligned");
        {
            constexpr int kLatency = 100;
            constexpr int kLoop = 4800;
            Fixture fx;
            Rig r (48000.0, 5.0, 0, 1);
            r.sizes = { 64, 13, 200 };
            r.source = [] (int64_t, int) { return 0.0f; };
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            auto owned = std::make_unique<SignalInstrument> ([] (int64_t n) { return (float) (n + 1); });
            auto* instrument = owned.get();
            r.engine->setTrackInstrument (0, std::move (owned));
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Lookahead", "latency=" + juce::String (kLatency)),
                                    InsertPoint::PostCab, error), error);
            expectEquals (rack.slot (MixerStripKind::Track, 0, 0).latency, kLatency);
            expectEquals (r.engine->getReplayInserts (0)->latencySamples(), kLatency);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.engine->trackParams (0).monitor.store (false);
            r.block (64);
            r.block (64);
            // the instrument renders every callback from here on: its sample n sounds at this clock
            const auto offset = r.clock - instrument->rendered;
            r.cycle (0, 0);
            r.run (1);
            r.runTo (kLoop);
            r.cycle (0, 0);
            r.run (1);
            expectEquals ((juce::int64) r.length (0, 0), (juce::int64) kLoop);
            expectEquals ((juce::int64) (r.clock - instrument->rendered), (juce::int64) offset);
            const auto played = [&] (int64_t position) { return (float) (r.clockAt (position) - offset + 1); };

            std::vector<float> heard ((size_t) kLoop * 4, 0.0f);
            r.onBlock = [&] (int n)
            {
                const auto start = r.pos() - n;
                for (int i = 0; i < n; ++i)
                    if (start + i >= 0 && start + i < (int64_t) heard.size())
                        heard[(size_t) (start + i)] = r.out[0][(size_t) i];
            };
            r.runTo (kLoop * 3);
            r.onBlock = nullptr;

            // the plugin's output is kLatency late and the take is written that much earlier: each
            // sample sits where it was played. It fades in over 5 ms, and what the instrument still
            // sounds after it (the signal never ends, no note is struck) is recorded on into its
            // start: the tail
            const auto anchor = r.anchor (0, 0);
            const auto expected = r.instrumentTake (kLoop, [&] (int64_t i) { return played (anchor + i); });
            int bad = 0;
            for (int64_t w = 0; w < kLoop; ++w)
                if (! Rig::same (r.sample (0, 0, w), expected[(size_t) w]))
                    ++bad;
            expectEquals (bad, 0);
            expectEquals (r.sample (0, 0, kLoop - 1), played (anchor + kLoop - 1));   // (the tail ends a sample short)
            // ... and plays back there: nothing runs on playback, so nothing shifts it again
            bad = 0;
            for (int64_t k = 0; k < kLoop; ++k)
                if (std::abs (heard[(size_t) (2 * kLoop + k)] - expected[(size_t) k]) > 0.01f)
                    ++bad;
            expectEquals (bad, 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("bypass keeps the latency (the loop does not jump)");
        {
            Fixture fx;
            auto host = fx.host ("Lookahead", "latency=32");
            host->prepare (48000.0, 512);
            host->control().bypassed.store (true);
            std::vector<float> left (512), right (512);
            for (int i = 0; i < 512; ++i)
                left[(size_t) i] = right[(size_t) i] = (float) i;
            float* channels[] { left.data(), right.data() };
            host->process (channels, 2, 512, nullptr);
            for (int block = 0; block < 4; ++block)   // the 10 ms fade-out is over
            {
                for (int i = 0; i < 512; ++i)
                    left[(size_t) i] = right[(size_t) i] = (float) i;
                host->process (channels, 2, 512, nullptr);
            }
            expectEquals (left[100], 68.0f);   // 100 - 32: the dry path is delayed the same
            expectEquals (host->latencySamples(), 32);
        }
    }
};

//==============================================================================
class PluginGuardsTest : public juce::UnitTest
{
public:
    PluginGuardsTest() : juce::UnitTest ("PluginGuards", kCategory) {}

    void runTest() override
    {
        beginTest ("NaN output: the block plays dry and the slot auto-bypasses");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Unstable", "mode=nan\namount=1000"),
                                    InsertPoint::End, error), error);
            auto* set = r.engine->getTrackInserts (0);
            std::vector<float> left (256), right (256);
            float* channels[] { left.data(), right.data() };
            bool finite = true;
            for (int block = 0; block < 8; ++block)
            {
                std::fill (left.begin(), left.end(), 0.5f);
                std::fill (right.begin(), right.end(), 0.5f);
                allocguard::Scope guard;
                set->process (channels, 2, 256);
                for (int i = 0; i < 256; ++i)
                    finite = finite && std::isfinite (left[(size_t) i]) && std::isfinite (right[(size_t) i]);
            }
            expect (finite);
            expectEquals (left[255], 0.5f);
            const auto view = rack.slot (MixerStripKind::Track, 0, 0);
            expect (view.faulted);
            expect (view.status.startsWith ("Auto-bypassed"));
            const auto notices = rack.poll();
            expect (notices.size() == 1 && notices[0].contains ("invalid audio"), notices.joinIntoString ("|"));
            expect (rack.poll().isEmpty());   // said once
            rack.setBypassed (MixerStripKind::Track, 0, 0, false);   // the user switches it back on
            expect (! rack.slot (MixerStripKind::Track, 0, 0).faulted);
        }

        beginTest ("absurd levels (> +60 dBFS) trip the guard too; the engine output stays finite");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.addPlugin (MixerStripKind::Input, 0, fx.plugin ("Blast", "mode=mul\namount=1000000"),
                                    InsertPoint::PreAmp, error), error);
            r.source = [] (int64_t, int) { return 0.5f; };
            r.run (2048);
            expect (rack.slot (MixerStripKind::Input, 0, 0).faulted);
            bool finite = true;
            for (int i = 0; i < 64; ++i)
                finite = finite && std::isfinite (r.out[0][(size_t) i]) && std::abs (r.out[0][(size_t) i]) < 10.0f;
            expect (finite);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a plugin slower than real time raises an overload warning");
        {
            Fixture fx;
            auto host = fx.host ("Sluggish", "mode=slow\namount=12");
            host->prepare (48000.0, 512);
            std::vector<float> left (256, 0.1f), right (256, 0.1f);
            float* channels[] { left.data(), right.data() };
            for (int block = 0; block < 3; ++block)
                host->process (channels, 2, 256, nullptr);   // 12 ms for 5.3 ms of audio
            expectGreaterThan ((int) host->overloadCount(), 0);
            expectGreaterThan (host->takePeakLoad(), 1.0f);

            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.addPlugin (MixerStripKind::Bus, 0, fx.find ("Sluggish"), InsertPoint::End, error), error);
            r.run (512);
            const auto notices = rack.poll();
            expect (notices.joinIntoString ("|").contains ("too slow"), notices.joinIntoString ("|"));
        }
    }
};

//==============================================================================
class PluginNoAllocationTest : public juce::UnitTest
{
public:
    PluginNoAllocationTest() : juce::UnitTest ("PluginNoAllocation", kCategory) {}

    void runTest() override
    {
        beginTest ("callbacks with plugins everywhere never allocate, at odd block sizes and after a rate change");
        {
            Fixture fx;
            Rig r;
            r.sizes = { 64, 13, 511, 1, 300, 512, 7, 1024, 4096 };
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            // the input chain (track 1 records it), an instrument track's live and replay sets,
            // a bus and an output
            expect (rack.addPlugin (MixerStripKind::Input, 0, fx.plugin ("Crunch", "latency=17"), InsertPoint::PreAmp, error), error);
            expect (rack.addPlugin (MixerStripKind::Input, 0, fx.plugin ("Space"), InsertPoint::End, error), error);
            expect (rack.addPlugin (MixerStripKind::Bus, 0, fx.find ("Space"), InsertPoint::End, error), error);
            expect (rack.addPlugin (MixerStripKind::Output, 0, fx.find ("Space"), InsertPoint::End, error), error);
            expect (rack.choosePluginInstrument (1, fx.plugin ("Keys", "instrument=1"), error), error);
            expect (rack.addPlugin (MixerStripKind::Track, 1, fx.plugin ("Crunch2", "latency=9"), InsertPoint::PostCab, error), error);
            r.engine->trackParams (1).outputBus.store (0);

            r.cycle (0, 0);
            r.cycle (1, 0);
            uint8_t on[3] { 0x90, 64, 100 }, off[3] { 0x80, 64, 0 };
            r.post (Command::Type::Select, 1, 0);
            r.run (9000);
            r.engine->pushKeyboardMidi (7, on, 3);
            r.run (9000);
            r.engine->pushKeyboardMidi (7, off, 3);
            r.run (9000);
            r.cycle (0, 0);
            r.cycle (1, 0);
            r.run (30000);
            rack.setBypassed (MixerStripKind::Input, 0, 1, true);
            r.run (9000);
            expectEquals (r.callbackAllocations, 0LL);

            const auto* live = dynamic_cast<PluginInsertSet*> (r.engine->getInputInserts());
            expectEquals (fakeOf (live, 0)->preparedRate, 48000.0);
            r.engine->prepare (44100.0, 4096, r.numIn, r.numOut);   // the device restarts at another rate
            expectEquals (fakeOf (live, 0)->preparedRate, 44100.0);
            r.run (20000);
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class PluginInstrumentMidiTest : public juce::UnitTest
{
public:
    PluginInstrumentMidiTest() : juce::UnitTest ("PluginInstrumentMidi", kCategory) {}

    void runTest() override
    {
        beginTest ("a plugin instrument plays keyboard notes, never the FBV's");
        {
            Fixture fx;
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.choosePluginInstrument (0, fx.plugin ("Keys", "instrument=1"), error), error);
            auto* inst = r.engine->getTrackInstrument (0);
            expect (inst != nullptr && inst->isPlugin() && ! inst->isPads());
            r.block (64);

            notesReceived = 0;
            uint8_t note[3] { 0x90, 60, 127 };
            r.engine->pushMidi (note, 3);   // the board port
            r.run (640);
            expectEquals (notesReceived.load(), 0);
            expectEquals (r.out[0][10], 0.0f);

            r.engine->pushKeyboardMidi (9, note, 3);   // a keyboard
            r.run (640);
            expectEquals (notesReceived.load(), 1);
            expectEquals (inst->activeVoices(), 1);
            expectGreaterThan (std::abs (r.out[0][10]), 0.1f);

            // a track that listens to one keyboard ignores the others
            r.engine->setTrackMidiInput (0, midiDeviceId ("Oxygen 49"));
            r.engine->pushKeyboardMidi (midiDeviceId ("MiniLab 3"), note, 3);
            r.run (640);
            expectEquals (notesReceived.load(), 1);
            r.engine->pushKeyboardMidi (midiDeviceId ("Oxygen 49"), note, 3);
            r.run (640);
            expectEquals (notesReceived.load(), 2);
            expectEquals (r.callbackAllocations, 0LL);

            // the router decides which port is the board by its name
            expect (MidiDevices::isBoard ("FBV Express Mk II"));
            expect (! MidiDevices::isBoard ("Oxygen 49"));
        }

        beginTest ("macros drive the plugin's first parameters");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            juce::String error;
            expect (rack.choosePluginInstrument (2, fx.plugin ("Keys", "instrument=1"), error), error);
            auto* inst = dynamic_cast<PluginInstrument*> (r.engine->getTrackInstrument (2));
            expectWithinAbsoluteError (inst->getMacro (0), 0.5f, 1.0e-6f);
            inst->setMacro (1, 0.9f);
            rack.poll();
            expectWithinAbsoluteError (inst->hosted()->instance()->getParameters()[1]->getValue(), 0.9f, 1.0e-6f);
            inst->hosted()->instance()->getParameters()[0]->setValue (0.2f);   // its own editor
            rack.poll();
            expectWithinAbsoluteError (inst->getMacro (0), 0.2f, 1.0e-6f);
        }

        beginTest ("an edit's render plays plugin instances of its own, offline and from the same state each time");
        {
            Fixture fx;
            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            juce::String error;
            expect (rack.choosePluginInstrument (0, fx.plugin ("Keys", "instrument=1\nmode=drift\nlatency=0"), error), error);
            expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Late", "latency=100"), InsertPoint::End, error), error);
            r.block (64);
            auto* live = dynamic_cast<PluginInstrument*> (r.engine->getTrackInstrument (0));
            r.post (Command::Type::SetTempo, 0, 0, 0, 90.0);
            r.block (64);
            live->setMacro (0, 0.75f);   // (the knob moved a moment ago: the plugin has not been told)
            ProjectInfo info;
            MidiClip clip;
            clip.length = 48000;
            clip.cyclic = true;
            MidiEdit::addNote (clip, 1000, 4000, 60, 127);
            MidiEdit::addNote (clip, 20000, 4000, 62, 127);
            std::array<std::vector<float>, 2> first, second;
            auto sound = MidiTakes::soundNow (*r.engine, info, 0, 0, error);
            expect (sound != nullptr, error);
            if (sound == nullptr) return;
            auto* own = dynamic_cast<PluginInstrument*> (sound->plugin.get());
            expect (own != nullptr && own != live);
            expect (MidiRender::render (clip, *sound, 48000.0, first[0], first[1], error), error);
            auto* fake = fakeOf (own->hosted());
            expect (fake->preparedOffline && fakeOf (dynamic_cast<PluginInsertSet*> (sound->inserts.get()), 0)->preparedOffline);
            expect (! fakeOf (live->hosted())->preparedOffline);
            expectWithinAbsoluteError (fake->tone->getValue(), 0.45f, 1.0e-5f);   // (it moved while it played)
            expectWithinAbsoluteError (fakeOf (live->hosted())->tone->getValue(), 0.25f, 1.0e-6f);
            expectWithinAbsoluteError (first[0][3000], 0.35f * 1.5f, 1.0e-4f);
            expectWithinAbsoluteError (first[0][22000], 0.45f * 1.5f, 1.0e-4f);
            expect (first[0][998] == 0.0f && first[0][1001] > 0.4f, "the effect's latency is taken out");
            sound = MidiTakes::soundNow (*r.engine, info, 0, 0, error, sound);
            expect (sound != nullptr && sound->plugin.get() == own, "the same instance");
            if (sound == nullptr) return;
            expect (MidiRender::render (clip, *sound, 48000.0, second[0], second[1], error), error);
            expect (first == second, "the same sound");

            const auto tempos = [&] (double bpm)
            {
                for (auto* plugin : { fake, fakeOf (dynamic_cast<PluginInsertSet*> (sound->inserts.get()), 0) })
                    expect (plugin->preparedTempo == bpm && plugin->firstTempo == bpm,
                            "prepared at " + juce::String (plugin->preparedTempo) + ", first block at " + juce::String (plugin->firstTempo));
            };
            tempos (90.0);
            r.post (Command::Type::SetTempo, 0, 0, 0, 150.0);
            r.block (64);
            sound = MidiTakes::soundNow (*r.engine, info, 0, 0, error, sound);
            expect (sound != nullptr && sound->plugin.get() == own, "the same instance at another tempo");
            if (sound == nullptr) return;
            expect (MidiRender::render (clip, *sound, 48000.0, second[0], second[1], error), error);
            tempos (150.0);
        }
    }
};

//==============================================================================
/** A LoopMind 4 project (format version 1) whose tracks had plugins (docs/INPUT-FX.md). */
class PluginMigrationTest : public juce::UnitTest
{
public:
    PluginMigrationTest() : juce::UnitTest ("PluginMigration", kCategory) {}

    void runTest() override
    {
        beginTest ("a LoopMind 4 track's plugins: its dry loops are rendered through instances of their own, with their saved state; the plugins move to the input chain");
        {
            Fixture fx;
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindPluginMigration", "");
            expect (folder.createDirectory().wasOk());
            juce::String error;
            const std::vector<float> dry (4800, 0.125f);
            juce::var saved;
            {
                Rig r;
                PluginRack rack (*r.engine, fx.formats, fx.catalog);
                rack.installHooks();
                // x2, and its own gain parameter (saved in its state) at 0.8: another x1.6
                expect (rack.addPlugin (MixerStripKind::Track, 0, fx.plugin ("Double", "mode=mul\namount=2"), InsertPoint::End, error), error);
                rack.editorPlugin (MixerStripKind::Track, 0, 0)->instance()->getParameters()[0]->setValue (0.8f);
                saved = juce::JSON::parse (juce::JSON::toString (rack.toVar (MixerStripKind::Track, 0)));
                rack.removePlugin (MixerStripKind::Track, 0, 0);
                const float* channels[] { dry.data() };
                expect (r.engine->installClip (0, 0, channels, 1, (int64_t) dry.size()));
                expect (r.engine->installClip (1, 0, channels, 1, (int64_t) dry.size()));
                r.block (64);
                ProjectInfo info;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            expect (saved.isArray() && saved.size() == 1);

            // as LoopMind 4 wrote it: track 1 has the plugin, track 2 one that is not installed here
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            auto root = juce::JSON::parse (file.loadFileAsString());
            root.getDynamicObject()->setProperty ("format", "LoopMind");
            root.getDynamicObject()->setProperty ("version", 1);
            root.getDynamicObject()->removeProperty ("requires");
            root.getDynamicObject()->removeProperty ("inputFx");
            for (auto& clip : *root.getProperty ("clips", {}).getArray())
                clip.getDynamicObject()->removeProperty ("printedFx");
            auto* tracks = root.getProperty ("tracks", {}).getArray();
            tracks->getReference (0).getDynamicObject()->setProperty ("plugins", saved);
            {
                auto* ghost = new juce::DynamicObject();
                ghost->setProperty ("format", kFakeFormat);
                ghost->setProperty ("uid", "LoopMindFake-Ghost-1-1");
                ghost->setProperty ("name", "Ghost");
                ghost->setProperty ("file", fx.dir.getChildFile ("Ghost.fakeplugin").getFullPathName());
                ghost->setProperty ("point", "end");
                tracks->getReference (1).getDynamicObject()->setProperty ("plugins", juce::Array<juce::var> { juce::var (ghost) });
            }
            expect (file.replaceWithText (juce::JSON::toString (root)));

            Rig r;
            PluginRack rack (*r.engine, fx.formats, fx.catalog);
            rack.installHooks();
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (256);
            expect (r.state (0, 0) != ClipState::Empty && r.state (1, 0) != ClipState::Empty);
            if (r.state (0, 0) != ClipState::Empty && r.state (1, 0) != ClipState::Empty)
            {
                ClipSnapshot snap;
                expect (r.engine->readClip (0, 0, snap) && snap.audio->printedFx);
                expectEquals (r.slot (0, 0).channels.load(), 2);
                for (int c = 0; c < r.slot (0, 0).channels.load(); ++c)
                    for (const int64_t i : { 0, 100, 2400, 4799 })
                        expectWithinAbsoluteError (r.sample (0, 0, i, c), 0.125f * 2.0f * 1.6f, 1.0e-5f);
                // the plugin that is missing passed audio through in LoopMind 4 as well
                expect (r.engine->readClip (1, 0, snap) && snap.audio->printedFx);
                expectWithinAbsoluteError (r.sample (1, 0, 2400), 0.125f, 1.0e-6f);
            }
            const auto notes = info.fxNotes.joinIntoString ("\n");
            expect (notes.contains ("Track 2: Ghost is not available here"), notes);
            expect (! notes.contains ("Track 1: Double"), notes);

            // the live plugins: on the input chain (track 1 was the live track), none on a track
            expectEquals (rack.slotCount (MixerStripKind::Input, 0), 1);
            expectEquals (rack.slot (MixerStripKind::Input, 0, 0).name, juce::String ("Double"));
            expectWithinAbsoluteError (fakeOf (dynamic_cast<PluginInsertSet*> (r.engine->getInputInserts()), 0)->gain->getValue(), 0.8f, 1.0e-6f);
            for (int t = 0; t < kMaxTracks; ++t)
            {
                expectEquals (rack.slotCount (MixerStripKind::Track, t), 0);
                expect (r.engine->getTrackInserts (t) == nullptr && r.engine->getReplayInserts (t) == nullptr);
            }
            expectEquals (r.callbackAllocations, 0LL);

            // the plugin that is not here was switched off: the loop has the sound it had, nothing to report
            expect (ProjectMigration::openMessage (info).contains ("converted without Ghost: Track 2, scene 1."));
            tracks->getReference (1).getProperty ("plugins", {})[0].getDynamicObject()->setProperty ("bypassed", true);
            expect (file.replaceWithText (juce::JSON::toString (root)));
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (256);
            expect (r.state (1, 0) != ClipState::Empty);
            expect (info.convertedWithout.empty() && ProjectMigration::openMessage (info).isEmpty(), ProjectMigration::openMessage (info));
            expect (! info.fxNotes.joinIntoString ("\n").contains ("Ghost"), info.fxNotes.joinIntoString ("\n"));
            folder.deleteRecursively();
        }
    }
};

static PluginScanTest pluginScanTest;
static PluginInsertOrderTest pluginInsertOrderTest;
static PluginStateTest pluginStateTest;
static PluginMissingTest pluginMissingTest;
static PluginLatencyTest pluginLatencyTest;
static PluginGuardsTest pluginGuardsTest;
static PluginNoAllocationTest pluginNoAllocationTest;
static PluginInstrumentMidiTest pluginInstrumentMidiTest;
static PluginMigrationTest pluginMigrationTest;
} // namespace lmtest
