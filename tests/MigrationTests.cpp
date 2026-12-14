// Opening a LoopMind 4 project (format version 1) in LoopMind 5 (docs/INPUT-FX.md "Project
// format 2 and migration"): its dry loops are rendered once through the effects they played
// through and sound as they did, the LoopMind 4 project is kept in a backup folder by the first
// save, projects without loops just open, and a newer format is refused before anything is reset.

#include "TestRig.h"
#include "engine/AmpCab.h"
#include "engine/MixerFx.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"
#include "model/ProjectMigration.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <map>

namespace
{
using namespace lmtest;

constexpr double kRate = 48000.0;

const FxStackConfig& factoryStack (const char* name)
{
    const auto& factory = FxPresets::factory();
    const auto found = std::find_if (factory.begin(), factory.end(), [name] (const FxPreset& p) { return p.name == name; });
    jassert (found != factory.end());
    return found->stack;
}

juce::File tempFolder (const char* name)
{
    const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile (name, "");
    folder.createDirectory();
    return folder;
}

/** A DI guitar of sorts: plucked notes that ring out, `seed` moves the pitch and the rhythm. */
std::vector<float> plucks (int64_t length, int seed, float level)
{
    std::vector<float> out ((size_t) length);
    const auto note = 6000 + 1500 * (seed % 3);
    const auto pitch = 110.0 * (1.0 + 0.25 * (double) seed);
    for (int64_t n = 0; n < length; ++n)
    {
        const auto t = (double) (n % note);
        const auto envelope = std::exp (-t / 2500.0) * std::min (1.0, t / 48.0);
        const auto phase = 2.0 * juce::MathConstants<double>::pi * pitch * (double) n / kRate;
        out[(size_t) n] = level * (float) (envelope * (std::sin (phase) + 0.3 * std::sin (2.0 * phase + 0.5)));
    }
    return out;
}

using Audio = std::vector<std::vector<float>>;

/** How LoopMind 4 played a dry loop, written out here on its own: the loop's layers averaged,
    then the track's replay rack (a MixerFxPlayback starting from silence at the host tempo),
    round and round until its tails have wrapped the seam for `seconds`; the pass after that is
    what was heard. `block`: the size of the blocks the rack is run in. Stereo out. */
Audio playedByLoopMind4 (const Audio& dry, int layers, const FxStackConfig& stack, double bpm, int block = 512,
                         double seconds = 12.0)
{
    const auto length = (int64_t) dry[0].size();
    const auto& dryRight = dry[dry.size() > 1 ? 1 : 0];
    MixerFxPlayback rack;
    rack.prepare (kRate, 512);
    rack.setState ({});
    rack.setHostTempo (bpm);
    FxState state;
    state.count = std::min ((int) stack.size(), kMaxFxSlots);
    for (int i = 0; i < state.count; ++i)
        state.slots[(size_t) i] = stack[(size_t) i];
    const auto passes = std::max<int64_t> (1, (int64_t) std::ceil (seconds * kRate / (double) length));
    Audio out (2, std::vector<float> ((size_t) length, 0.0f));
    std::vector<float> left ((size_t) block), right ((size_t) block);
    for (int64_t pass = 0; pass <= passes; ++pass)
        for (int64_t start = 0; start < length; start += block)
        {
            const auto n = (int) std::min<int64_t> (block, length - start);
            for (int i = 0; i < n; ++i)
            {
                left[(size_t) i] = dry[0][(size_t) (start + i)] / (float) layers;
                right[(size_t) i] = dryRight[(size_t) (start + i)] / (float) layers;
            }
            float* channels[] { left.data(), right.data() };
            rack.setState (state);
            rack.process (channels, 2, n);
            if (pass == passes)
            {
                std::copy_n (left.data(), n, out[0].data() + start);
                std::copy_n (right.data(), n, out[1].data() + start);
            }
        }
    return out;
}

double rmsOf (const std::vector<float>& x)
{
    double sum = 0.0;
    for (auto v : x)
        sum += (double) v * (double) v;
    return std::sqrt (sum / (double) std::max<size_t> (1, x.size()));
}

double worstDifference (const std::vector<float>& a, const std::vector<float>& b)
{
    if (a.size() != b.size())
        return 1.0e9;
    double worst = 0.0;
    for (size_t i = 0; i < a.size(); ++i)
        worst = std::max (worst, (double) std::abs (a[i] - b[i]));
    return worst;
}

/** The project file in `folder` rewritten as LoopMind 4 wrote it: format version 1, no input
    chain, no clip marked as carrying its effects. `edit` then puts the per-track FX in. */
juce::String makeVersion1 (const juce::File& folder, const std::function<void (juce::Array<juce::var>& tracks)>& edit)
{
    const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
    auto root = juce::JSON::parse (file.loadFileAsString());
    auto* object = root.getDynamicObject();
    object->setProperty ("format", "LoopMind");
    object->setProperty ("version", 1);
    object->removeProperty ("requires");
    object->removeProperty ("inputFx");
    if (auto* clips = root.getProperty ("clips", {}).getArray())
        for (auto& clip : *clips)
            clip.getDynamicObject()->removeProperty ("printedFx");
    if (auto* tracks = root.getProperty ("tracks", {}).getArray())
    {
        for (auto& track : *tracks)
        {
            // every LoopMind 4 track saved its FX switches
            auto* t = track.getDynamicObject();
            if (! t->hasProperty ("liveFx"))        t->setProperty ("liveFx", true);
            if (! t->hasProperty ("replayFx"))      t->setProperty ("replayFx", true);
            if (! t->hasProperty ("replayFxChanges")) t->setProperty ("replayFxChanges", true);
        }
        if (edit)
            edit (*tracks);
    }
    const auto text = juce::JSON::toString (root);
    file.replaceWithText (text);
    return file.loadFileAsString();
}

void setTrackFx (juce::Array<juce::var>& tracks, int track, const FxStackConfig& stack)
{
    tracks.getReference (track).getDynamicObject()->setProperty ("fx", ProjectIO::fxStackToJson (stack));
}

void setSceneFx (juce::Array<juce::var>& tracks, int track, int scene, const FxStackConfig& stack)
{
    auto* entry = new juce::DynamicObject();
    entry->setProperty ("scene", scene);
    entry->setProperty ("fx", ProjectIO::fxStackToJson (stack));
    juce::Array<juce::var> list;
    list.add (juce::var (entry));
    tracks.getReference (track).getDynamicObject()->setProperty ("sceneFx", list);
}

std::map<juce::String, juce::MemoryBlock> audioFiles (const juce::File& folder)
{
    std::map<juce::String, juce::MemoryBlock> files;
    for (const auto& file : folder.getChildFile ("audio").findChildFiles (juce::File::findFiles, false, "*.wav"))
        file.loadFileAsData (files[file.getFileName()]);
    return files;
}

Audio clipOf (const Rig& r, int track, int scene)
{
    Audio audio;
    for (int c = 0; c < r.slot (track, scene).channels.load(); ++c)
        audio.push_back (r.copyClip (track, scene, c));
    return audio;
}

struct DryLoop
{
    int track, scene, layers;
    Audio audio;
};

class ProjectMigrationTest : public juce::UnitTest
{
public:
    ProjectMigrationTest() : juce::UnitTest ("ProjectMigration", "LoopMind") {}

    void runTest() override
    {
        const auto& crunch = factoryStack ("Crunch");
        const auto& lead = factoryStack ("Lead");
        const auto& ambient = factoryStack ("Ambient");

        beginTest ("which LoopMind 4 loops are rendered: the ones that played through effects");
        {
            using ProjectMigration::Fate;
            ProjectMigration::Track track;
            track.fx = trackChain();   // every slot off
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::MarkFinal, "a dry track: the loop is final as it is");
            track.fx = crunch;
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::Print);
            expect (ProjectMigration::fateOf (track, 0, true, false) == Fate::MarkFinal, "already printed by an older LoopMind: never twice");
            track.replayFx = false;
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::MarkFinal, "Replay FX off: it was heard as recorded");
            track.replayFx = true;
            track.fx = trackChain();
            track.scenes[2] = lead;
            expect (ProjectMigration::fateOf (track, 2, false, false) == Fate::Print, "a scene with a chain of its own");
            expect (ProjectMigration::fateOf (track, 1, false, false) == Fate::MarkFinal, "the other scenes: the track's");
            expect (ProjectMigration::fateOf (track, 1, false, true) == Fate::Print, "recorded effect changes are replayed");
            track.replayFxChanges = false;
            expect (ProjectMigration::fateOf (track, 1, false, true) == Fate::MarkFinal, "unless the track did not replay them");
            track.scenes[2].reset();
            juce::Array<juce::var> plugin;
            plugin.add (juce::var ("a plugin"));
            track.plugins = plugin;
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::Print, "a track with plugins only");
            track.instrument = true;
            track.fx = crunch;
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::Keep, "an instrument track keeps its FX and its dry loops");
            track.scenes[3] = lead;
            expect (ProjectMigration::fateOf (track, 3, false, false) == Fate::Print,
                    "its scene with a chain of its own is printed: scenes have no chains any more");

            // the track whose sound the input chain starts from
            std::vector<ProjectMigration::Track> tracks (3);
            expectEquals (ProjectMigration::inputSource (tracks), 0);
            tracks[0].instrument = true;
            tracks[1].monitor = false;
            expectEquals (ProjectMigration::inputSource (tracks), 2, "the audio track that monitors");
            tracks[2].monitor = false;
            expectEquals (ProjectMigration::inputSource (tracks), 1, "else the lowest audio track");
            tracks[1].instrument = tracks[2].instrument = true;
            expectEquals (ProjectMigration::inputSource (tracks), -1);
            expectEquals (ProjectMigration::inputSource ({}), -1);
        }

        // ---- a LoopMind 4 project with dry loops on three tracks
        //   track 1: Crunch; its scene 2 has a chain of its own (Lead)
        //   track 2: Ambient, a loop of two layers
        //   track 3: no effects
        const auto folder = tempFolder ("LoopMindMigration");
        std::vector<DryLoop> loops;
        loops.push_back ({ 0, 0, 1, { plucks (24000, 0, 0.30f) } });
        loops.push_back ({ 0, 1, 1, { plucks (30000, 1, 0.25f), plucks (30000, 2, 0.20f) } });   // a stereo take
        loops.push_back ({ 1, 0, 2, { plucks (19200, 3, 0.50f) } });
        loops.push_back ({ 2, 0, 1, { plucks (12000, 4, 0.20f) } });
        const auto stackOf = [&] (const DryLoop& loop) -> const FxStackConfig&
        {
            return loop.track == 1 ? ambient : loop.scene == 1 ? lead : crunch;
        };
        juce::String error;
        {
            Rig r (kRate, 5.0, 0, 3);
            for (const auto& loop : loops)
            {
                const float* channels[2] { loop.audio[0].data(), loop.audio[loop.audio.size() - 1].data() };
                expect (r.engine->installClip (loop.track, loop.scene, channels, (int) loop.audio.size(),
                                               (int64_t) loop.audio[0].size(), 0.0, loop.layers));
                r.block (64);
            }
            ProjectInfo info;
            info.trackNames[0] = "Guitar";
            r.engine->trackParams (0).inputTrim.store (1.5f);
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
        }
        const auto version1 = makeVersion1 (folder, [&] (juce::Array<juce::var>& tracks)
        {
            setTrackFx (tracks, 0, crunch);
            setSceneFx (tracks, 0, 1, lead);
            setTrackFx (tracks, 1, ambient);
        });
        const auto dryFiles = audioFiles (folder);
        expectEquals ((int) dryFiles.size(), 4);
        const auto bpm = (double) juce::JSON::parse (version1).getProperty ("bpm", 120.0);
        const auto backup = folder.getChildFile (ProjectIO::kBackupFolderName);

        Rig opened (kRate, 5.0, 0, 3);
        ProjectInfo openedInfo;
        std::map<std::pair<int, int>, Audio> rendered;

        beginTest ("a LoopMind 4 project: each dry loop is rendered once through the chain it played through and sounds as it did");
        {
            auto& r = opened;
            auto& info = openedInfo;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            expectEquals (r.engine->transport().numTracks.load(), 3);

            for (const auto& loop : loops)
            {
                const auto label = "track " + juce::String (loop.track + 1) + ", scene " + juce::String (loop.scene + 1);
                expect (r.state (loop.track, loop.scene) != ClipState::Empty, label);
                if (r.state (loop.track, loop.scene) == ClipState::Empty)
                    continue;
                ClipSnapshot snap;
                expect (r.engine->readClip (loop.track, loop.scene, snap) && snap.audio->printedFx, label + ": the loop carries its sound");
                expectEquals ((juce::int64) snap.length, (juce::int64) loop.audio[0].size(), label);
                expectEquals (snap.layerCount, loop.layers, label + ": its layers are kept (an overdub averages as before)");
                const auto clip = clipOf (r, loop.track, loop.scene);
                rendered[{ loop.track, loop.scene }] = clip;
                if (loop.track == 2)
                {
                    // no effects: not rendered, the same samples
                    expectEquals ((int) clip.size(), 1, label);
                    expect (clip[0] == loop.audio[0], label + ": a loop that played dry is untouched");
                    continue;
                }

                // the clip plays at 1 / layers: what is heard is the clip over its layer count
                expectEquals ((int) clip.size(), 2, label + ": the effects are stereo");
                if (clip.size() != 2)
                    continue;
                auto heard = clip;
                for (auto& channel : heard)
                    for (auto& v : channel)
                        v /= (float) loop.layers;
                const auto reference = playedByLoopMind4 (loop.audio, loop.layers, stackOf (loop), bpm);
                const auto level = rmsOf (reference[0]);
                const auto worst = std::max (worstDifference (heard[0], reference[0]), worstDifference (heard[1], reference[1]));
                logMessage (label + ": played " + juce::String (20.0 * std::log10 (std::max (1.0e-12, level)), 1)
                            + " dBFS rms, worst sample difference " + juce::String (worst, 9));
                expectGreaterThan (level, 0.005, label + ": the reference is not silence");
                expectGreaterThan (worstDifference (reference[0], loop.audio[0]), 0.01, label + ": the chain changes the sound");
                expectLessThan (worst, 2.0e-6, label + ": sample for sample what LoopMind 4 played");

                // and against the rack run as the audio device ran it (small blocks): the same
                // sound, to well below anything audible
                const auto live = playedByLoopMind4 (loop.audio, loop.layers, stackOf (loop), bpm, 64);
                std::vector<float> difference (heard[0].size());
                for (size_t i = 0; i < difference.size(); ++i)
                    difference[i] = heard[0][i] - live[0][i];
                const auto relative = 20.0 * std::log10 (std::max (1.0e-12, rmsOf (difference)) / std::max (1.0e-12, rmsOf (live[0])));
                logMessage (label + ": against 64-sample blocks " + juce::String (relative, 1) + " dB");
                expectLessThan (relative, -60.0, label + ": the same as the live replay rack");
            }

            // the scene's own chain was used for the loop in that scene, not the track's
            if (rendered.count ({ 0, 1 }) != 0 && rendered[{ 0, 1 }].size() == 2)
            {
                const auto wrong = playedByLoopMind4 (loops[1].audio, 1, crunch, bpm);
                expectGreaterThan (worstDifference (rendered[{ 0, 1 }][0], wrong[0]), 0.005,
                                   "scene 2 was rendered through its own chain");
            }

            // the looper is the new model: one input chain with track 1's sound, no track FX
            expect (info.inputFxLoaded);
            expect (info.inputFx == crunch, "the input chain starts from the live track's sound");
            expect (ProjectIO::liveInputFx (*r.engine, info) == crunch);
            expectEquals (r.engine->getBoardTrim(), 1.5f, "with that track's input trim");
            expectEquals (r.engine->trackParams (0).inputTrim.load(), 1.0f);
            for (int t = 0; t < kMaxTracks; ++t)
                expect (fxStackIsDry (info.trackFx[(size_t) t]) && r.engine->getTrackChain (t) == nullptr);
            expectEquals (info.trackNames[0], juce::String ("Guitar"));

            // and the user is told, once
            const auto notes = info.fxNotes.joinIntoString ("\n");
            expect (info.fxNotes.size() >= 1 && info.fxNotes[0].contains ("3 loops were rendered"), notes);
            expect (info.fxNotes[0].contains (ProjectIO::kBackupFolderName), notes);
            expect (notes.contains ("Track 2 had effects of its own"), notes);
            expect (! notes.contains ("could not"), notes);

            // what is heard: the loop of two layers plays at the level it had
            for (int t = 0; t < 3; ++t)
                r.engine->trackParams (t).monitor.store (false);
            r.post (Command::Type::StopAll);
            r.run (4096);
            r.post (Command::Type::Launch, 1, 0);
            r.run (19200 * 2);
            std::vector<float> out;
            r.onBlock = [&] (int n) { out.insert (out.end(), r.out[0].begin(), r.out[0].begin() + n); };
            r.run (19200);
            r.onBlock = nullptr;
            out.resize (19200);
            const auto reference = playedByLoopMind4 (loops[2].audio, 2, ambient, bpm);
            expectWithinAbsoluteError (rmsOf (out) / rmsOf (reference[0]), 1.0, 0.01, "one cycle of the engine's output against LoopMind 4's");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("opening changes nothing on disk; the first save keeps the LoopMind 4 project, whole, in a backup folder");
        {
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            expect (file.loadFileAsString() == version1, "the project file is as LoopMind 4 left it");
            expect (audioFiles (folder) == dryFiles, "and so is its audio");
            expect (! backup.exists(), "no backup before a save");

            expect (ProjectIO::save (*opened.engine, openedInfo, folder, error), error);
            expect (backup.isDirectory(), "the backup folder");
            expect (backup.getChildFile (ProjectIO::kProjectFileName).loadFileAsString() == version1,
                    "the LoopMind 4 project file, byte for byte");
            const auto kept = audioFiles (backup);
            expectEquals ((int) kept.size(), (int) dryFiles.size());
            for (const auto& [fileName, data] : dryFiles)
            {
                const auto found = kept.find (fileName);
                expect (found != kept.end() && found->second == data, fileName + ": the dry recording is kept");
            }

            const auto saved = juce::JSON::parse (file.loadFileAsString());
            expectEquals (saved.getProperty ("format", "").toString(), juce::String (ProjectIO::kFormat));
            expectEquals ((int) saved.getProperty ("version", 0), ProjectIO::kFormatVersion);
            expect (saved.getProperty ("inputFx", {}).getProperty ("fx", {}).isArray());
            const auto* clips = saved.getProperty ("clips", {}).getArray();
            expect (clips != nullptr && clips->size() == 4);
            if (clips != nullptr)
                for (const auto& clip : *clips)
                    expect ((bool) clip.getProperty ("printedFx", false), "every loop is saved as carrying its sound");

            // a later save makes no second backup
            expect (ProjectIO::save (*opened.engine, openedInfo, folder, error), error);
            expect (! folder.getChildFile (juce::String (ProjectIO::kBackupFolderName) + "-2").exists());
            expect (backup.getChildFile (ProjectIO::kProjectFileName).loadFileAsString() == version1);
        }

        beginTest ("the saved project opens as it is: nothing is rendered a second time");
        {
            Rig r (kRate, 5.0, 0, 3);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            expect (info.fxNotes.isEmpty(), info.fxNotes.joinIntoString ("\n"));
            expect (info.inputFx == crunch && info.inputFxLoaded);
            expectEquals (r.engine->getBoardTrim(), 1.5f);
            for (const auto& loop : loops)
            {
                const auto label = "track " + juce::String (loop.track + 1) + ", scene " + juce::String (loop.scene + 1);
                expect (r.state (loop.track, loop.scene) != ClipState::Empty, label);
                if (r.state (loop.track, loop.scene) == ClipState::Empty)
                    continue;
                expect (clipOf (r, loop.track, loop.scene) == rendered[{ loop.track, loop.scene }], label + ": the same samples");
                expectEquals (r.slot (loop.track, loop.scene).layerCount.load(), loop.layers, label);
            }
        }

        beginTest ("the backup is a complete LoopMind 4 project: it opens to the same loops");
        {
            const auto root = juce::JSON::parse (backup.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
            expectEquals (root.getProperty ("format", "").toString(), juce::String ("LoopMind"), "the format LoopMind 4 reads");
            Rig r (kRate, 5.0, 0, 3);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, backup, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            for (const auto& loop : loops)
                if (r.state (loop.track, loop.scene) != ClipState::Empty)
                    expect (clipOf (r, loop.track, loop.scene) == rendered[{ loop.track, loop.scene }],
                            "track " + juce::String (loop.track + 1) + ", scene " + juce::String (loop.scene + 1));
                else
                    expect (false, "a loop is missing from the backup");
            expect (info.inputFx == crunch);
        }
        folder.deleteRecursively();

        beginTest ("a LoopMind 4 project with no loops: the track FX go, the input chain starts from the live track's sound");
        {
            const auto noLoops = tempFolder ("LoopMindMigrationNoLoops");
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                expect (ProjectIO::save (*r.engine, info, noLoops, error), error);
            }
            const auto text = makeVersion1 (noLoops, [&] (juce::Array<juce::var>& tracks)
            {
                setTrackFx (tracks, 0, lead);
                setTrackFx (tracks, 1, lead);   // the sound + Track carried over in LoopMind 4
            });
            // a folder of that name is already there (the user's own): it is never written into
            const auto taken = noLoops.getChildFile (ProjectIO::kBackupFolderName);
            expect (taken.createDirectory().wasOk() && taken.getChildFile ("mine.txt").replaceWithText ("keep"));

            Rig r (kRate, 5.0, 0, 2);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, noLoops, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            expect (info.inputFxLoaded && info.inputFx == lead);
            expect (info.fxNotes.isEmpty(), info.fxNotes.joinIntoString ("\n"));
            for (int t = 0; t < kMaxTracks; ++t)
                expect (fxStackIsDry (info.trackFx[(size_t) t]) && r.engine->getTrackChain (t) == nullptr);
            expect (r.engine->recordsBoardInput (0) && r.engine->recordsBoardInput (1));
            // the board has it: a preset recall lands on the input chain
            BoardController controller (*r.engine, info, juce::File());
            controller.projectChanged();
            expect (! controller.loadStartupSound(), "the project brought its sound: the default does not replace it");
            expectEquals (controller.soundName(), juce::String ("Lead"));

            expect (ProjectIO::save (*r.engine, info, noLoops, error), error);
            const auto second = noLoops.getChildFile (juce::String (ProjectIO::kBackupFolderName) + "-2");
            expect (second.getChildFile (ProjectIO::kProjectFileName).loadFileAsString() == text, "the LoopMind 4 project file is kept");
            expectEquals (taken.getChildFile ("mine.txt").loadFileAsString(), juce::String ("keep"));
            expectEquals (taken.getNumberOfChildFiles (juce::File::findFilesAndDirectories), 1);
            noLoops.deleteRecursively();
        }

        beginTest ("a LoopMind 4 project of instrument tracks: they keep their FX and dry loops; the input chain takes the app's default sound");
        {
            const auto keysFolder = tempFolder ("LoopMindMigrationKeys");
            const auto dry = plucks (9600, 5, 0.3f);
            FxStackConfig keysFx;
            {
                Rig r (kRate, 5.0, 0, 1);
                ProjectInfo info;
                expect (InstrumentTracks::chooseSlot (*r.engine, info, 0, InstrumentPresets::indexOf ("grand")));
                info.trackFx[0][(size_t) TrackSlot::Delay].bypassed = false;
                info.applyFxStack (*r.engine, MixerStripKind::Track, 0);
                keysFx = info.trackFx[0];
                const float* channels[] { dry.data() };
                expect (r.engine->installClip (0, 0, channels, 1, (int64_t) dry.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, keysFolder, error), error);
            }
            makeVersion1 (keysFolder, nullptr);

            Rig r (kRate, 5.0, 0, 1);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, keysFolder, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            expect (r.engine->getTrackInstrument (0) != nullptr);
            expect (info.trackFx[0] == keysFx && r.engine->getTrackChain (0) != nullptr, "the instrument's FX");
            ClipSnapshot snap;
            expect (r.engine->readClip (0, 0, snap) && ! snap.audio->printedFx, "its loop still plays through them");
            expect (r.copyClip (0, 0) == dry, "and is the dry recording");
            expect (info.fxNotes.isEmpty(), info.fxNotes.joinIntoString ("\n"));
            expect (! info.inputFxLoaded && fxStackIsDry (info.inputFx), "no audio track: no sound to start from");
            BoardController controller (*r.engine, info, juce::File());
            controller.projectChanged();
            expect (controller.loadStartupSound());
            expect (info.inputFx == factoryStack ("Clean"), "the saved default, else Clean");
            keysFolder.deleteRecursively();
        }

        beginTest ("recorded effect changes are rendered where they happened; a loop that cannot be rendered is reported and left as recorded");
        {
            // the first half through -12 dB, the second through 0 dB
            Audio audio { std::vector<float> (48000, 0.5f) };
            auto gain = defaultFxSlot (FxType::Gain);
            gain.bypassed = false;
            FxState quiet, loud;
            quiet.count = loud.count = 1;
            gain.values[0] = -12.0f;
            quiet.slots[0] = gain;
            gain.values[0] = 0.0f;
            loud.slots[0] = gain;
            std::vector<ProjectMigration::Bake> bakes (2);
            bakes[0].audio = &audio;
            bakes[0].layers = 2;
            bakes[0].stack = { gain };
            bakes[0].points = { { 0, quiet }, { 24000, loud } };
            Audio none;
            bakes[1].track = 4;
            bakes[1].scene = 2;
            bakes[1].audio = &none;
            juce::StringArray notes;
            ProjectMigration::render (bakes, notes);
            expect (bakes[0].done && ! bakes[1].done);
            expectEquals ((int) audio.size(), 2);
            // heard: 0.5 / 2 layers; stored against the 2 layers the clip keeps
            expectWithinAbsoluteError (audio[0][12000], 0.5f * std::pow (10.0f, -12.0f / 20.0f), 1.0e-3f);
            expectWithinAbsoluteError (audio[1][12000], 0.5f * std::pow (10.0f, -12.0f / 20.0f), 1.0e-3f);
            expectWithinAbsoluteError (audio[0][40000], 0.5f, 1.0e-3f);
            expectEquals (notes.size(), 1);
            expect (notes[0].contains ("Track 5, scene 3") && notes[0].contains ("plays as recorded"), notes[0]);

            // a track with plugins and no plugin host here: rendered without them, and said
            Audio plain { std::vector<float> (4800, 0.25f) };
            std::vector<ProjectMigration::Bake> withPlugins (1);
            withPlugins[0].audio = &plain;
            withPlugins[0].stack = trackChain();
            juce::Array<juce::var> plugins;
            plugins.add (juce::var ("a plugin"));
            withPlugins[0].plugins = plugins;
            const auto savedHooks = ProjectIO::pluginHooks();
            ProjectIO::pluginHooks().offline = nullptr;
            notes.clear();
            ProjectMigration::render (withPlugins, notes);
            ProjectIO::pluginHooks() = savedHooks;
            expect (withPlugins[0].done);
            expectWithinAbsoluteError (plain[0][2400], 0.25f, 1.0e-5f);
            expect (notes.size() == 1 && notes[0].contains ("Track 1") && notes[0].contains ("not available"), notes.joinIntoString ("\n"));

            // an amp model (NAM file) or a cabinet IR that is not on this computer: rendered as
            // it plays here without it, and said once per track
            Audio modelled { std::vector<float> (4800, 0.1f) }, second { std::vector<float> (4800, 0.1f) };
            auto amp = defaultFxSlot (FxType::Amp);
            amp.values[AmpParam::Voicing] = (float) kNamVoicing;
            amp.values[AmpParam::Model] = 7654321.0f;
            auto cab = defaultFxSlot (FxType::Cab);
            cab.values[CabParam::Cabinet] = (float) kUserIrCabinet;
            cab.values[CabParam::UserIr] = 1234567.0f;
            std::vector<ProjectMigration::Bake> missing (2);
            missing[0].track = missing[1].track = 2;
            missing[0].audio = &modelled;
            missing[1].audio = &second;
            missing[1].scene = 1;
            missing[0].stack = missing[1].stack = { amp, cab };
            notes.clear();
            ProjectMigration::render (missing, notes);
            expect (missing[0].done && missing[1].done);
            expectEquals (notes.size(), 2, notes.joinIntoString ("\n"));
            expect (notes.joinIntoString ("\n").contains ("Track 3: its amp model (NAM file) is not on this computer"), notes.joinIntoString ("\n"));
            expect (notes.joinIntoString ("\n").contains ("Track 3: its cabinet IR is not on this computer"), notes.joinIntoString ("\n"));
            bool finite = true;
            for (const auto& channel : modelled)
                for (auto v : channel)
                    finite = finite && std::isfinite (v);
            expect (finite && modelled.size() == 2);
            // switched off, they are not missed
            amp.bypassed = cab.bypassed = true;
            missing[0].stack = missing[1].stack = { amp, cab };
            missing[0].done = missing[1].done = false;
            notes.clear();
            ProjectMigration::render (missing, notes);
            expect (notes.isEmpty(), notes.joinIntoString ("\n"));
        }

        beginTest ("a project from a newer LoopMind is refused with a clear message, before the session is touched");
        {
            const auto newer = tempFolder ("LoopMindMigrationNewer");
            {
                Rig r (kRate, 5.0, 0, 1);
                ProjectInfo info;
                expect (ProjectIO::save (*r.engine, info, newer, error), error);
            }
            const auto file = newer.getChildFile (ProjectIO::kProjectFileName);
            const auto original = file.loadFileAsString();
            // what an older LoopMind sees in a LoopMind 5 file: a format string it does not accept
            // (LoopMind 4 checks `format == "LoopMind"` and refuses before it resets anything)
            expect (juce::JSON::parse (original).getProperty ("format", "").toString() != "LoopMind");
            expect (juce::JSON::parse (original).getProperty ("requires", "").toString().contains ("5.0"));

            Rig r (kRate, 5.0, 0, 2);
            ProjectInfo info;
            info.inputFx = crunch;
            info.trackNames[1] = "Mine";
            const auto dry = plucks (4800, 1, 0.2f);
            const float* channels[] { dry.data() };
            expect (r.engine->installClip (1, 0, channels, 1, (int64_t) dry.size()));
            r.block (64);
            const auto refused = [&] (const juce::String& what, const juce::String& says)
            {
                juce::String message;
                expect (! ProjectIO::load (*r.engine, info, newer, message), what + ": not opened");
                expect (message.contains (says), what + ": " + message);
                r.block (64);
                expect (r.state (1, 0) != ClipState::Empty && r.engine->transport().numTracks.load() == 2, what + ": the loops are still there");
                expect (info.inputFx == crunch && info.trackNames[1] == "Mine", what + ": the project is untouched");
            };
            auto root = juce::JSON::parse (original);
            root.getDynamicObject()->setProperty ("version", ProjectIO::kFormatVersion + 1);
            root.getDynamicObject()->setProperty ("requires", "LoopMind 9.0 or newer");
            expect (file.replaceWithText (juce::JSON::toString (root)));
            refused ("a newer version of this format", "newer LoopMind (LoopMind 9.0 or newer)");
            root.getDynamicObject()->setProperty ("version", ProjectIO::kFormatVersion);
            root.getDynamicObject()->setProperty ("format", "LoopMind3");
            root.getDynamicObject()->removeProperty ("requires");
            expect (file.replaceWithText (juce::JSON::toString (root)));
            refused ("a later format", "newer LoopMind");
            root.getDynamicObject()->setProperty ("format", "SomethingElse");
            expect (file.replaceWithText (juce::JSON::toString (root)));
            refused ("another file", "Not a LoopMind project");
            newer.deleteRecursively();
        }
    }
};

ProjectMigrationTest projectMigrationTest;
} // namespace
