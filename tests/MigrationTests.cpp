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
#include "model/ProjectDraft.h"
#include "model/ProjectMigration.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include <map>
#include <tuple>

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

/** The tempo the loops of `scene` played at (Free mode). */
double tempoOf (const juce::var& root, int scene)
{
    const auto own = (double) root.getProperty ("sceneLoops", {})[scene].getProperty ("bpm", 0.0);
    return own > 0.0 ? own : (double) root.getProperty ("bpm", 120.0);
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
    for (const auto& dir : { folder, folder.getChildFile ("audio") })
        for (const auto& file : dir.findChildFiles (juce::File::findFiles, false, "*.wav"))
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
            expect (ProjectMigration::fateOf (track, 0, false, false) == Fate::Print, "an instrument track's loop as any other");
            track.scenes[3] = lead;
            expect (ProjectMigration::fateOf (track, 3, false, false) == Fate::Print, "and in its scene with a chain of its own");
            track.playbackFx = true;
            expect (ProjectMigration::fateOf (track, 0, false, true) == Fate::MarkFinal, "a Playback FX stack played instead of the rack");
            track.playbackFx = false;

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
            expect (info.fxNotes[0].endsWith ("The original project is unchanged."), notes);   // (the app saves it as a copy)
            expect (info.saveAsCopy && ProjectMigration::openMessage (info).isEmpty());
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

        beginTest ("a LoopMind 4 project of instrument tracks: they keep their FX, their loops are rendered through them; the input chain takes the app's default sound");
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
            const auto keysText = makeVersion1 (keysFolder, nullptr);

            Rig r (kRate, 5.0, 0, 1);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, keysFolder, error), error);
            expect (error.isEmpty(), error);
            r.run (256);
            expect (r.engine->getTrackInstrument (0) != nullptr);
            expect (info.trackFx[0] == keysFx && r.engine->getTrackChain (0) != nullptr, "the instrument's FX");
            ClipSnapshot snap;
            expect (r.engine->readClip (0, 0, snap) && snap.audio->printedFx, "its loop is finished audio");
            const auto heard = clipOf (r, 0, 0);
            const auto reference = playedByLoopMind4 ({ dry }, 1, keysFx, tempoOf (juce::JSON::parse (keysText), 0));
            expectEquals ((int) heard.size(), 2);
            for (size_t c = 0; c < heard.size() && c < 2; ++c)
                expectLessThan (worstDifference (heard[c], reference[c]), 2.0e-6, "as it played through them");
            expect (info.fxNotes.size() == 1 && info.fxNotes[0].contains ("1 loop was rendered"), info.fxNotes.joinIntoString ("\n"));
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
            expect (notes.isEmpty(), notes.joinIntoString ("\n"));   // (what becomes of the second one, its caller says)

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
            expect (juce::JSON::parse (original).getProperty ("requires", "").toString().contains ("format 4"));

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

        beginTest ("a save before the engine has taken in the project just opened is refused: nothing is written, nothing is deleted");
        {
            const auto early = tempFolder ("LoopMindMigrationEarlySave");
            const auto first = plucks (4800, 1, 0.2f), second = plucks (7200, 2, 0.3f);
            juce::String why;
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                const float* a[] { first.data() };
                const float* b[] { second.data() };
                expect (r.engine->installClip (0, 0, a, 1, (int64_t) first.size()));
                expect (r.engine->installClip (1, 0, b, 1, (int64_t) second.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, early, why), why);
            }
            const auto file = early.getChildFile (ProjectIO::kProjectFileName);
            const auto text = file.loadFileAsString();
            const auto files = audioFiles (early);
            expectEquals ((int) files.size(), 2);

            // the session that was open before: one other loop
            Rig r (kRate, 5.0, 0, 2);
            ProjectInfo info;
            const auto other = plucks (2400, 3, 0.1f);
            const float* o[] { other.data() };
            expect (r.engine->installClip (0, 0, o, 1, (int64_t) other.size()));
            r.block (64);
            expect (ProjectIO::load (*r.engine, info, early, why), why);

            // no block has run since (no audio device): the engine still holds the other session
            const auto elsewhere = early.getSiblingFile (early.getFileName() + "-as");
            const auto refused = [&] (const juce::String& when)
            {
                juce::String message;
                expect (! ProjectIO::save (*r.engine, info, early, message), when + ": not saved");
                expect (message.contains ("still loading") && message.contains ("Nothing was saved"), when + ": " + message);
                expect (file.loadFileAsString() == text, when + ": the project file is untouched");
                expect (audioFiles (early) == files, when + ": its audio is untouched");
                expectEquals (early.getNumberOfChildFiles (juce::File::findFilesAndDirectories), 3, when + ": nothing was made in its folder");
                expect (! ProjectIO::save (*r.engine, info, elsewhere, message), when + ": Save As neither");
                expect (! elsewhere.exists(), when + ": no folder was made");
            };
            refused ("before any block");
            r.block (64);
            refused ("after one block");
            r.block (64);

            // the engine has the project: it saves, and it is the project that is saved
            expect (ProjectIO::save (*r.engine, info, early, why), why);
            const auto saved = juce::JSON::parse (file.loadFileAsString());
            const auto savedClips = saved.getProperty ("clips", {});
            expectEquals (savedClips.size(), 2);
            expectEquals ((int) audioFiles (early).size(), 2);
            Rig again (kRate, 5.0, 0, 2);
            ProjectInfo reopened;
            expect (ProjectIO::load (*again.engine, reopened, early, why), why);
            again.run (256);
            expect (again.state (0, 0) != ClipState::Empty && again.state (1, 0) != ClipState::Empty);
            if (again.state (0, 0) != ClipState::Empty && again.state (1, 0) != ClipState::Empty)
            {
                expect (again.copyClip (0, 0) == first, "track 1's loop, not the other session's");
                expect (again.copyClip (1, 0) == second);
            }
            early.deleteRecursively();
            elsewhere.deleteRecursively();
        }

        beginTest ("a LoopMind 4 loop that cannot be read at open is never saved as a dry final loop: it is rendered when the project is opened again");
        {
            const auto unread = tempFolder ("LoopMindMigrationUnread");
            const auto guitar = plucks (24000, 0, 0.30f), plain = plucks (12000, 4, 0.20f);
            juce::String why;
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                const float* a[] { guitar.data() };
                const float* b[] { plain.data() };
                expect (r.engine->installClip (0, 0, a, 1, (int64_t) guitar.size()));
                expect (r.engine->installClip (1, 0, b, 1, (int64_t) plain.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, unread, why), why);
            }
            // track 1 played through Crunch, track 2 had no effects
            const auto version1Text = makeVersion1 (unread, [&] (juce::Array<juce::var>& tracks) { setTrackFx (tracks, 0, crunch); });
            const auto dry = audioFiles (unread);
            const auto file = unread.getChildFile (ProjectIO::kProjectFileName);
            const auto clipOfTrack = [] (const juce::var& root, int track)
            {
                const auto list = root.getProperty ("clips", {});
                for (int i = 0; i < list.size(); ++i)
                    if ((int) list[i].getProperty ("track", -1) == track)
                        return list[i];
                return juce::var();
            };
            const auto rel = clipOfTrack (juce::JSON::parse (version1Text), 0).getProperty ("file", "").toString();
            const auto wav = unread.getChildFile (rel);
            expect (rel.isNotEmpty() && wav.existsAsFile());

            // the same project opened with nothing in the way: what the loop has to become
            const auto control = tempFolder ("LoopMindMigrationUnreadControl");
            expect (unread.copyDirectoryTo (control));
            Audio expected;
            {
                Rig c (kRate, 5.0, 0, 2);
                ProjectInfo info;
                expect (ProjectIO::load (*c.engine, info, control, why), why);
                c.run (256);
                expected = clipOf (c, 0, 0);
                expectEquals ((int) expected.size(), 2);
                if (expected.size() == 2)
                    expectGreaterThan (worstDifference (expected[0], guitar), 0.01, "the chain changes the sound");
            }
            control.deleteRecursively();

            // its file cannot be read while the project opens (a cloud file, a lock)
            const auto away = unread.getChildFile ("away.tmp");
            expect (wav.moveFileTo (away));
            Rig r (kRate, 5.0, 0, 2);
            ProjectInfo info;
            juce::String problems;
            expect (! ProjectIO::load (*r.engine, info, unread, problems), "the open reports the loop");
            r.run (256);
            expect (r.state (0, 0) == ClipState::Empty, "the loop is not installed");
            expect (r.state (1, 0) != ClipState::Empty && r.copyClip (1, 0) == plain, "the other loop is there, as recorded");
            expectEquals (info.unloadedClips.size(), 1);
            expect (info.unloadedClips.size() == 1 && info.unloadedClips[0].getProperty ("convert", {}).isObject(),
                    "it is kept with what its conversion needs");
            const auto notes = info.fxNotes.joinIntoString ("\n");
            expect (! notes.contains ("rendered through the effects of"), notes);
            const auto shown = ProjectMigration::openMessage (info);
            expect (shown.contains ("could not be converted and are not in the grid: Track 1, scene 1.") && shown.contains ("opened again"), shown);

            // the file is back; the project is saved (version 2 now)
            expect (away.moveFileTo (wav));
            expect (ProjectIO::save (*r.engine, info, unread, why), why);
            {
                const auto saved = juce::JSON::parse (file.loadFileAsString());
                expectEquals (saved.getProperty ("format", "").toString(), juce::String (ProjectIO::kFormat));
                const auto kept = clipOfTrack (saved, 0);
                expectEquals (kept.getProperty ("file", "").toString(), rel, "the loop is still in the project, on its dry file");
                expect (! (bool) kept.getProperty ("printedFx", false), "not as a final loop");
                const auto convert = kept.getProperty ("convert", {});
                expect (convert.isObject(), "with its conversion still to do");
                expect (ProjectIO::fxStackFromJson (convert.getProperty ("fx", {})) == crunch, "through the chain it played through");
                expect ((bool) convert.getProperty ("replayFxChanges", false));
                expectGreaterThan ((double) convert.getProperty ("bpm", 0.0), 0.0, "at the tempo it played at");
                const auto untouched = clipOfTrack (saved, 1);
                expect ((bool) untouched.getProperty ("printedFx", false) && ! untouched.hasProperty ("convert"), "the other loop is an ordinary one");
                juce::MemoryBlock onDisk;
                expect (wav.loadFileAsData (onDisk) && dry.count (wav.getFileName()) == 1 && onDisk == dry.at (wav.getFileName()),
                        "the dry recording is where it was, byte for byte");
                expect (unread.getChildFile (ProjectIO::kBackupFolderName).getChildFile (rel).existsAsFile(), "and in the backup");
            }

            // opened again: the loop is rendered now, the same samples as in the project that opened whole
            {
                Rig again (kRate, 5.0, 0, 2);
                ProjectInfo reopened;
                expect (ProjectIO::load (*again.engine, reopened, unread, why), why);
                again.run (256);
                expectEquals (reopened.unloadedClips.size(), 0);
                expect (again.state (0, 0) != ClipState::Empty, "the loop is there");
                ClipSnapshot snap;
                expect (again.engine->readClip (0, 0, snap) && snap.audio->printedFx, "carrying its sound");
                expect (again.state (0, 0) != ClipState::Empty && clipOf (again, 0, 0) == expected, "sample for sample what the conversion makes");
                expect (again.copyClip (1, 0) == plain, "the loop without effects is as recorded");
                expect (reopened.fxNotes.size() == 1 && reopened.fxNotes[0].contains ("1 loop was rendered"), reopened.fxNotes.joinIntoString ("\n"));

                // saved: an ordinary printed loop, nothing left to convert
                expect (ProjectIO::save (*again.engine, reopened, unread, why), why);
                const auto saved = juce::JSON::parse (file.loadFileAsString());
                const auto savedClips = saved.getProperty ("clips", {});
                expectEquals (savedClips.size(), 2);
                for (int i = 0; i < savedClips.size(); ++i)
                    expect ((bool) savedClips[i].getProperty ("printedFx", false) && ! savedClips[i].hasProperty ("convert"));
            }
            {
                Rig third (kRate, 5.0, 0, 2);
                ProjectInfo last;
                expect (ProjectIO::load (*third.engine, last, unread, why), why);
                third.run (256);
                expect (last.fxNotes.isEmpty(), last.fxNotes.joinIntoString ("\n"));
                expect (third.state (0, 0) != ClipState::Empty && clipOf (third, 0, 0) == expected, "never rendered a second time");
            }
            unread.deleteRecursively();
        }

        beginTest ("a LoopMind 4 loop that cannot be rendered, or installed, at open is kept and rendered when the project is opened again");
        {
            const auto faults = tempFolder ("LoopMindMigrationFaults");
            const auto guitar = plucks (24000, 0, 0.30f), rhythm = plucks (12000, 4, 0.20f);
            juce::String why;
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                const float* a[] { guitar.data() };
                const float* b[] { rhythm.data() };
                expect (r.engine->installClip (0, 0, a, 1, (int64_t) guitar.size()));
                expect (r.engine->installClip (1, 0, b, 1, (int64_t) rhythm.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, faults, why), why);
            }
            // both tracks played through effects: Crunch and Lead
            makeVersion1 (faults, [&] (juce::Array<juce::var>& tracks)
            {
                setTrackFx (tracks, 0, crunch);
                setTrackFx (tracks, 1, lead);
            });
            const auto file = faults.getChildFile (ProjectIO::kProjectFileName);
            const auto entryOf = [] (const juce::var& root, int track)
            {
                const auto list = root.getProperty ("clips", {});
                for (int i = 0; i < list.size(); ++i)
                    if ((int) list[i].getProperty ("track", -1) == track)
                        return list[i];
                return juce::var();
            };

            // the same project opened with nothing in the way: what the loops have to become
            Audio expected0, expected1;
            {
                const auto control = tempFolder ("LoopMindMigrationFaultsControl");
                expect (faults.copyDirectoryTo (control));
                Rig c (kRate, 5.0, 0, 2);
                ProjectInfo info;
                expect (ProjectIO::load (*c.engine, info, control, why), why);
                c.run (256);
                expected0 = clipOf (c, 0, 0);
                expected1 = clipOf (c, 1, 0);
                expect (expected0.size() == 2 && expected1.size() == 2);
                control.deleteRecursively();
            }

            // (1) the render of track 1's loop fails (as when memory runs out)
            {
                ProjectMigration::renderFault() = [] (const ProjectMigration::Bake& bake) { return bake.track == 0; };
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                juce::String problems;
                ProjectIO::load (*r.engine, info, faults, problems);
                ProjectMigration::renderFault() = nullptr;
                r.run (256);
                expect (r.state (0, 0) == ClipState::Empty, "the loop that was not rendered is not installed dry");
                expect (r.state (1, 0) != ClipState::Empty && clipOf (r, 1, 0) == expected1, "the other loop is rendered");
                expectEquals (info.unloadedClips.size(), 1);
                expect (info.unloadedClips.size() == 1 && info.unloadedClips[0].getProperty ("convert", {}).isObject(),
                        "it is kept with what its conversion needs");
                const auto shown = ProjectMigration::openMessage (info);
                expect (shown.contains ("could not be converted and are not in the grid: Track 1, scene 1.") && shown.contains ("opened again"), shown);

                expect (ProjectIO::save (*r.engine, info, faults, why), why);
                const auto saved = juce::JSON::parse (file.loadFileAsString());
                const auto kept = entryOf (saved, 0);
                expect (kept.getProperty ("convert", {}).isObject() && ! (bool) kept.getProperty ("printedFx", false),
                        "saved with its conversion still to do, never as a final dry loop");
                expect (ProjectIO::fxStackFromJson (kept.getProperty ("convert", {}).getProperty ("fx", {})) == crunch);
                expect ((bool) entryOf (saved, 1).getProperty ("printedFx", false));
                expect (faults.getChildFile (kept.getProperty ("file", "").toString()).existsAsFile(), "its dry recording is kept");
            }

            // (2) opened with the engine's command queue full: no loop can be installed
            {
                Rig r (kRate, 5.0, 0, 2);
                Command filler;
                filler.type = Command::Type::SetMetronome;
                int queued = 0;
                while (queued < 1000000 && r.engine->post (filler))
                    ++queued;
                expect (queued < 1000000, "(the queue is full)");
                ProjectInfo info;
                juce::String problems;
                expect (! ProjectIO::load (*r.engine, info, faults, problems), "the open reports it");
                expect (problems.contains ("queue is full"), problems);
                r.run (256);
                expect (r.state (0, 0) == ClipState::Empty && r.state (1, 0) == ClipState::Empty);
                expectEquals (info.unloadedClips.size(), 2);
                for (const auto& entry : info.unloadedClips)
                    expect ((int) entry.getProperty ("track", -1) == 1 || entry.getProperty ("convert", {}).isObject(),
                            "the loop still to convert keeps its conversion");

                expect (ProjectIO::save (*r.engine, info, faults, why), why);
                const auto saved = juce::JSON::parse (file.loadFileAsString());
                expect (entryOf (saved, 0).getProperty ("convert", {}).isObject(), "still to convert");
                expect ((bool) entryOf (saved, 1).getProperty ("printedFx", false), "still carrying its sound");
                for (const int t : { 0, 1 })
                    expect (faults.getChildFile (entryOf (saved, t).getProperty ("file", "").toString()).existsAsFile(),
                            "no recording is deleted");
            }

            // (3) opened again with nothing in the way: both loops as the project that opened whole has them
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                expect (ProjectIO::load (*r.engine, info, faults, why), why);
                r.run (256);
                expectEquals (info.unloadedClips.size(), 0);
                expect (r.state (0, 0) != ClipState::Empty && clipOf (r, 0, 0) == expected0, "rendered now, sample for sample");
                expect (r.state (1, 0) != ClipState::Empty && clipOf (r, 1, 0) == expected1, "rendered once, kept as it was");
                ClipSnapshot snap;
                expect (r.engine->readClip (0, 0, snap) && snap.audio->printedFx);
            }
            faults.deleteRecursively();
        }

        beginTest ("a loop stack that cannot be opened: a save never deletes its members' files");
        {
            const auto stacks = tempFolder ("LoopMindMigrationStackFiles");
            const auto loop = plucks (4800, 1, 0.2f), member = plucks (4800, 2, 0.1f);
            juce::String why;
            {
                Rig r (kRate, 5.0, 0, 2);
                ProjectInfo info;
                const float* a[] { loop.data() };
                expect (r.engine->installClip (0, 0, a, 1, (int64_t) loop.size()));
                expect (r.engine->installClip (1, 0, a, 1, (int64_t) loop.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, stacks, why), why);
            }
            // both loops are stacks of two members, as LoopStacks::save writes them
            const auto file = stacks.getChildFile (ProjectIO::kProjectFileName);
            const auto root = juce::JSON::parse (file.loadFileAsString());
            const auto clipList = root.getProperty ("clips", {});
            expect (stacks.getChildFile ("audio").createDirectory().wasOk());
            const auto memberName = [] (int track, int m) { return "audio/stack_t" + juce::String (track + 1) + "_m" + juce::String (m) + ".wav"; };
            juce::String track2File;
            expectEquals (clipList.size(), 2);
            for (int i = 0; i < clipList.size(); ++i)
            {
                const auto track = (int) clipList[i].getProperty ("track", -1);
                if (track == 1)
                    track2File = clipList[i].getProperty ("file", "").toString();
                juce::Array<juce::var> members;
                for (int m = 1; m <= 2; ++m)
                {
                    const float* channels[] { member.data() };
                    expect (ProjectIO::writeWav (stacks.getChildFile (memberName (track, m)), channels, 1, (int64_t) member.size(), kRate, why), why);
                    auto* mo = new juce::DynamicObject();
                    mo->setProperty ("name", "Member " + juce::String (m));
                    mo->setProperty ("sourceTrack", m - 1);
                    mo->setProperty ("file", memberName (track, m));
                    mo->setProperty ("length", (juce::int64) member.size());
                    mo->setProperty ("volume", 1.0);
                    mo->setProperty ("pan", 0.0);
                    mo->setProperty ("mute", false);
                    members.add (juce::var (mo));
                }
                auto* stack = new juce::DynamicObject();
                stack->setProperty ("refLeft", 1.0);
                stack->setProperty ("refRight", 1.0);
                stack->setProperty ("sourceScene", 0);
                stack->setProperty ("members", members);
                clipList[i].getDynamicObject()->setProperty ("stack", juce::var (stack));
            }
            expect (file.replaceWithText (juce::JSON::toString (root)));
            // track 1: its second member cannot be read (the stack loads as one loop);
            // track 2: the loop itself cannot be read (it stays in the project, unloaded)
            expect (stacks.getChildFile (memberName (0, 2)).replaceWithText (""));
            expect (track2File.isNotEmpty() && stacks.getChildFile (track2File).replaceWithText (""));
            juce::MemoryBlock memberData;
            expect (stacks.getChildFile (memberName (0, 1)).loadFileAsData (memberData));

            Rig r (kRate, 5.0, 0, 2);
            ProjectInfo info;
            juce::String problems;
            expect (! ProjectIO::load (*r.engine, info, stacks, problems));
            expect (problems.contains ("loads as one loop"), problems);
            r.run (256);
            expect (r.state (0, 0) != ClipState::Empty && r.state (1, 0) == ClipState::Empty);
            expectEquals (info.unloadedClips.size(), 1);

            for (int pass = 0; pass < 2; ++pass)
            {
                expect (ProjectIO::save (*r.engine, info, stacks, why), why);
                for (int track = 0; track < 2; ++track)
                    for (int m = 1; m <= 2; ++m)
                        expect (stacks.getChildFile (memberName (track, m)).existsAsFile(),
                                memberName (track, m) + " is still there after save " + juce::String (pass + 1));
                juce::MemoryBlock now;
                expect (stacks.getChildFile (memberName (0, 1)).loadFileAsData (now) && now == memberData, "untouched");
                expect (stacks.getChildFile (track2File).existsAsFile(), "the unread loop's own file as well");
                // the unread loop keeps its stack in the project file
                const auto saved = juce::JSON::parse (file.loadFileAsString());
                const auto savedClips = saved.getProperty ("clips", {});
                bool keptStack = false;
                for (int i = 0; i < savedClips.size(); ++i)
                    if ((int) savedClips[i].getProperty ("track", -1) == 1)
                        keptStack = savedClips[i].getProperty ("stack", {}).getProperty ("members", {}).size() == 2;
                expect (keptStack, "the unread loop is saved with its stack");
            }
            stacks.deleteRecursively();
        }

        beginTest ("the backup gets its name only when it is whole: what an interrupted save left behind is replaced");
        {
            const auto interrupted = tempFolder ("LoopMindMigrationInterrupted");
            const auto guitar = plucks (9600, 0, 0.30f);
            juce::String why;
            {
                Rig r (kRate, 5.0, 0, 1);
                ProjectInfo info;
                const float* a[] { guitar.data() };
                expect (r.engine->installClip (0, 0, a, 1, (int64_t) guitar.size()));
                r.block (64);
                expect (ProjectIO::save (*r.engine, info, interrupted, why), why);
            }
            const auto version1Text = makeVersion1 (interrupted, [&] (juce::Array<juce::var>& tracks) { setTrackFx (tracks, 0, crunch); });
            const auto dry = audioFiles (interrupted);
            expectEquals ((int) dry.size(), 1);
            // a save that was cut off while it copied the backup left this
            const auto whole = interrupted.getChildFile (ProjectIO::kBackupFolderName);
            const auto partial = interrupted.getChildFile (juce::String (ProjectIO::kBackupFolderName) + ".partial");
            expect (partial.getChildFile ("audio").createDirectory().wasOk());
            expect (partial.getChildFile (ProjectIO::kProjectFileName).replaceWithText ("half a copy"));
            expect (partial.getChildFile ("audio").getChildFile ("stale.wav").replaceWithText ("stale"));

            Rig r (kRate, 5.0, 0, 1);
            ProjectInfo info;
            expect (ProjectIO::load (*r.engine, info, interrupted, why), why);
            r.run (256);
            expect (! whole.exists(), "no backup before a save");
            expect (ProjectIO::save (*r.engine, info, interrupted, why), why);
            expect (whole.getChildFile (ProjectIO::kProjectFileName).loadFileAsString() == version1Text, "the backup: the LoopMind 4 project file");
            expect (audioFiles (whole) == dry, "and exactly its audio (nothing of the cut-off copy)");
            expect (! partial.exists(), "the cut-off copy is gone");
            expect (! interrupted.getChildFile (juce::String (ProjectIO::kBackupFolderName) + "-2").exists());
            expectEquals (interrupted.getNumberOfChildFiles (juce::File::findFilesAndDirectories), 3, "the project file, its audio, one backup");
            interrupted.deleteRecursively();
        }

        genuineVersion1();
        version2Copy();
    }

    void version2Copy()
    {
        beginTest ("LoopMind 5.2 opens without modifying its files and saves a separate flat project");
        const auto root = tempFolder ("LoopMindMigrationV2");
        const auto source = root.getChildFile ("Original");
        const auto audio = source.getChildFile ("audio");
        const auto manifest = source.getChildFile (ProjectIO::kProjectFileName);
        // Format 2 used a shared audio subfolder for loops and Multitrack takes.
        expect (audio.createDirectory().wasOk());
        juce::String error;
        const auto loop = plucks (4800, 1, 0.2f), take = plucks (7200, 2, 0.3f);
        const float* loopData[] { loop.data() };
        const float* takeData[] { take.data() };
        expect (ProjectIO::writeWav (audio.getChildFile ("t1_s1_abc123.wav"), loopData, 1, 4800, kRate, error), error);
        expect (ProjectIO::writeWav (audio.getChildFile ("song-take-1-abc123.wav"), takeData, 1, 7200, kRate, error), error);
        expect (manifest.replaceWithText (R"({
            "format": "LoopMind2", "version": 2, "requires": "LoopMind 5.0 or newer",
            "sampleRate": 48000, "numTracks": 1, "numScenes": 2,
            "tracks": [{"name": "Guitar", "sceneMutes": [false, true]}],
            "clips": [{"track": 0, "scene": 0, "file": "audio/t1_s1_abc123.wav", "length": 4800, "printedFx": true}],
            "song": {"tracks": [{"name": "Keys"}],
                     "takes": [{"id": 1, "file": "audio/song-take-1-abc123.wav", "length": 7200}],
                     "items": [{"id": 1, "track": 0, "take": 1, "start": 123, "length": 7200}]}
        })"));
        const auto original = manifest.loadFileAsString();
        const auto recordings = audioFiles (source);
        Rig rig (kRate, 1.0, 2, 1);
        ProjectInfo info;
        const auto open = [&] (const juce::File& folder, bool copyRequired)
        {
            expect (ProjectIO::load (*rig.engine, info, folder, error), error);
            rig.run (1024);
            expect (info.folder == folder && info.saveAsCopy == copyRequired, folder.getFileName());
            expect (rig.length (0, 0) == 4800 && rig.copyClip (0, 0) == loop);
            expect (! rig.engine->sceneMuted (0, 0) && rig.engine->sceneMuted (0, 1));
            expect (info.songItems.size() == 1 && info.songItems[0].start == 123 && info.songItems[0].take
                    && info.songItems[0].take->channels == Audio { take });
        };
        open (source, true);
        ProjectDraft draft;
        expect (draft.capture (*rig.engine, info, root, error), error);
        const auto recovery = draft.folder();
        const auto copy = root.getChildFile ("New project");
        ProjectIO::SaveJob save;
        expect (ProjectIO::prepareSave (*rig.engine, info, copy, save, error), error);
        save.requireNewFolder = true;
        expect (save.commit (error), error);
        open (recovery, true);
        expect (draft.clear() && ! recovery.exists());
        expect (! copy.getChildFile ("audio").exists());
        expectEquals (copy.findChildFiles (juce::File::findFiles, false, "*.wav").size(), 2);
        const auto saved = juce::JSON::parse (copy.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
        expectEquals ((int) saved.getProperty ("version", 0), ProjectIO::kFormatVersion);
        open (copy, false);
        expectEquals (manifest.loadFileAsString(), original);
        expect (audioFiles (source) == recordings);
        expectEquals (audio.getNumberOfChildFiles (juce::File::findFiles), 2);
        expectEquals (source.getNumberOfChildFiles (juce::File::findFilesAndDirectories), 2);
        root.deleteRecursively();
    }

    /** tests/data/v4-project: written by LoopMind 4.0.2's own ProjectIO::save (v4.0.2 built
        with a one-off test that saves this session). Guitar: Crunch, Ambient on its own for
        scene 2, recorded effect changes in scene 3; Rhythm: Lead with Replay FX off; Keys: a
        grand piano with its own FX; Printed: a loop an older LoopMind saved as printed. Every
        loop is 9600 samples of a sine at 48 kHz. */
    void genuineVersion1()
    {
        beginTest ("a project LoopMind 4.0.2 saved opens with every loop as it sounded there");
        const auto source = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("tests/data/v4-project");
        expect (source.getChildFile (ProjectIO::kProjectFileName).existsAsFile(), "the fixture is in the source tree");
        const auto folder = tempFolder ("LoopMindGenuineV4");
        expect (source.copyDirectoryTo (folder));
        const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
        const auto original = file.loadFileAsString();
        expectEquals ((int) juce::JSON::parse (original).getProperty ("version", 0), 1);

        const auto sine = [] (double hz, float level)
        {
            std::vector<float> x (9600);
            for (size_t i = 0; i < x.size(); ++i)
                x[i] = level * (float) std::sin (juce::MathConstants<double>::twoPi * hz * (double) i / kRate);
            return x;
        };
        const auto sameAs = [this] (const Audio& got, const std::vector<float>& dry, const juce::String& label)
        {
            expect (! got.empty(), label);
            for (const auto& channel : got)
                expectLessThan (worstDifference (channel, dry), 1.0e-6, label + ": as recorded");
        };
        const auto printed = [] (const Rig& r, int t, int s)
        {
            ClipSnapshot snap;
            return r.engine->readClip (t, s, snap) && snap.audio != nullptr && snap.audio->printedFx;
        };

        Audio rendered00, rendered01, rendered02, renderedKeys;
        {
            Rig r (kRate, 20.0, 0, 4);
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (256);
            expectEquals (info.unloadedClips.size(), 0);
            const auto notes = info.fxNotes.joinIntoString ("\n");
            expect (notes.contains ("4 loops were rendered"), notes);

            // Guitar: each loop rendered through the chain it played through
            rendered00 = clipOf (r, 0, 0);
            rendered01 = clipOf (r, 0, 1);
            rendered02 = clipOf (r, 0, 2);
            for (const auto& [scene, audio, dry] : { std::tuple { 0, &rendered00, sine (110.0, 0.3f) },
                                                     std::tuple { 1, &rendered01, sine (165.0, 0.3f) },
                                                     std::tuple { 2, &rendered02, sine (147.0, 0.3f) } })
            {
                const auto label = "Guitar, scene " + juce::String (scene + 1);
                expect (printed (r, 0, scene), label + ": carries its sound");
                expect (audio->size() == 2, label);
                if (audio->size() == 2)
                    expectGreaterThan (worstDifference ((*audio)[0], dry), 0.01, label + ": the chain changed it");
            }
            expectEquals (r.slot (0, 0).layerCount.load(), 2, "the layer count is kept");
            expect (rendered00 != rendered01, "scene 2 played through its own chain");
            // scene 3: every effect off from the middle on: its second half is the dry signal
            if (rendered02.size() == 2)
            {
                const auto dry = sine (147.0, 0.3f);
                double late = 0.0, early = 0.0;
                for (size_t i = 6000; i < 9000; ++i)
                    late = std::max (late, (double) std::abs (rendered02[0][i] - dry[i]));
                for (size_t i = 1000; i < 4000; ++i)
                    early = std::max (early, (double) std::abs (rendered02[0][i] - dry[i]));
                expectGreaterThan (early, 0.01, "the effects in the first half");
                expectLessThan (late, early * 0.5, "off in the second half, where the changes were recorded");
            }

            // Rhythm: Replay FX off, heard as recorded: final as it is
            expect (printed (r, 1, 0));
            sameAs (clipOf (r, 1, 0), sine (220.0, 0.2f), "Rhythm");
            // Keys: an instrument track keeps its FX, its loop is rendered through them
            expect (r.engine->getTrackInstrument (2) != nullptr, "Keys still plays its instrument");
            expect (printed (r, 2, 0), "its loop carries its sound");
            renderedKeys = clipOf (r, 2, 0);
            const auto keysFx = ProjectIO::fxStackFromJson (juce::JSON::parse (original).getProperty ("tracks", {})[2].getProperty ("fx", {}));
            const auto keysHeard = playedByLoopMind4 ({ sine (261.6, 0.2f) }, 1, keysFx, tempoOf (juce::JSON::parse (original), 0));
            expect (renderedKeys.size() == 2);
            for (size_t c = 0; c < renderedKeys.size() && c < 2; ++c)
                expectLessThan (worstDifference (renderedKeys[c], keysHeard[c]), 1.0e-5, "Keys: as it played through the track's FX");
            // Printed: saved as printed by an older LoopMind: final as it is
            expect (printed (r, 3, 0));
            sameAs (clipOf (r, 3, 0), sine (330.0, 0.2f), "Printed");
            expect (info.inputFxLoaded, "the input chain starts from a track's sound");

            expect (file.loadFileAsString() == original, "opening changes nothing on disk");
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            const auto backup = folder.getChildFile (ProjectIO::kBackupFolderName);
            expect (backup.getChildFile (ProjectIO::kProjectFileName).loadFileAsString() == original,
                    "the first save keeps the 4.0.2 project file in the backup, byte for byte");
            expectEquals ((int) juce::JSON::parse (file.loadFileAsString()).getProperty ("version", 0), ProjectIO::kFormatVersion);
        }

        // the saved project opens as it is: nothing rendered a second time
        {
            Rig r (kRate, 20.0, 0, 4);
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (256);
            expect (info.fxNotes.isEmpty(), info.fxNotes.joinIntoString ("\n"));
            expect (clipOf (r, 0, 0) == rendered00 && clipOf (r, 0, 1) == rendered01 && clipOf (r, 0, 2) == rendered02,
                    "the rendered loops, sample for sample");
            expect (r.engine->getTrackInstrument (2) != nullptr && printed (r, 2, 0));
            expect (clipOf (r, 2, 0) == renderedKeys, "Keys after the save");
        }
        folder.deleteRecursively();
    }
};

ProjectMigrationTest projectMigrationTest;
} // namespace
