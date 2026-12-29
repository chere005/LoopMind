// Project format 4 (docs/INPUT-FX.md "Format 4"): every loop is finished audio. An older project's
// instrument loops are rendered once through what they played through, their notes move onto their
// sound, nothing on disk changes at open, a save over the old project keeps it whole in a backup
// folder, and the player is told what was missing.

#include "TestRig.h"
#include "engine/AmpCab.h"
#include "engine/FxInserts.h"
#include "engine/MixerFx.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/LoopStack.h"
#include "model/MidiTakes.h"
#include "model/Project.h"
#include "model/ProjectDraft.h"
#include "model/ProjectMigration.h"
#include "model/ProjectState.h"
#include "model/SceneState.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <map>

namespace
{
using namespace lmtest;

constexpr double kRate = 48000.0;
using Audio = std::vector<std::vector<float>>;
using Files = std::map<juce::String, juce::MemoryBlock>;

/** A plugin instrument of another maker: its sound comes `delay` samples after its notes. */
struct HostedKeys final : Instrument
{
    HostedKeys (juce::String pluginName, int delay, bool found)
        : Instrument (InstrumentPresets::defaultIndex()), name (std::move (pluginName)),
          label ((found ? name : "Missing: " + name).toStdString()), latency (found ? delay : 0) {}
    bool isPlugin() const noexcept override { return true; }
    const char* displayName() const noexcept override { return label.c_str(); }
    int latencySamples() const noexcept override { return latency; }
    void prepare (double, int) override {}
    int activeVoices() const noexcept override { return 0; }
    void panic() noexcept override {}
    void noteOn (int, float) noexcept override {}
    void noteOff (int) noexcept override {}
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float* left, float* right, int n) noexcept override
    {
        std::fill_n (left, n, 0.0f);
        std::fill_n (right, n, 0.0f);
    }
    juce::String name;
    std::string label;
    int latency;
};

/** Plugins that only delay the sound and change its level. */
struct DelayInserts final : FxInserts
{
    explicit DelayInserts (int samples, float levelGain = 1.0f) : delay (samples), gain (levelGain) { prepare (kRate, 512); }
    void prepare (double, int) override { lines.assign (2, std::vector<float> ((size_t) delay, 0.0f)); at = 0; }
    int latencySamples() const noexcept override { return delay; }
    void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
    {
        if (point != (int) InsertPoint::End)
            return;
        for (int i = 0; i < n; ++i, at = (at + 1) % (size_t) delay)
            for (int c = 0; c < std::min (2, numChannels); ++c)
            {
                std::swap (lines[(size_t) c][at], channels[c][i]);
                channels[c][i] *= gain;
            }
    }
    int delay;
    float gain;
    std::vector<std::vector<float>> lines;
    size_t at = 0;
};

/** A plugin at half gain that breaks down while a 4800-sample loop is printed, 2000 samples into the pass
    that is kept: from there on it passes audio through, as HostedPlugin does. */
struct BreakingInserts final : FxInserts
{
    enum class Kind { Named, Nameless, NotANumber };
    explicit BreakingInserts (Kind k) : kind (k)
    {
        const auto passes = (int64_t) std::ceil (Engine::PrintSource {}.preRollSeconds * kRate / 4800.0);
        left = passes * 4800 + 2000;
    }
    void prepare (double, int) override {}
    int latencySamples() const noexcept override { return 0; }
    void processPoint (int point, float* const* channels, int numChannels, int n) noexcept override
    {
        if (point != (int) InsertPoint::End)
            return;
        for (int i = 0; i < n; ++i, left -= left > 0 ? 1 : 0)
            for (int c = 0; c < numChannels; ++c)
                if (left > 0)
                    channels[c][i] *= 0.5f;
                else if (kind == Kind::NotANumber)
                    channels[c][i] = std::numeric_limits<float>::quiet_NaN();
    }
    bool failed() const noexcept override { return left <= 0 && kind != Kind::NotANumber; }
    int slotState (int slot) const noexcept override { return kind != Kind::Named || slot != 1 ? -1 : left > 0 ? 1 : 0; }
    juce::String slotName (int slot) const override { return slot == 1 ? "Breaks" : ""; }
    const Kind kind;
    int64_t left = 0;
};

constexpr int kKeysLatency = 64, kInsertLatency = 100;

/** The plugin hosting of this test: the instrument "Latent" (unless switched off) and the inserts "Delay" and
    "Half" are on this computer; no other plugin is. */
struct Plugins
{
    Plugins() : tracks (InstrumentTracks::pluginHooks()), inserts (ProjectIO::pluginHooks())
    {
        InstrumentTracks::pluginHooks().save = [] (const Instrument& i) { return named (static_cast<const HostedKeys&> (i).name); };
        InstrumentTracks::pluginHooks().load = [this] (const juce::var& v) -> std::unique_ptr<Instrument>
        { return std::make_unique<HostedKeys> (v.getProperty ("name", "").toString(), kKeysLatency, keysHere); };
        ProjectIO::pluginHooks().offline = [] (const juce::var& list, double, juce::StringArray& missing) -> std::shared_ptr<FxInserts>
        {
            std::shared_ptr<FxInserts> found;
            for (int i = 0; i < list.size(); ++i)
                if (const auto name = list[i].getProperty ("name", "").toString(); name == "Delay")
                    found = std::make_shared<DelayInserts> (kInsertLatency);
                else if (name == "Half")
                    found = std::make_shared<DelayInserts> (kInsertLatency, 0.5f);
                else if (name == "Breaks")
                    found = std::make_shared<BreakingInserts> (BreakingInserts::Kind::Named);
                else if (name == "Nameless")
                    found = std::make_shared<BreakingInserts> (BreakingInserts::Kind::Nameless);
                else if (name == "NaN")
                    found = std::make_shared<BreakingInserts> (BreakingInserts::Kind::NotANumber);
                else
                    missing.add (name);
            return found;
        };
    }
    ~Plugins()
    {
        InstrumentTracks::pluginHooks() = tracks;
        ProjectIO::pluginHooks() = inserts;
    }
    static juce::var named (const juce::String& name)
    {
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", name);
        return juce::var (o);
    }
    bool keysHere = true;
    InstrumentTracks::PluginHooks tracks;
    ProjectIO::PluginHooks inserts;
};

juce::File tempFolder (const char* name)
{
    const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                            .getChildFile ("LoopMindFormat4-" + juce::String (name) + "-" + juce::Uuid().toString());
    folder.createDirectory();
    return folder;
}

/** Everything in `folder`, by its path there. */
Files filesIn (const juce::File& folder)
{
    Files files;
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, true))
        file.loadFileAsData (files[file.getRelativePathFrom (folder).replaceCharacter ('\\', '/')]);
    return files;
}

juce::File projectFile (const juce::File& folder) { return folder.getChildFile (ProjectIO::kProjectFileName); }
juce::var projectIn (const juce::File& folder) { return juce::JSON::parse (projectFile (folder).loadFileAsString()); }

juce::var clipEntry (const juce::var& root, int track, int scene)
{
    const auto list = root.getProperty ("clips", {});
    for (int i = 0; i < list.size(); ++i)
        if ((int) list[i].getProperty ("track", -1) == track && (int) list[i].getProperty ("scene", -1) == scene)
            return list[i];
    return {};
}

juce::DynamicObject& trackIn (const juce::var& root, int track) { return *root.getProperty ("tracks", {})[track].getDynamicObject(); }

/** The project in `folder` as LoopMind 6.4 wrote it: format 3, the loops of instrument tracks dry.
    `edit` sets what they played through. */
void makeVersion3 (const juce::File& folder, const std::function<void (const juce::var& root)>& edit = {})
{
    const auto root = projectIn (folder);
    root.getDynamicObject()->setProperty ("version", 3);
    root.getDynamicObject()->setProperty ("requires", "LoopMind with flat project folders (format 3)");
    const auto clips = root.getProperty ("clips", {});
    for (int i = 0; i < clips.size(); ++i)
        if (! trackIn (root, (int) clips[i].getProperty ("track", 0)).hasProperty ("instrument"))
            clips[i].getDynamicObject()->setProperty ("printedFx", true);
    if (edit)
        edit (root);
    projectFile (folder).replaceWithText (juce::JSON::toString (root));
}

std::vector<float> burst (int64_t length, int64_t from, int64_t to, float level = 0.5f)
{
    std::vector<float> x ((size_t) length, 0.0f);
    std::fill (x.begin() + from, x.begin() + to, level);
    return x;
}

int64_t onset (const std::vector<float>& x)
{
    return std::distance (x.begin(), std::find_if (x.begin(), x.end(), [] (float v) { return std::abs (v) > 0.1f; }));
}

/** The track chain with its EQ on. */
FxStackConfig eqOf (float lowDb)
{
    auto chain = trackChain();
    const auto eq = std::find_if (chain.begin(), chain.end(), [] (const FxSlotConfig& slot) { return slot.type == FxType::Eq; });
    eq->bypassed = false;
    eq->values[EqParam::Low] = lowDb;
    return chain;
}

double rmsOf (const std::vector<float>& x)
{
    double sum = 0.0;
    for (auto v : x)
        sum += (double) v * (double) v;
    return std::sqrt (sum / (double) std::max<size_t> (1, x.size()));
}

/** An engine with a project, ticked like the app. */
struct Session
{
    explicit Session (int tracks = 2, double rate = kRate) : r (rate, 5.0, 0, tracks)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        r.block (64);
    }
    Engine& e() { return *r.engine; }
    void settle()
    {
        for (int i = 0; i < 4; ++i)
        {
            r.run (256);
            MidiTakes::service (e(), info);
            LoopStacks::service (e(), info);
        }
    }
    bool open (const juce::File& folder)
    {
        error.clear();
        const auto ok = ProjectIO::load (e(), info, folder, error);
        settle();
        return ok;
    }
    bool save (const juce::File& folder)
    {
        error.clear();
        return ProjectIO::save (e(), info, folder, error);
    }
    bool has (int t, int s) const { return r.state (t, s) != ClipState::Empty; }
    Audio clip (int t, int s) const
    {
        Audio audio;
        if (has (t, s))
            for (int c = 0; c < r.slot (t, s).channels.load(); ++c)
                audio.push_back (r.copyClip (t, s, c));
        return audio;
    }
    std::shared_ptr<MidiClip> notes (int t, int s) const { return MidiTakes::loopClip (*r.engine, info, t, s); }
    void put (int t, int s, const std::vector<float>& audio, std::shared_ptr<const MidiClip> midi = nullptr)
    {
        const float* data[] { audio.data() };
        const auto tag = midi != nullptr ? MidiTakes::newTag() : 0u;
        e().installClip (t, s, data, 1, (int64_t) audio.size(), 0.0, 1, 0, nullptr, tag);
        if (midi != nullptr)
            MidiTakes::restoreLoop (info, t, s, std::move (midi), tag);
        settle();
    }
    /** One pass of a loop as it is heard, its effects' tails wrapped round. */
    Audio heard (int t, int s)
    {
        const auto length = r.length (t, s);
        r.post (Command::Type::StopAll);
        r.run (48000);
        r.post (Command::Type::Launch, t, s);
        r.run (length * (1 + (14 * 48000) / length));
        Audio out (2);
        r.onBlock = [&] (int n) { for (size_t c = 0; c < 2; ++c) out[c].insert (out[c].end(), r.out[c].begin(), r.out[c].begin() + n); };
        r.run (length);
        r.onBlock = nullptr;
        return out;
    }
    Rig r;
    ProjectInfo info;
    juce::String error;
};

/** A take on `plugin` as 6.4 kept its notes: one key whose sound is the burst from 2000 on, one so late
    that it moves past the loop end, and a pedal released near the end. */
std::shared_ptr<MidiClip> takeOn (const juce::String& plugin, int64_t length, int64_t sound = 2000)
{
    auto c = std::make_shared<MidiClip>();
    c->length = length;
    c->cyclic = true;
    c->instrumentName = plugin;
    MidiNote n;
    n.pitch = 60;
    n.velocity = 100;
    n.start = sound - kKeysLatency;
    n.length = 400;
    c->add (n);
    n.pitch = 72;
    n.start = length - 30;
    n.length = 20;
    c->add (n);
    MidiControl pedal;
    pedal.at = length - 10;
    pedal.data = { 0xb0, 64, 0 };
    pedal.size = 3;
    c->controls.push_back (pedal);
    c->sort();
    return c;
}

int64_t startOf (const MidiClip& clip, int pitch)
{
    for (const auto& n : clip.notes)
        if ((int) n.pitch == pitch)
            return n.start;
    return -1;
}

bool sameNotes (const MidiClip& a, const MidiClip& b)
{
    return std::equal (a.notes.begin(), a.notes.end(), b.notes.begin(), b.notes.end(), [] (const MidiNote& x, const MidiNote& y)
                       { return x.start == y.start && x.length == y.length && x.pitch == y.pitch && x.velocity == y.velocity && x.layer == y.layer; });
}

//==============================================================================
class ProjectFormat4Test : public juce::UnitTest
{
public:
    ProjectFormat4Test() : juce::UnitTest ("ProjectFormat4", "LoopMind") {}

    void runTest() override
    {
        savedBy64();
        tempos();
        convertFirst();
        waitingLoops();
        noteShift();
        missingPieces();
        brokenPlugins();
        backups();
        stacksAndLiveFx();
    }

private:
    /** tests/data/v6.4-project: written by LoopMind 6.4.0's own ProjectIO::save (v6.4.0 built with a
        one-off test that plays and saves this session), and in "heard" one pass of every loop as that
        engine then played the opened project once its replay had settled (rendered with a pre-roll of 12
        s, as the conversion has: a chorus is then at the same place of its sweep).
        Track 1, an electric piano: scenes 1 and 2 share Crunch, scene 3 has Lead and recorded effect
        changes. Track 2, an organ: scene 1 with Replay FX off, scene 2 with a Playback FX stack, scene
        3 with Ambient, two layers and Live FX off, scene 4 a loop stack. Track 3: an audio loop. */
    void savedBy64()
    {
        beginTest ("a project LoopMind 6.4 saved: every loop is there with the sound it had, and nothing on disk changes at open");
        const auto source = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("tests/data/v6.4-project");
        const auto folder = tempFolder ("v64");
        expect (source.copyDirectoryTo (folder));
        const auto heardFolder = folder.getSiblingFile (folder.getFileName() + "-heard");
        expect (folder.getChildFile ("heard").moveFileTo (heardFolder));
        const auto original = filesIn (folder);
        const auto root = projectIn (folder);
        expectEquals ((int) root.getProperty ("version", 0), 3);
        const auto count = root.getProperty ("clips", {}).size();
        expectEquals (count, 8);

        std::map<std::pair<int, int>, Audio> converted;
        const auto everyLoop = [&] (const std::function<void (int, int, const juce::String&)>& check)
        {
            for (int i = 0; i < count; ++i)
            {
                const auto t = (int) root["clips"][i]["track"], s = (int) root["clips"][i]["scene"];
                check (t, s, "track " + juce::String (t + 1) + ", scene " + juce::String (s + 1));
            }
        };
        Session session (3);
        expect (session.open (folder), session.error);
        expectEquals ((int) session.info.unloadedClips.size(), 0);
        expect (session.info.saveAsCopy, "the app saves it as a copy");
        expect (session.info.convertedWithout.empty() && ProjectMigration::openMessage (session.info).isEmpty());
        const auto told = session.info.fxNotes.joinIntoString ("\n");
        expect (told.contains ("4 loops were rendered") && told.contains ("The original project is unchanged"), told);
        expect (told.contains ("Track 2, scene 3: Live FX is off, so new takes are recorded without its effects"), told);
        for (int t = 0; t < kMaxTracks; ++t)
            session.e().trackParams (t).monitor.store (false);
        everyLoop ([&] (int t, int s, const juce::String& label)
        {
            expect (session.has (t, s), label);
            if (! session.has (t, s))
                return;
            const auto entry = clipEntry (root, t, s);
            expectEquals ((int) session.r.length (t, s), (int) entry["length"], label);
            expectEquals (session.r.slot (t, s).layerCount.load(), (int) entry.getProperty ("layers", 1), label + ": its layers");
            const auto notes = session.notes (t, s);
            expect ((notes != nullptr) == entry.hasProperty ("midi"), label + ": its notes");
            if (notes != nullptr)
            {
                expectEquals ((int) notes->notes.size(), entry["midi"]["notes"].size(), label);
                expect (! notes->early, label);
            }
            converted[{ t, s }] = session.clip (t, s);

            Audio was;
            const auto wav = heardFolder.getChildFile ("t" + juce::String (t + 1) + "_s" + juce::String (s + 1) + ".wav");
            expect (ProjectIO::readAudio (wav, kRate, was, session.error), label + ": " + session.error);
            const auto now = session.heard (t, s);
            expect (was.size() == 2 && was[0].size() == now[0].size(), label);
            if (was.size() != 2 || was[0].size() != now[0].size())
                return;
            for (size_t c = 0; c < 2; ++c)
            {
                auto difference = now[c];
                for (size_t i = 0; i < difference.size(); ++i)
                    difference[i] -= was[c][i];
                const auto level = rmsOf (was[c]);
                const auto relative = 20.0 * std::log10 (std::max (1.0e-9, rmsOf (difference)) / std::max (1.0e-9, level));
                logMessage (label + ", side " + juce::String ((int) c + 1) + ": " + juce::String (20.0 * std::log10 (std::max (1.0e-9, level)), 1)
                            + " dBFS, difference to 6.4 " + juce::String (relative, 1) + " dB");
                expectGreaterThan (level, 1.0e-3, label + ": it sounds");
                expectLessThan (relative, -60.0, label + ": as 6.4 played it");
            }
        });
        expect (filesIn (folder) == original, "opening and playing wrote nothing");
        expect (session.info.loopStacks[1][3] != nullptr, "the loop stack kept its layers");

        beginTest ("saved as a copy it is a format 4 project, the original stays; a save over the original keeps it in a backup that opens");
        const auto copy = folder.getSiblingFile (folder.getFileName() + "-copy");
        expect (session.save (copy), session.error);
        expect (filesIn (folder) == original, "the original is untouched");
        expect (! copy.getChildFile (ProjectIO::kBackupFolderNameV3).exists());
        expect (session.save (folder), session.error);
        const auto backup = folder.getChildFile (ProjectIO::kBackupFolderNameV3);
        expect (filesIn (backup) == original, "every file of the 6.4 project, byte for byte");
        expect (session.save (folder), session.error);
        expect (! folder.getChildFile (juce::String (ProjectIO::kBackupFolderNameV3) + "-2").exists(), "one backup");
        for (const auto& saved : { copy, folder })
        {
            const auto now = projectIn (saved);
            expectEquals ((int) now.getProperty ("version", 0), 4);
            expectEquals (now.getProperty ("requires", "").toString(), juce::String ("LoopMind 6.6 or newer (format 4)"));
            everyLoop ([&] (int t, int s, const juce::String& label) { expect (clipEntry (now, t, s).isObject() && ! clipEntry (now, t, s).hasProperty ("convert"), label); });
            Session again (3);
            expect (again.open (saved), again.error);
            expect (again.info.fxNotes.isEmpty() && ! again.info.saveAsCopy, again.info.fxNotes.joinIntoString ("\n"));
            everyLoop ([&] (int t, int s, const juce::String& label)
            {
                expect (again.clip (t, s) == converted[{ t, s }], label + ": the same samples, never rendered twice");
                const auto a = session.notes (t, s), b = again.notes (t, s);
                expect ((a == nullptr) == (b == nullptr) && (a == nullptr || (b != nullptr && sameNotes (*a, *b))), label + ": the same notes");
            });
        }
        Session fromBackup (3);
        expect (fromBackup.open (backup), fromBackup.error);
        everyLoop ([&] (int t, int s, const juce::String& label)
                   { expect (fromBackup.clip (t, s) == converted[{ t, s }], label + ": from the backup"); });
        for (const auto& f : { folder, copy, heardFolder })
            f.deleteRecursively();
    }

    /** A project of one instrument track (the plugin "Latent") with a loop in scene 1. */
    void latentProject (const juce::File& folder, std::shared_ptr<const MidiClip> midi)
    {
        Session s;
        s.e().setTrackInstrument (0, std::make_unique<HostedKeys> ("Latent", kKeysLatency, true));
        s.settle();
        s.put (0, 0, burst (9600, 2000, 2400), std::move (midi));
        expect (s.save (folder), s.error);
    }

    void tempos()
    {
        beginTest ("a loop is rendered at the tempo its own scene played at, whatever scene the project was saved in");
        Plugins plugins;
        const auto folder = tempFolder ("tempo");
        const std::array<int64_t, 3> lengths { 96000, 96000, 128000 };
        {
            Session s;
            s.e().setTrackInstrument (0, std::make_unique<HostedKeys> ("Latent", kKeysLatency, true));
            s.settle();
            for (int scene = 0; scene < 3; ++scene)
                s.put (0, scene, std::vector<float> ((size_t) lengths[(size_t) scene], 0.5f));
            s.put (1, 1, std::vector<float> (144000, 0.1f));   // longer than the loop that gives the scene its length
            expect (s.save (folder), s.error);
        }
        auto chain = trackChain();
        const auto tremolo = std::find_if (chain.begin(), chain.end(), [] (const FxSlotConfig& slot) { return slot.type == FxType::Tremolo; });
        tremolo->bypassed = false;
        tremolo->values[TremoloParam::Depth] = 1.0f;
        tremolo->values[TremoloParam::Sync] = 1.0f;
        const auto at = [&] (int64_t length, double bpm)
        {
            const std::vector<float> dry ((size_t) length, 0.5f);
            Engine::PrintSource source;
            source.left = dry.data();
            source.length = length;
            source.rate = kRate;
            source.bpm = bpm;
            source.stack = chain;
            Audio out (2);
            expect (Engine::renderPrint (source, out[0], out[1]));
            return out;
        };
        const auto apart = [] (const Audio& a, const Audio& b)
        {
            double worst = a.size() == b.size() && a[0].size() == b[0].size() ? 0.0 : 1.0e9;
            for (size_t i = 0; worst < 1.0e9 && i < a[0].size(); ++i)
                worst = std::max (worst, (double) std::abs (a[0][i] - b[0][i]));
            return worst;
        };
        expectGreaterThan (apart (at (96000, 120.0), at (96000, 90.0)), 0.1, "the tempo is heard");

        struct Case
        {
            const char* label;
            const char* mode;
            int numerator;
            double projectBpm;
            std::vector<std::pair<int64_t, double>> sceneLoops;   // length, "bpm"; empty: none saved
            std::array<double, 3> played;
        };
        // (scene 2 is a copy of scene 1 that was never launched, scene 3 the one in view at the save)
        const std::vector<Case> cases {
            { "a scene with no tempo of its own yet", "free", 4, 90.0, { { 96000, 120.0 }, { 96000, 0.0 }, { 128000, 90.0 } }, { 120.0, 120.0, 90.0 } },
            { "scenes whose tempo is from before 3/4 was chosen", "free", 3, 67.5, { { 96000, 120.0 }, { 96000, 0.0 }, { 128000, 67.5 } }, { 90.0, 90.0, 67.5 } },
            { "no scene lengths saved", "free", 4, 90.0, {}, { 120.0, 120.0, 90.0 } },
            { "Tempo mode", "tempo", 4, 100.0, { { 0, 0.0 }, { 0, 0.0 }, { 0, 0.0 } }, { 100.0, 100.0, 100.0 } } };
        for (const auto& c : cases)
        {
            makeVersion3 (folder, [&] (const juce::var& root)
            {
                auto& project = *root.getDynamicObject();
                project.setProperty ("mode", c.mode);
                project.setProperty ("numerator", c.numerator);
                project.setProperty ("bpm", c.projectBpm);
                juce::Array<juce::var> list;
                for (const auto& [length, bpm] : c.sceneLoops)
                {
                    auto* loop = new juce::DynamicObject();
                    loop->setProperty ("length", (juce::int64) length);
                    loop->setProperty ("bpm", bpm);
                    loop->setProperty ("master", length > 0 ? 0 : -1);
                    list.add (juce::var (loop));
                }
                project.removeProperty ("sceneLoops");
                if (! list.isEmpty())
                    project.setProperty ("sceneLoops", list);
                trackIn (root, 0).setProperty ("fx", ProjectIO::fxStackToJson (chain));
            });
            Session s;
            expect (s.open (folder), s.error);
            for (int scene = 0; scene < 3; ++scene)
            {
                const auto label = juce::String (c.label) + ", scene " + juce::String (scene + 1);
                const auto bpm = c.played[(size_t) scene];
                expectLessThan (apart (s.clip (0, scene), at (lengths[(size_t) scene], bpm)), 1.0e-5, label);
                s.r.post (Command::Type::StopAll);
                s.r.run (4096);
                s.r.post (Command::Type::Launch, 0, scene);
                s.r.run (4096);
                expectWithinAbsoluteError (s.e().transport().bpm.load(), bpm, 1.0e-6, label + ": the engine plays the scene at that tempo");
            }
        }
        folder.deleteRecursively();
    }

    void convertFirst()
    {
        beginTest ("a loop still to convert goes first: rendered with its own chain, whatever its cell is by now");
        Plugins plugins;
        const auto folder = tempFolder ("convert");
        latentProject (folder, takeOn ("Latent", 9600));
        makeVersion3 (folder, [] (const juce::var& root)
        {
            trackIn (root, 0).setProperty ("fx", ProjectIO::fxStackToJson (eqOf (-6.0f)));
            trackIn (root, 0).setProperty ("plugins", juce::Array<juce::var> { Plugins::named ("Delay") });
        });
        Audio expected;
        {
            Session s;
            expect (s.open (folder), s.error);
            expected = s.clip (0, 0);
            expect (expected.size() == 2);
        }
        const auto original = filesIn (folder);
        const auto copy = folder.getSiblingFile (folder.getFileName() + "-copy");
        juce::String wav;
        {
            ProjectMigration::renderFault() = [] (const ProjectMigration::Bake&) { return true; };
            Session s;
            s.open (folder);
            ProjectMigration::renderFault() = nullptr;
            expect (! s.has (0, 0) && s.info.unloadedClips.size() == 1, "not installed dry");
            expect (s.info.convertedWithout.empty());
            expectEquals (ProjectMigration::openMessage (s.info),
                          juce::String ("These loops could not be converted and are not in the grid: Track 1, scene 1. "
                                        "They stay in the project and are converted when it is opened again."));
            expect (s.save (copy), s.error);
            expect (filesIn (folder) == original);
            const auto entry = clipEntry (projectIn (copy), 0, 0);
            wav = entry["file"].toString();
            expect (entry["convert"].isObject(), "still to convert");
            expect ((bool) entry["midi"].getProperty ("early", false), "its notes are known to be early");
            expect (wav.isNotEmpty() && copy.getChildFile (wav).existsAsFile(), "its recording came along");
        }
        // Its cell has other settings by now; read from a format 4 and from a format 3 file.
        const auto root = projectIn (copy);
        trackIn (root, 0).setProperty ("replayFx", false);
        trackIn (root, 0).setProperty ("playbackFx", ProjectIO::fxStackToJson (eqOf (3.0f)));
        trackIn (root, 0).removeProperty ("plugins");
        for (const int version : { 3, 4 })
        {
            const auto label = "format " + juce::String (version);
            root.getDynamicObject()->setProperty ("version", version);
            projectFile (copy).replaceWithText (juce::JSON::toString (root));
            Session s;
            expect (s.open (copy), s.error);
            expect (s.has (0, 0) && s.clip (0, 0) == expected, label + ": its own chain and plugins");
            const auto notes = s.notes (0, 0);
            expect (notes != nullptr, label);
            if (notes != nullptr)
            {
                expect (! notes->early, label);
                expectEquals (startOf (*notes, 60), onset (expected[0]), label + ": its notes are on their sound");
            }
            if (version == 4)
            {
                expect (s.save (copy), s.error);
                expect (! clipEntry (projectIn (copy), 0, 0).hasProperty ("convert"));
                expect (copy.getChildFile (wav).existsAsFile(), "the recording it was made from is not deleted");
                expect (! copy.getChildFile (ProjectIO::kBackupFolderNameV3).exists());
            }
        }
        folder.deleteRecursively();
        copy.deleteRecursively();
    }

    /** The project file's entries of loops that have no cell. */
    static juce::var waitingIn (const juce::File& folder) { return projectIn (folder).getProperty ("waitingClips", {}); }
    /** The one such entry (void: none, or more than one). */
    static juce::var waitingOne (const juce::File& folder)
    {
        const auto list = waitingIn (folder);
        return list.size() == 1 ? list[0] : juce::var();
    }

    void waitingLoops()
    {
        Plugins plugins;
        const auto old = tempFolder ("waiting");
        latentProject (old, takeOn ("Latent", 9600));
        makeVersion3 (old, [] (const juce::var& root)
        {
            trackIn (root, 0).setProperty ("fx", ProjectIO::fxStackToJson (eqOf (-6.0f)));
            clipEntry (root, 0, 0).getDynamicObject()->setProperty ("name", "Verse");
        });
        Audio expected;
        {
            Session s;
            expect (s.open (old), s.error);
            expected = s.clip (0, 0);
            expect (expected.size() == 2);
        }
        const auto fresh = burst (9600, 5000, 5400, 0.3f);
        const auto place = [] (const char* name) { return tempFolder (name).getChildFile ("project"); };
        // opened while its loop cannot be rendered, and saved with a new loop in that cell
        const auto failedOpen = [&] (Session& s, const juce::File& from)
        {
            ProjectMigration::renderFault() = [] (const ProjectMigration::Bake&) { return true; };
            s.open (from);
            ProjectMigration::renderFault() = nullptr;
        };
        const auto saveWithNewLoop = [&] (const juce::File& to)
        {
            Session s;
            failedOpen (s, old);
            expect (! s.has (0, 0) && s.info.unloadedClips.size() == 1);
            s.put (0, 0, fresh);
            expect (s.save (to), s.error);
        };

        beginTest ("a loop that could not be converted and whose cell has a new loop at the save: converted at the next open, in a free cell of its track");
        {
            const auto now = place ("cell");
            saveWithNewLoop (now);
            const auto waiting = waitingOne (now);
            expect (waiting["convert"].isObject() && waiting["midi"].isObject(), "the whole entry is in the project file");
            const auto wav = waiting["file"].toString();
            expect (wav.isNotEmpty() && now.getChildFile (wav).existsAsFile());
            Session s;
            expect (s.open (now), s.error);
            const auto newLoop = s.clip (0, 0);
            expect (! newLoop.empty() && onset (newLoop[0]) == 5000, "the new loop is in the cell it was recorded in");
            expect (s.clip (0, 1) == expected, "the old one in the next scene, with its own chain");
            expectEquals (s.info.clipNames[0][1], juce::String ("Verse"));
            expectEquals (s.e().transport().sceneLength[1].load(), (int64_t) 9600, "a scene that was empty takes its length");
            const auto notes = s.notes (0, 1);
            expect (notes != nullptr && startOf (*notes, 60) == onset (expected[0]), "and its notes on their sound");
            expectEquals (ProjectMigration::openMessage (s.info),
                          juce::String ("These loops could not be loaded before, and their cell is taken or gone. They are in a free cell now: "
                                        "Track 1, scene 1 (now in scene 2)."));
            // saved again: two ordinary loops, nothing waits
            expect (s.save (now), s.error);
            expect (waitingIn (now).isVoid() && projectIn (now)["clips"].size() == 2 && ! clipEntry (projectIn (now), 0, 1).hasProperty ("convert"));
            expect (now.getChildFile (wav).existsAsFile(), "the recording it was made from is not deleted");
            Session again;
            expect (again.open (now), again.error);
            expect (again.clip (0, 1) == expected && again.has (0, 0) && ! again.has (0, 2));
            expect (ProjectMigration::openMessage (again.info).isEmpty());
            now.getParentDirectory().deleteRecursively();
        }

        beginTest ("its cell is free again at the next save: it comes back there");
        {
            const auto now = place ("freed");
            saveWithNewLoop (now);
            Session s;
            failedOpen (s, now);
            expect (s.info.unloadedClips.size() == 1 && ! s.has (0, 1), "not converted this time either");
            expect (ProjectMigration::openMessage (s.info).contains ("not in the grid: Track 1, scene 1."));
            s.r.post (Command::Type::Clear, 0, 0);
            s.settle();
            expect (! s.has (0, 0));
            expect (s.save (now), s.error);
            Session again;
            expect (again.open (now), again.error);
            expect (again.clip (0, 0) == expected && ! again.has (0, 1));
            expect (ProjectMigration::openMessage (again.info).isEmpty());
            now.getParentDirectory().deleteRecursively();
        }

        beginTest ("no free cell: it waits through saves, Save As, undo and the recovery copy, is named at every open, and comes back when there is one");
        {
            const auto first = place ("full");
            {
                Session s;
                failedOpen (s, old);
                s.put (0, 0, fresh);
                s.e().setTrackSlots ({ 2, 0 }, 1);   // its track has one cell now
                s.settle();
                expect (s.save (first), s.error);
            }
            auto folder = first;
            juce::String wav;
            const juce::String told = "These loops have no free cell on their track and are not in the grid: Track 1, scene 1. They stay in the project. "
                                      "Clear a cell on that track, or add the track if it is gone, then save the project and open it again.";
            const auto check = [&] (const juce::File& in, const juce::String& label)
            {
                const auto waiting = waitingOne (in);
                expect (waiting["convert"].isObject() && waiting["name"].toString() == "Verse", label);
                wav = waiting["file"].toString();
                expect (wav.isNotEmpty() && in.getChildFile (wav).existsAsFile(), label + ": its recording is there");
            };
            check (folder, "saved");
            for (int pass = 0; pass < 3; ++pass)
            {
                const auto label = "pass " + juce::String (pass + 1);
                Session s;
                expect (s.open (folder), s.error);
                expect (s.has (0, 0) && s.info.unloadedClips.size() == 1, label);
                expectEquals (ProjectMigration::openMessage (s.info), told, label);
                // an edit, its undo and redo
                ProjectHistory history;
                expect (history.push (s.e(), s.info, s.error), s.error);
                s.put (1, 0, fresh);
                expect (history.push (s.e(), s.info, s.error), s.error);
                for (const bool redo : { false, true, false })
                {
                    expect (history.step (redo, s.e(), s.info, s.error), s.error);
                    s.settle();
                    expect (s.has (1, 0) == redo && s.info.unloadedClips.size() == 1, label + ": undo and redo keep it");
                }
                expect (s.save (folder), s.error);
                check (folder, label + ": saved in place");
                // the recovery copy a crash leaves
                ProjectDraft draft;
                expect (draft.capture (s.e(), s.info, folder.getSiblingFile ("drafts"), s.error), s.error);
                check (draft.folder(), label + ": recovery copy");
                expect (draft.capture (s.e(), s.info, folder.getSiblingFile ("drafts"), s.error), s.error);
                check (draft.folder(), label + ": recovery copy written again");
                // Save As, from the recovered copy: the next pass goes on from there
                Session recovered;
                expect (recovered.open (draft.folder()), recovered.error);
                expectEquals (ProjectMigration::openMessage (recovered.info), told, label);
                const auto next = first.getSiblingFile ("copy" + juce::String (pass));
                expect (recovered.save (next), recovered.error);
                check (next, label + ": Save As");
                folder = next;
            }
            {
                Session s;
                expect (s.open (folder), s.error);
                s.e().setTrackSlots ({ 2, 0 }, 3);
                s.settle();
                expect (s.save (folder), s.error);
                check (folder, "its own cell is still taken");
            }
            Session s;
            expect (s.open (folder), s.error);
            expect (s.has (0, 0) && s.clip (0, 1) == expected && s.info.unloadedClips.isEmpty(), "converted as on the first day");
            first.getParentDirectory().deleteRecursively();
        }

        beginTest ("its scene or its track is gone: a free cell of its track, or it waits until the track is there again");
        {
            const auto now = place ("gone");
            const auto moved = place ("moved");
            const auto root = projectIn (old);
            clipEntry (root, 0, 0).getDynamicObject()->setProperty ("scene", 2);
            const auto third = place ("third");
            expect (old.copyDirectoryTo (third));
            projectFile (third).replaceWithText (juce::JSON::toString (root));
            {
                Session s;
                failedOpen (s, third);
                s.e().setTrackSlots ({ 2, 0 }, 2);
                s.settle();
                expect (s.save (now), s.error);
                expect (waitingIn (now).size() == 1);
                // and without its track
                s.e().setTrackSlots ({ 2, 1 }, 2);
                s.settle();
                expect (! s.e().trackUsed (0));
                expect (s.save (moved), s.error);
                expect (waitingIn (moved).size() == 1);
            }
            {
                Session s;
                expect (s.open (now), s.error);
                expect (s.clip (0, 0) == expected && ! s.has (0, 1), "the first free cell");
                expect (ProjectMigration::openMessage (s.info).contains ("Track 1, scene 3 (now in scene 1)."));
            }
            for (int pass = 0; pass < 2; ++pass)
            {
                Session s;
                expect (s.open (moved), s.error);
                expect (! s.has (0, 0) && ! s.has (1, 0) && s.info.unloadedClips.size() == 1);
                expect (ProjectMigration::openMessage (s.info).contains ("not in the grid: Track 1, scene 3."));
                if (pass == 1)
                {
                    s.e().setTrackSlots ({ 2, 0 }, 2);
                    s.settle();
                }
                expect (s.save (moved), s.error);
                expect (waitingIn (moved).size() == 1);
            }
            Session s;
            expect (s.open (moved), s.error);
            expect (s.clip (0, 0) == expected, "the track is back, and so is the loop");
            for (const auto& folder : { now, moved, third })
                folder.getParentDirectory().deleteRecursively();
        }

        beginTest ("two loops kept from one cell are both kept, and a loop never takes the cell of another that waits");
        {
            const auto now = place ("two");
            saveWithNewLoop (now);
            const auto root = projectIn (now);
            auto* waiting = root["waitingClips"].getArray();
            expect (waiting != nullptr);
            if (waiting == nullptr)
                return;
            auto twin = (*waiting)[0].clone(), own = (*waiting)[0].clone();
            twin.getDynamicObject()->setProperty ("name", "Twin");
            own.getDynamicObject()->setProperty ("name", "Own");
            own.getDynamicObject()->setProperty ("scene", 1);
            waiting->add (twin);
            waiting->add (own);
            projectFile (now).replaceWithText (juce::JSON::toString (root));
            const auto again = place ("twoagain");
            {
                Session s;
                failedOpen (s, now);
                expectEquals (s.info.unloadedClips.size(), 3);
                s.r.post (Command::Type::Clear, 0, 0);
                s.settle();
                expect (s.save (again), s.error);
                expect (projectIn (again)["clips"].size() == 2 && waitingIn (again).size() == 1, "one entry for a cell");
            }
            Session s;
            expect (s.open (again), s.error);
            for (int scene = 0; scene < 3; ++scene)
                expect (s.clip (0, scene) == expected, "scene " + juce::String (scene + 1));
            expectEquals (s.info.clipNames[0][1], juce::String ("Own"));
            expectEquals (s.info.clipNames[0][2], juce::String ("Twin"));
            now.getParentDirectory().deleteRecursively();
            again.getParentDirectory().deleteRecursively();
        }

        beginTest ("kept through a save at another sample rate, it keeps its length");
        {
            const auto now = place ("rate");
            {
                Session s (2, 44100.0);
                failedOpen (s, old);
                s.put (0, 0, burst (8820, 4000, 4400));
                expect (s.save (now), s.error);
            }
            Session s;
            expect (s.open (now), s.error);
            expectEquals (s.r.length (0, 0), (int64_t) 9600, "the new loop, recorded at 44.1 kHz");
            expect (s.clip (0, 1) == expected, "the old one at the rate of its own recording, sample for sample");
            now.getParentDirectory().deleteRecursively();
        }
        old.deleteRecursively();
    }

    void noteShift()
    {
        beginTest ("notes move onto their sound: by the plugin's latency, and by the effects' when the loop was rendered");
        Plugins plugins;
        const auto folder = tempFolder ("notes");
        latentProject (folder, takeOn ("Latent", 9600));
        const auto withDelay = [] (const juce::var& root)
        { trackIn (root, 0).setProperty ("plugins", juce::Array<juce::var> { Plugins::named ("Delay") }); };
        makeVersion3 (folder, withDelay);
        {
            Session s;
            expect (s.open (folder), s.error);
            const auto clip = s.clip (0, 0);
            const auto notes = s.notes (0, 0);
            expect (clip.size() == 2 && notes != nullptr && notes->notes.size() == 2);
            if (clip.size() != 2 || notes == nullptr || notes->notes.size() != 2)
                return;
            expectEquals (onset (clip[0]), (int64_t) 2000 + kInsertLatency, "the rendered sound comes later");
            expectEquals (startOf (*notes, 60), onset (clip[0]), "and the note with it");
            expectEquals (startOf (*notes, 72), (int64_t) 9600 - 30 + kKeysLatency + kInsertLatency - 9600, "a note moved past the end comes round");
            expect (notes->controls.size() == 1 && notes->controls[0].at == 9600 - 10 + kKeysLatency + kInsertLatency, "a controller stays past it");
        }
        // Replay FX off: heard as recorded, only the instrument's latency
        makeVersion3 (folder, [] (const juce::var& root) { trackIn (root, 0).setProperty ("replayFx", false); });
        {
            Session s;
            expect (s.open (folder), s.error);
            expect (s.info.fxNotes.isEmpty(), s.info.fxNotes.joinIntoString ("\n"));
            expectEquals (onset (s.clip (0, 0)[0]), (int64_t) 2000);
            const auto notes = s.notes (0, 0);
            expect (notes != nullptr && startOf (*notes, 60) == 2000);
        }
        folder.deleteRecursively();

        beginTest ("a take of a built-in instrument moves only by the effects it was rendered through");
        {
            const auto builtIn = tempFolder ("builtin");
            {
                Session s;
                s.e().setTrackInstrument (0, createInstrument (InstrumentPresets::indexOf ("ep-tine")));
                s.settle();
                auto midi = takeOn ({}, 9600, 2000 + kKeysLatency);   // (no latency of its own)
                midi->instrument = "ep-tine";
                midi->macros = InstrumentPresets::get (InstrumentPresets::indexOf ("ep-tine")).macroDefaults;
                s.put (0, 0, burst (9600, 2000, 2400), midi);
                expect (s.save (builtIn), s.error);
            }
            makeVersion3 (builtIn, withDelay);
            Session s;
            expect (s.open (builtIn), s.error);
            const auto notes = s.notes (0, 0);
            expect (notes != nullptr && startOf (*notes, 60) == 2000 + kInsertLatency && ! notes->early);
            builtIn.deleteRecursively();
        }

        beginTest ("a plugin instrument that is missing: its notes stay marked early until an open finds it, and move once");
        {
            const auto old = tempFolder ("early");
            latentProject (old, takeOn ("Latent", 9600));
            makeVersion3 (old, withDelay);
            const auto now = old.getSiblingFile (old.getFileName() + "-copy");
            const auto check = [&] (const juce::File& from, bool here, int64_t start, bool early, const juce::String& label)
            {
                plugins.keysHere = here;
                Session s;
                expect (s.open (from), s.error);
                const auto notes = s.notes (0, 0);
                expect (notes != nullptr && notes->early == early, label);
                if (notes != nullptr)
                    expectEquals (startOf (*notes, 60), start, label);
                expect (s.save (now), s.error);
                expect (clipEntry (projectIn (now), 0, 0)["midi"].hasProperty ("early") == early, label + ": saved so");
            };
            const auto sound = (int64_t) 2000 + kInsertLatency;
            check (old, false, sound - kKeysLatency, true, "missing: moved by the effects only");
            check (now, false, sound - kKeysLatency, true, "still missing");
            check (now, true, sound, false, "found: on its sound");
            check (now, true, sound, false, "opened again: not moved again");
            old.deleteRecursively();
            now.deleteRecursively();
        }

        beginTest ("a take on another instrument than the cell's plugin is left alone");
        {
            MidiClip clip = *takeOn ("Other", 9600);
            const HostedKeys latent ("Latent", kKeysLatency, true);
            ProjectMigration::Track was;
            was.instrument = true;
            was.pluginInstrument = "Latent";
            ProjectMigration::alignNotes (clip, &latent, true, &was, 0);
            expect (startOf (clip, 60) == 2000 - kKeysLatency && ! clip.early);
            clip.instrumentName = "Latent and Latent";   // a layer with the knobs moved
            ProjectMigration::alignNotes (clip, &latent, true, &was, 0);
            expect (startOf (clip, 60) == 2000 && ! clip.early);
        }
    }

    void missingPieces()
    {
        beginTest ("loops converted without a plugin, an amp model or a cabinet IR are listed for the player");
        Plugins plugins;
        const auto folder = tempFolder ("missing");
        {
            Session s;
            for (int t = 0; t < 2; ++t)
                s.e().setTrackInstrument (t, std::make_unique<HostedKeys> ("Latent", kKeysLatency, true));
            s.settle();
            s.put (0, 0, burst (4800, 1000, 1400));
            s.put (0, 1, burst (4800, 1000, 1400));
            s.put (1, 0, burst (4800, 1000, 1400));
            expect (s.save (folder), s.error);
        }
        const auto ghost = [] (const juce::var& root)
        { trackIn (root, 0).setProperty ("plugins", juce::Array<juce::var> { Plugins::named ("Ghost") }); };
        makeVersion3 (folder, ghost);
        const juce::String one = "These loops were converted without Ghost: Track 1, scene 1; Track 1, scene 2. The original project is unchanged. "
                                 "Open it on a computer that has Ghost to convert them fully.";
        {
            Session s;
            expect (s.open (folder), s.error);
            expect (s.has (0, 0) && s.has (0, 1) && s.has (1, 0), "every loop is there");
            expectEquals (onset (s.clip (0, 0)[0]), (int64_t) 1000, "as it plays here without the plugin");
            expectEquals (ProjectMigration::missingMessage (s.info), one);
            // the list is this open's: the next project starts without it
            const auto fresh = tempFolder ("fresh");
            {
                Session other;
                expect (other.save (fresh), other.error);
            }
            expect (s.open (fresh), s.error);
            expect (ProjectMigration::missingMessage (s.info).isEmpty());
            fresh.deleteRecursively();
        }
        {
            // still to convert in a project of this version: converted here without the plugin, it is saved as a copy
            const auto later = tempFolder ("later");
            {
                ProjectMigration::renderFault() = [] (const ProjectMigration::Bake& bake) { return bake.scene == 1; };
                Session s;
                s.open (folder);
                ProjectMigration::renderFault() = nullptr;
                expect (ProjectMigration::missingMessage (s.info).contains ("without Ghost: Track 1, scene 1. The"), "only what was converted");
                expect (s.save (later), s.error);
            }
            Session s;
            expect (s.open (later), s.error);
            expect (s.has (0, 1) && ProjectMigration::missingMessage (s.info).contains ("without Ghost: Track 1, scene 2. The"));
            expect (s.info.saveAsCopy, "the project that can still convert it fully is not saved over");
            later.deleteRecursively();
        }
        makeVersion3 (folder, [&] (const juce::var& root)
        {
            ghost (root);
            auto amp = defaultFxSlot (FxType::Amp);
            amp.bypassed = false;
            amp.values[AmpParam::Voicing] = (float) kNamVoicing;
            amp.values[AmpParam::Model] = 7654321.0f;
            trackIn (root, 1).setProperty ("fx", ProjectIO::fxStackToJson ({ amp }));
        });
        {
            Session s;
            expect (s.open (folder), s.error);
            const auto text = ProjectMigration::missingMessage (s.info);
            expect (text.contains ("converted without Ghost: Track 1, scene 1; Track 1, scene 2."), text);
            expect (text.contains ("converted without the amp model (NAM file): Track 2, scene 1."), text);
            expect (text.endsWith ("The original project is unchanged. Open it on a computer that has them to convert them fully."), text);
            // one window for all that must not pass unseen
            s.info.unconverted.emplace_back (3, 1);
            s.info.flattenedStacks.emplace_back (2, 0);
            const auto shown = ProjectMigration::openMessage (s.info);
            expect (shown.contains ("not in the grid: Track 4, scene 2.") && shown.contains ("one loop each now: Track 3, scene 1.") && shown.endsWith (text), shown);
        }
        folder.deleteRecursively();
    }

    void brokenPlugins()
    {
        beginTest ("a plugin that breaks down while a loop is converted is left out of the whole loop and named; one that cannot be named leaves the loop to convert");
        Plugins plugins;
        const auto folder = tempFolder ("broken");
        {
            Session s;
            s.e().setTrackInstrument (0, std::make_unique<HostedKeys> ("Latent", kKeysLatency, true));
            s.settle();
            s.put (0, 0, burst (4800, 1000, 4000));
            expect (s.save (folder), s.error);
        }
        const auto openWith = [&] (Session& s, const char* plugin)
        {
            makeVersion3 (folder, [plugin] (const juce::var& root)
            { trackIn (root, 0).setProperty ("plugins", juce::Array<juce::var> { Plugins::named (plugin) }); });
            s.open (folder);
        };
        Session without, s;
        openWith (without, "Ghost");
        openWith (s, "Breaks");
        expect (s.has (0, 0) && s.info.unconverted.empty());
        const auto wanted = without.clip (0, 0), now = s.clip (0, 0);
        expect (wanted.size() == 2 && now.size() == 2 && wanted[0].size() == now[0].size());
        if (wanted.size() == 2 && now.size() == 2 && wanted[0].size() == now[0].size())
        {
            int bad = 0;
            for (size_t c = 0; c < 2; ++c)
                for (size_t i = 0; i < now[c].size(); ++i)
                    bad += std::abs (now[c][i] - wanted[c][i]) > 1.0e-6f ? 1 : 0;
            expectEquals (bad, 0, "all of it without the plugin, not from the sample it broke down at");
        }
        expectEquals (ProjectMigration::missingMessage (s.info),
                      juce::String ("These loops were converted without a working Breaks: Track 1, scene 1. The original project is unchanged. "
                                    "Open it on a computer that has a working Breaks to convert them fully."));
        expect (s.info.saveAsCopy);
        for (const auto* plugin : { "Nameless", "NaN" })
        {
            Session waits;
            openWith (waits, plugin);
            expect (! waits.has (0, 0) && waits.info.unloadedClips.size() == 1, plugin);
            expect (ProjectMigration::openMessage (waits.info).contains ("could not be converted and are not in the grid: Track 1, scene 1."), plugin);
        }
        folder.deleteRecursively();
    }

    void backups()
    {
        Plugins plugins;
        beginTest ("a backup that cannot be made fails the save and changes nothing");
        {
            const auto folder = tempFolder ("nobackup");
            latentProject (folder, nullptr);
            makeVersion3 (folder, [] (const juce::var& root) { trackIn (root, 0).setProperty ("fx", ProjectIO::fxStackToJson (eqOf (-6.0f))); });
            Session s;
            expect (s.open (folder), s.error);
            // what a cut-off save left under the staging name cannot be removed
            const auto partial = folder.getChildFile (juce::String (ProjectIO::kBackupFolderNameV3) + ".partial");
            expect (partial.createDirectory().wasOk() && partial.getChildFile ("held.wav").replaceWithText ("held"));
            const auto before = filesIn (folder);
            expect (partial.setReadOnly (true, true));
            expect (! s.save (folder), "the save fails");
            expect (s.error.contains ("Cannot keep a backup of the older project") && s.error.contains ("Nothing was saved"), s.error);
            expect (partial.setReadOnly (false, true));
            expect (filesIn (folder) == before, "the project and its audio are as they were");
            expect (! folder.getChildFile (ProjectIO::kBackupFolderNameV3).exists());
            // with nothing in the way the same session saves, with a whole backup
            expect (s.save (folder), s.error);
            expect (! partial.exists() && folder.getChildFile (ProjectIO::kBackupFolderNameV3).isDirectory());
            folder.deleteRecursively();
        }

        beginTest ("the backup of a format 2 project keeps its audio folder and opens to the same loops");
        {
            const auto folder = tempFolder ("v2");
            latentProject (folder, nullptr);
            expect (folder.getChildFile ("audio").createDirectory().wasOk());
            makeVersion3 (folder, [&] (const juce::var& root)
            {
                root.getDynamicObject()->setProperty ("version", 2);
                trackIn (root, 0).setProperty ("fx", ProjectIO::fxStackToJson (eqOf (-6.0f)));
                const auto entry = clipEntry (root, 0, 0);
                const auto name = entry["file"].toString();
                expect (folder.getChildFile (name).moveFileTo (folder.getChildFile ("audio").getChildFile (name)));
                entry.getDynamicObject()->setProperty ("file", "audio/" + name);
            });
            const auto original = filesIn (folder);
            Session s;
            expect (s.open (folder), s.error);
            expect (filesIn (folder) == original);
            const auto loop = s.clip (0, 0);
            expect (loop.size() == 2 && s.save (folder), s.error);
            const auto backup = folder.getChildFile (ProjectIO::kBackupFolderNameV3);
            expect (filesIn (backup) == original);
            Session again;
            expect (again.open (backup) && again.clip (0, 0) == loop, again.error);
            folder.deleteRecursively();
        }
    }

    void stacksAndLiveFx()
    {
        beginTest ("a loop stack that has to be rendered becomes one loop with its sound; the player is told where the layers are");
        Plugins plugins;
        const auto folder = tempFolder ("stack");
        {
            Session s;
            s.e().setTrackInstrument (0, std::make_unique<HostedKeys> ("Latent", kKeysLatency, true));
            s.settle();
            s.put (0, 1, burst (4800, 1000, 1400, 0.2f));
            s.put (1, 1, burst (4800, 3000, 3400, 0.2f));
            expect (LoopStacks::dropScene (s.e(), s.info, 1, 0, 0, s.error), s.error);
            s.settle();
            expect (s.info.loopStacks[0][0] != nullptr);
            expect (s.save (folder), s.error);
        }
        makeVersion3 (folder, [] (const juce::var& root)
        {
            trackIn (root, 0).setProperty ("plugins", juce::Array<juce::var> { Plugins::named ("Half") });
            trackIn (root, 0).setProperty ("liveFx", false);
        });
        expect (clipEntry (projectIn (folder), 0, 0).hasProperty ("stack"));
        const auto original = filesIn (folder);
        Session dry, s;
        {
            // the same project with Replay FX off: the stack as it is, its layers kept
            const auto off = tempFolder ("stackoff");
            expect (folder.copyDirectoryTo (off));
            makeVersion3 (off, [] (const juce::var& root) { trackIn (root, 0).setProperty ("replayFx", false); });
            expect (dry.open (off), dry.error);
            expect (dry.info.loopStacks[0][0] != nullptr && dry.has (0, 0));
            expect (! dry.info.fxNotes.joinIntoString ("\n").contains ("Live FX is off"));
            off.deleteRecursively();
        }
        expect (s.open (folder), s.error);
        expect (s.has (0, 0) && s.info.loopStacks[0][0] == nullptr, "one plain loop");
        const auto told = s.info.fxNotes.joinIntoString ("\n");
        expectEquals (ProjectMigration::openMessage (s.info),
                      juce::String ("These loop stacks are one loop each now: Track 1, scene 1. Their separate layers stay in the original project."));
        expect (told.contains ("Track 1, scene 1: Live FX is off, so new takes are recorded without its effects"), told);
        const auto was = dry.clip (0, 0), now = s.clip (0, 0);
        expect (was.size() == 2 && now.size() == 2);
        if (was.size() == 2 && now.size() == 2)
            for (const size_t i : { (size_t) 1200, (size_t) 3200 })
                expectWithinAbsoluteError (now[0][i], was[0][i - (size_t) kInsertLatency] * 0.5f, 1.0e-5f, "every layer is in it, through the plugin");
        expect (filesIn (folder) == original);

        {
            // still to convert in a project of this version: that one keeps the layers, so it is not saved over
            const auto later = tempFolder ("stacklater");
            {
                ProjectMigration::renderFault() = [] (const ProjectMigration::Bake&) { return true; };
                Session waits;
                waits.open (folder);
                ProjectMigration::renderFault() = nullptr;
                expect (! waits.has (0, 0) && waits.save (later), waits.error);
            }
            Session converted;
            expect (converted.open (later), converted.error);
            expect (converted.has (0, 0) && converted.info.convertedWithout.empty());
            expectEquals ((int) converted.info.flattenedStacks.size(), 1);
            expect (converted.info.saveAsCopy, "the separate layers are only in the original project");
            later.deleteRecursively();
        }
        folder.deleteRecursively();
    }
};

static ProjectFormat4Test projectFormat4Test;
} // namespace
