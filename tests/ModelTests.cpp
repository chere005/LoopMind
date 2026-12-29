#include "TestRig.h"
#include "model/AppSettings.h"
#include "model/InstrumentTracks.h"
#include "model/ProjectExport.h"
#include "model/ProjectDraft.h"

using namespace lm;
using namespace lmtest;

class ProjectRoundTripTest : public juce::UnitTest
{
public:
    ProjectRoundTripTest() : juce::UnitTest ("ProjectRoundTrip", "LoopMind") {}

    void runTest() override
    {
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getChildFile ("LoopMindTest_" + juce::Uuid().toString());

        beginTest ("Project history, scene and timeline mixes and aligned stems");
        {
            Rig r (48000.0, 2.0, 4);
            auto session = std::make_unique<ProjectInfo>();
            ProjectHistory history;
            juce::String error;
            r.run (1024);
            expect (history.push (*r.engine, *session, error), error);
            auto take = std::make_shared<SongTake>();
            take->channels = { std::vector<float> (4801, 0.2f) };
            const float* data[] { take->channels.front().data() };
            expect (r.engine->installClip (0, 0, data, 1, 4801));
            expect (r.engine->installClip (0, 1, data, 1, 4801));
            r.engine->setSceneMute (0, 1, true);
            auto missing = juce::var (new juce::DynamicObject());
            missing.getDynamicObject()->setProperty ("track", 1);
            session->unloadedSongTakes.add (missing);
            r.run (1024);
            expect (history.push (*r.engine, *session, error), error);
            missing.getDynamicObject()->setProperty ("track", 0);
            r.engine->trackParams (0).volume.store (0.5f);
            for (int i = 0; i < 2; ++i)
            {
                session->songTracks.push_back (ProjectIO::makeSongTrack (i, "Test"));
                SongItem item;
                item.id = session->songNextId++;
                item.track = i;
                item.take = take;
                item.start = i * 3000;
                item.length = take->length();
                session->songItems.push_back (item);
            }
            ProjectIO::installSongTracks (*r.engine, *session);
            r.run (1024);
            expect (history.push (*r.engine, *session, error), error);
            const auto step = [&] (bool redo)
            {
                expect (history.step (redo, *r.engine, *session, error), error);
                r.run (1024);
            };
            r.engine->song().play();
            step (false);
            expect (! r.engine->song().isPlaying());
            expect (session->songItems.empty());
            expectEquals ((int) session->unloadedSongTakes[0].getProperty ("track", -1), 1);
            expectEquals (r.engine->trackParams (0).volume.load(), 1.0f);
            step (false);
            expect (r.engine->slotStatus (0, 0).getState() == ClipState::Empty);
            step (true);
            step (true);
            expectEquals (r.engine->trackParams (0).volume.load(), 0.5f);
            expectEquals ((int) session->songItems.size(), 2);
            expectEquals ((int) r.engine->slotStatus (0, 0).length.load(), 4801);
            const auto directory = folder.getChildFile ("exports");
            expect (directory.createDirectory().wasOk());
            const auto existing = directory.getChildFile ("Scene 1 mix.wav");
            expect (existing.replaceWithText ("previous mix"));
            for (bool timeline : { false, true })
                for (bool stems : { false, true })
                {
                    auto job = std::make_unique<ProjectExport>();
                    if (! job->prepare (*history.current(), timeline, 0, stems, directory)) { expect (false, job->error); continue; }
                    job->run();
                    expect (job->error.isEmpty(), job->error);
                    if (! job->result.exists()) continue;
                    auto files = stems ? job->result.findChildFiles (juce::File::findFiles, false, "*.wav")
                                       : juce::Array<juce::File> { job->result };
                    expectEquals (files.size(), timeline && stems ? 2 : 1);
                    for (const auto& file : files)
                    {
                        std::vector<std::vector<float>> audio;
                        if (! ProjectIO::readAudio (file, 48000, audio, error)) { expect (false, error); continue; }
                        expectEquals ((int) audio.size(), 2);
                        for (const auto& channel : audio)
                        {
                            expectEquals ((int) channel.size(), timeline ? 7801 : 4801);
                            if (channel.size() < 4801) continue;
                            const bool second = stems && file.getFileName().startsWith ("02");
                            if (second) expectEquals (channel[1500], 0.0f);
                            if (timeline && stems && ! second) expectWithinAbsoluteError (channel[0], 0.2f, 0.001f);
                            const float level = channel[second ? 4500 : 1500];
                            expect (level > 0.001f && level < 0.4f, file.getFileName() + " level " + juce::String (level));
                            if (stems) expectWithinAbsoluteError (level, timeline ? 0.2f : 0.1f, 0.001f);
                        }
                    }
                }
            expectEquals (existing.loadFileAsString(), juce::String ("previous mix"));

            // Stems: one length on a bar line, mutes and solos left out, only its own files replaced
            {
                r.engine->songTrackParams (0).mute.store (true);
                r.engine->songTrackParams (1).solo.store (true);
                const auto state = ProjectState::capture (*r.engine, *session, history.current(), error);
                r.engine->songTrackParams (0).mute.store (false);
                r.engine->songTrackParams (1).solo.store (false);
                expect (state != nullptr, error);
                const auto& ts = r.engine->transport();
                const auto length = SongLayout::stemsLength (7801, SongLayout::barSamples (ts.bpm.load(), ts.numerator.load(), ts.denominator.load(), 48000.0));
                expect (length > 7801);
                const auto project = folder.getChildFile ("stems-project");
                const auto out = project.getChildFile ("Stems");
                expect (out.createDirectory().wasOk());
                for (const auto* name : { "notes.txt", "08 - Mine.wav", "09 - Gone.wav" })
                    expect (out.getChildFile (name).replaceWithText (name));
                expect (out.getChildFile ("stems.txt").replaceWithText ("LoopMind stems\n09 - Gone.wav\n../08 - Out.wav\nnotes.txt\n"));
                for (int pass = 0; pass < 2; ++pass)
                {
                    auto job = std::make_unique<ProjectExport>();
                    job->keepEqual();
                    expect (job->prepare (*state, true, 0, true, project), job->error);
                    job->run();
                    expect (job->error.isEmpty() && job->result == out, job->error);
                    expect (job->summary().startsWith ("2 tracks, "), job->summary());
                    expectEquals (out.getNumberOfChildFiles (juce::File::findFiles), 5);   // two stems, the list and the user's two
                    expectEquals (project.getNumberOfChildFiles (juce::File::findFilesAndDirectories), 1);
                    expect (out.getChildFile ("notes.txt").loadFileAsString() == "notes.txt" && out.getChildFile ("08 - Mine.wav").loadFileAsString() == "08 - Mine.wav");
                }
                const auto written = out.findChildFiles (juce::File::findFiles, false, "0?*Test*.wav");
                expectEquals (written.size(), 2);
                for (const auto& file : written)
                {
                    std::vector<std::vector<float>> audio;
                    if (! ProjectIO::readAudio (file, 48000, audio, error)) { expect (false, error); continue; }
                    const bool second = file.getFileName().startsWith ("02");
                    for (const auto& channel : audio)
                    {
                        expectEquals ((int64_t) channel.size(), length);
                        expectWithinAbsoluteError (channel[second ? 4500 : 1500], 0.2f, 0.001f, file.getFileName());
                        expectWithinAbsoluteError (channel.back(), 0.0f, 1.0e-6f);
                    }
                }
                // the player's own file with a stem's name is kept; a take that was not read stops the run
                const auto name = written.isEmpty() ? juce::String ("none") : written[0].getFileName();
                expect (out.getChildFile ("stems.txt").replaceWithText ("my list\n" + name + "\n") && out.getChildFile (name).replaceWithText ("mine"));
                auto again = std::make_unique<ProjectExport>();
                again->keepEqual();
                expect (again->prepare (*state, true, 0, true, project), again->error);
                again->run();
                expect (again->error.isEmpty(), again->error);
                expect (out.getChildFile (name).getSize() > 1000);
                int kept = 0;
                for (const auto& file : out.findChildFiles (juce::File::findFiles, false, "*.wav"))
                    kept += file.getSize() == 4 && file.loadFileAsString() == "mine" ? 1 : 0;
                expectEquals (kept, 1);
                expectEquals (out.findChildFiles (juce::File::findFiles, false, "stems*.txt").size(), 2);
                auto unread = std::make_unique<ProjectState> (*state);
                juce::var take (new juce::DynamicObject());
                take.getDynamicObject()->setProperty ("items", juce::Array<juce::var> { juce::var (new juce::DynamicObject()) });
                unread->unloadedTakes.add (take);
                again = std::make_unique<ProjectExport>();
                again->keepEqual();
                expect (! again->prepare (*unread, true, 0, true, project));
                auto empty = std::make_unique<ProjectState> (*state);
                empty->song.clear();
                auto job = std::make_unique<ProjectExport>();
                job->keepEqual();
                expect (! job->prepare (*empty, true, 0, true, project));
            }
            auto muted = std::make_unique<ProjectExport>();
            expect (muted->prepare (*history.current(), false, 1, false, directory), muted->error);
            if (muted->error.isEmpty())
            {
                muted->run();
                std::vector<std::vector<float>> audio;
                expect (ProjectIO::readAudio (muted->result, 48000, audio, error), error);
                for (const auto& channel : audio)
                    expect (std::all_of (channel.begin(), channel.end(), [] (float x) { return std::abs (x) < 1.0e-7f; }),
                            "Scene 2 leaked a muted track into the mix");
                expect (! r.engine->sceneMuted (0, 0) && r.engine->sceneMuted (0, 1));
            }
            step (false);
            expect (history.push (*r.engine, *session, error), error);
            expect (! history.step (true, *r.engine, *session, error));
        }

        beginTest ("an export plays an instrument's loop as it is: its track's effects are not put on it and its plugins are not needed");
        {
            Rig r (48000.0, 2.0, 4);
            auto& engine = *r.engine;
            auto info = std::make_unique<ProjectInfo>();
            juce::String error;
            const auto hooks = ProjectIO::pluginHooks();
            ProjectIO::pluginHooks() = {};
            ProjectIO::pluginHooks().save = [] (MixerStripKind kind, int index) -> juce::var
            {
                if (kind != MixerStripKind::Track || index != 0)
                    return {};
                auto* ghost = new juce::DynamicObject();
                ghost->setProperty ("name", "Ghost");   // not installed
                return juce::Array<juce::var> { juce::var (ghost) };
            };
            expect (InstrumentTracks::chooseSlot (engine, *info, 0, InstrumentPresets::indexOf ("ep-tine")));
            info->trackFx[0] = trackChain();
            auto& eq = info->trackFx[0][(size_t) TrackSlot::Eq1];
            eq.bypassed = false;
            eq.values[EqParam::Low] = 12.0f;
            info->applyFxStack (engine, MixerStripKind::Track, 0);
            const std::vector<float> loop (4800, 0.2f);
            const float* data[] { loop.data() };
            expect (engine.installClip (0, 0, data, 1, 4800));
            r.run (1024);
            const auto state = ProjectState::capture (engine, *info, nullptr, error);
            expect (state != nullptr, error);
            const auto directory = folder.getChildFile ("instrument-export");
            expect (directory.createDirectory().wasOk());
            for (const bool stems : { false, true })
            {
                auto job = std::make_unique<ProjectExport>();
                expect (job->prepare (*state, false, 0, stems, directory), job->error);
                job->run();
                expect (job->error.isEmpty() && job->result.exists(), job->error);
                const auto file = stems ? job->result.findChildFiles (juce::File::findFiles, false, "*.wav")[0] : job->result;
                std::vector<std::vector<float>> audio;
                expect (ProjectIO::readAudio (file, 48000, audio, error), error);
                for (const auto& channel : audio)
                    for (const int at : { 1500, 4500 })
                    {
                        const auto level = (int) channel.size() > at ? channel[(size_t) at] : 0.0f;
                        if (stems)
                            expectWithinAbsoluteError (level, 0.2f, 0.001f);
                        else
                            expect (level > 0.001f && level < 0.21f, juce::String (level));
                    }
            }
            ProjectIO::pluginHooks() = hooks;
        }

        beginTest ("Deleting a Loops row frees its slot, leaves its neighbours in theirs and supports undo and redo");
        {
            Rig r (48000.0, 2.0, 8, 3);
            auto& engine = *r.engine;
            auto info = std::make_unique<ProjectInfo>();
            ProjectHistory history;
            juce::String error;
            const auto settle = [&] { r.run (1024); info->loadPending = false; };
            info->trackNames[1] = "Guitar";
            info->trackNames[2] = "Keys";
            info->clipNames[2][0] = "Verse";
            expect (InstrumentTracks::chooseSlot (engine, *info, 2, InstrumentPresets::indexOf ("ep-tine")));
            engine.trackParams (2).pan.store (0.25f);
            engine.setSceneMute (2, 1, true);
            engine.setTrackMonitor (1, true);
            auto fx = trackChain();
            fx[TrackSlot::Delay].bypassed = false;
            info->setPlaybackFx (engine, 2, fx);
            const std::vector<float> first (2400, 0.1f), middle (3600, 0.2f), last (4800, 0.3f);
            const float* samples[] { first.data(), middle.data(), last.data() };
            for (int i = 0; i < 3; ++i)
                expect (engine.installClip (i, 0, samples + i, 1, 2400 + 1200 * i));
            expect (engine.installClip (1, 1, samples + 1, 1, 3600));
            r.post (Command::Type::SetSceneMaster, 2, 0);
            r.post (Command::Type::SetSceneLoop, 0, 2, 6400, 120.0);
            r.post (Command::Type::Select, 2, 0);
            for (int i = 1; i < 3; ++i)
            {
                juce::var missing (new juce::DynamicObject());
                missing.getDynamicObject()->setProperty ("track", i);
                missing.getDynamicObject()->setProperty ("scene", 2);
                missing.getDynamicObject()->setProperty ("file", juce::String (i) + ".wav");
                info->unloadedClips.add (missing);
            }
            settle();
            expect (history.push (engine, *info, error), error);
            engine.failClipUndoAllocationOnTrack = 2;   // (track 2 has nothing left to install)
            expect (! history.deleteLoopTrack (1, engine, *info, error));
            engine.failClipUndoAllocationOnTrack = -1;
            settle();
            expect (engine.transport().numTracks.load() == 3 && r.copyClip (1, 0) == middle);
            error.clear();
            expect (history.deleteLoopTrack (1, engine, *info, error), error);
            settle();
            const auto check = [&]
            {
                // slot 2 is free; track 3 stays where its switch is
                expect (engine.trackSlots() == TrackSlots { 3, 0 }.without (1));
                expectEquals (engine.transport().selectedTrack.load(), 2);
                expectEquals (engine.transport().sceneMasterTrack[0].load(), 2);
                expect (engine.transport().sceneLength[1].load() == 0 && engine.transport().sceneLength[2].load() == 6400,
                        "Only a scene emptied by the deletion should lose its timing");
                expect (engine.trackParams (0).monitor.load());
                expect (r.copyClip (0, 0) == first && r.copyClip (2, 0) == last);
                expect (r.state (1, 0) == ClipState::Empty && r.state (1, 1) == ClipState::Empty && engine.sceneMuted (2, 1));
                expect (info->trackNames[2] == "Keys" && info->clipNames[2][0] == "Verse");
                expect (engine.getTrackInstrument (2) != nullptr && info->playbackFx[2] == fx && info->playbackFx[1].empty());
                expectEquals (engine.trackParams (2).pan.load(), 0.25f);
                expect (info->keptFiles.contains ("1.wav") && info->unloadedClips.size() == 1
                        && (int) info->unloadedClips[0].getProperty ("track", -1) == 2);
            };
            check();
            expect (history.step (false, engine, *info, error), error);
            settle();
            expect (engine.transport().numTracks.load() == 3 && r.copyClip (1, 1) == middle);
            expect (info->trackNames[1] == "Guitar" && info->playbackFx[2] == fx && info->unloadedClips.size() == 2);
            expect (history.step (true, engine, *info, error), error);
            settle();
            check();
            expect (history.deleteLoopTrack (0, engine, *info, error), error);
            settle();
            expect (engine.trackSlots().number() == 1 && r.copyClip (2, 0) == last);
            expect (! history.deleteLoopTrack (2, engine, *info, error));
        }

        beginTest ("A failed project undo leaves playback, buffers, mixer and history intact");
        {
            Rig r (48000.0, 1.0, 2, 2);
            auto info = std::make_unique<ProjectInfo>();
            ProjectHistory history;
            juce::String error;
            const std::vector<float> before (4096, 0.1f), after (4096, 0.2f);
            const float* original[] { before.data() };
            const float* replacement[] { after.data() };
            expect (InstrumentTracks::chooseSlot (*r.engine, *info, 1, InstrumentPresets::indexOf ("ep-tine")));
            for (int t = 0; t < 2; ++t)
                expect (r.engine->installClip (t, 0, original, 1, 4096));
            r.run (512);
            expect (history.push (*r.engine, *info, error), error);

            expect (InstrumentTracks::chooseSlot (*r.engine, *info, 1, InstrumentTracks::kNoInstrument));
            info->trackNames[0] = "Current";
            r.engine->trackParams (0).volume.store (0.5f);
            expect (r.engine->installClip (0, 0, replacement, 1, 4096));
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::Launch, 0, 0);
            r.run (512);
            expect (r.state (0, 0) == ClipState::Playing);
            expect (history.push (*r.engine, *info, error), error);
            const auto* current = history.current();
            const auto checkFailure = [&] (const char* reason)
            {
                error.clear();
                expect (! history.step (false, *r.engine, *info, error));
                expect (error.contains (reason), error);
                r.run (512);   // expose any reset or partial installs left in the queue
                expect (history.current() == current && info->trackNames[0] == "Current");
                expect (r.engine->getTrackInstrument (1) == nullptr);
                expectEquals (r.engine->trackParams (0).volume.load(), 0.5f);
                expect (r.state (0, 0) == ClipState::Playing && r.copyClip (0, 0) == after);
                expect (r.length (1, 0) == 4096 && r.copyClip (1, 0) == before);
            };
            // Try a full queue and one with just enough room for ResetAll and the grid.
            for (int remaining : { 0, 2 })
            {
                for (int n = r.engine->freeCommandSlots(); n > remaining; --n) r.engine->post (Command {});
                expectEquals (r.engine->freeCommandSlots(), remaining);
                checkFailure ("queue");
            }
            r.engine->failClipUndoAllocationOnTrack = 1;   // first clip already prepared
            checkFailure ("memory");
            r.engine->failClipUndoAllocationOnTrack = -1;
            error.clear();
            expect (history.step (false, *r.engine, *info, error), error);
            r.run (512);
            expect (r.state (0, 0) == ClipState::Stopped && r.copyClip (0, 0) == before);
            expectEquals (r.engine->trackParams (0).volume.load(), 1.0f);
            ClipSnapshot restored;
            expect (r.engine->readClip (1, 0, restored) && r.engine->getTrackInstrument (1) != nullptr && r.copyClip (1, 0) == before,
                    "The loop is as it was, and so is its track's instrument");
        }

        beginTest ("project names count up by local date and skip existing files and folders");
        {
            const auto root = folder.getChildFile ("names");
            const juce::Time today (2026, 7, 12, 12, 0);
            expectEquals (suggestedProjectName (root, today), juce::String ("2026-08-12-1"));
            expect (root.getChildFile ("2026-08-12-1").createDirectory().wasOk());
            expectEquals (suggestedProjectName (root, today), juce::String ("2026-08-12-2"));
            expect (root.getChildFile ("2026-08-12-2").replaceWithText ("occupied"));
            expectEquals (suggestedProjectName (root, today), juce::String ("2026-08-12-3"));
            expectEquals (suggestedProjectName (root, juce::Time (2026, 7, 13, 12, 0)), juce::String ("2026-08-13-1"));
        }

        beginTest ("a fresh engine has one ready track and monitors only its selected input");
        {
            EngineConfig config;
            config.maxClipSeconds = 1.0;
            config.asyncPoolRefill = false;
            config.outputHeadroomDb = 0.0f;   // routing check: levels exact
            config.liveMonitorLiftDb = 0.0f;
            auto engine = std::make_unique<Engine> (config);
            expectEquals (engine->transport().numTracks.load(), 1);
            expectEquals (engine->transport().selectedTrack.load(), 0);
            const auto& firstTrack = engine->trackParams (0);
            expectEquals (firstTrack.inputChannel.load(), 0);
            expect (! firstTrack.stereoInput.load());
            engine->trackParams (1).inputChannel.store (1);
            engine->prepare (48000.0, 64, 2, 2);
            engine->service();

            const float input1[] { 0.25f, 0.25f }, input2[] { 0.8f, 0.8f };
            const float* input[] { input1, input2 };
            float left[2] {}, right[2] {};
            float* output[] { left, right };
            engine->process (input, 2, output, 2, 2);
            expect (! engine->transport().running.load());
            expectWithinAbsoluteError (left[1], 0.25f, 1.0e-6f);
            expectWithinAbsoluteError (right[1], 0.25f, 1.0e-6f);

            expect (engine->postAction (Action::CycleTrack1));
            engine->process (input, 2, output, 2, 2);
            expect (engine->slotStatus (0, 0).getState() == ClipState::Recording);
        }

        beginTest ("a new project resets the first track's recording and monitoring route");
        {
            Rig r;
            auto& t = r.engine->trackParams (0);
            t.inputChannel.store (1);
            t.stereoInput.store (true);
            t.monitor.store (false);
            t.mute.store (true);
            t.volume.store (0.0f);
            t.outputChannel.store (2);
            t.outputBus.store (1);
            r.post (Command::Type::ResetAll);
            r.post (Command::Type::SetGridSize, kDefaultTrackCount, kDefaultSceneCount);
            ProjectIO::resetMixer (*r.engine);
            r.block (1);
            expectEquals (r.engine->transport().numTracks.load(), 1);
            expectEquals (t.inputChannel.load(), 0);
            expect (! t.stereoInput.load());
            expect (t.monitor.load());
            expect (! t.mute.load());
            expectEquals (t.volume.load(), 1.0f);
            expectEquals (t.outputChannel.load(), 0);
            expectEquals (t.outputBus.load(), kMixerHardware);
        }

        beginTest ("save project folder (JSON + 32-bit float WAV)");
        const int64_t len = 12345;
        std::vector<float> l ((size_t) len), rch ((size_t) len);
        for (int64_t i = 0; i < len; ++i)
        {
            l[(size_t) i] = std::sin ((float) i * 0.01f) * 0.8f;
            rch[(size_t) i] = (float) (i % 100) / 100.0f - 0.5f;
        }

        ProjectInfo info;
        {
            Rig r;
            r.post (Command::Type::SetGridSize, 5, 6);
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            r.post (Command::Type::SetTempo, 0, 0, 0, 97.0);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Beat);
            r.post (Command::Type::SetTimeSignature, 0, 0, 7, 0.0, 8);
            r.post (Command::Type::SetMetronome, 0, 0, 1);
            r.post (Command::Type::SetMetronomeLevel, 0, 0, 0, 0.6);
            r.post (Command::Type::SetMetronomeAccentLevel, 0, 0, 0, 3.0);
            r.post (Command::Type::SetMetronomeSubdivisionLevel, 0, 0, 0, -21.0);
            r.post (Command::Type::SetMetronomeBeat, 2, 0, (int) MetronomeBeat::Silent);
            r.post (Command::Type::SetMetronomeSubdivision, 0, 0, (int) MetronomeSubdivision::Sixteenths);
            r.post (Command::Type::SetMetronomeSound, 0, 0, (int) MetronomeSound::Wood);
            r.post (Command::Type::SetMetronomeTiming, 0, 0, (int) MetronomeTiming::RecordingAndOverdub);
            r.run (64);
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 1, InstrumentPresets::indexOf ("ep-tine")));
            SceneStates::spread (*r.engine, info, 1);   // an instrument track in every scene
            r.run (64);
            const float* ptrs[2] = { l.data(), rch.data() };
            expect (r.engine->installClip (1, 2, ptrs, 2, len, 0.0, 3));
            auto& tp = r.engine->trackParams (1);
            tp.volume.store (0.7f);
            tp.pan.store (-0.3f);
            tp.stereoInput.store (true);
            tp.liveFx.store (false);
            tp.monitor.store (false);
            tp.inputTrim.store (1.5f);
            tp.outputBus.store (2);
            tp.sendBus.store (3);
            tp.sendLevel.store (0.25f);
            expect (r.engine->setBusOutputBus (2, 3));
            r.engine->busParams (2).volume.store (0.8f);
            r.engine->busParams (3).outputChannel.store (2);
            r.engine->outputParams (1).mute.store (true);
            r.engine->setMasterVolume (0.9f);
            r.engine->streamParams().source.store (1);
            r.engine->streamParams().destination.store (2);
            r.engine->streamParams().includeClick.store (true);
            r.engine->streamParams().volume.store (0.5f);
            r.run (64);
            expect (r.state (1, 2) == ClipState::Stopped);

            info.trackNames[1] = "Guitar";
            info.sceneNames[2] = "Chorus";
            info.clipNames[1][2] = "riff";
            info.busNames[2] = "Guitar group";
            // track 2 plays an instrument, so it has FX of its own; the looper's audio tracks
            // share the one input chain (docs/INPUT-FX.md)
            info.trackFx[1] = { defaultFxSlot (FxType::Drive), defaultFxSlot (FxType::Delay) };
            info.trackFx[1][0].bypassed = true;
            info.trackFx[1][1].mix = 0.33f;
            info.inputFx = FxStackConfig { defaultFxSlot (FxType::Wah) };
            r.engine->setBoardInput ({ 1, true });
            r.engine->setBoardTrim (1.25f);
            info.busFx[2] = { defaultFxSlot (FxType::HighPass) };
            info.outputFx[1] = { defaultFxSlot (FxType::Gain) };
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1);
            info.applyFxStack (*r.engine, MixerStripKind::Input, 0);
            info.applyFxStack (*r.engine, MixerStripKind::Bus, 2);
            info.applyFxStack (*r.engine, MixerStripKind::Output, 1);

            juce::String error;
            SceneStates::spread (*r.engine, info, 1);   // an instrument track in every scene
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            expect (folder.getChildFile (ProjectIO::kProjectFileName).existsAsFile());
            // each save writes new, uniquely named WAVs (the previous save stays intact until the JSON swap)
            expectEquals (folder.findChildFiles (juce::File::findFiles, false, "t2_s3_*.wav").size(), 1);
            expect (! folder.getChildFile ("audio").exists());
            ProjectDraft recovery;
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::Launch, 1, 2);
            r.run (128);
            expect (r.state (1, 2) == ClipState::Playing);
            ProjectWriter background;
            expect (recovery.prepare (*r.engine, info, folder, background.job, error), error);
            expect (! recovery.folder().exists());
            expect (background.startThread (juce::Thread::Priority::low));
            r.run (48000);
            expect (background.waitForThreadToExit (10000));
            expect (background.success, background.error);
            expect (r.state (1, 2) == ClipState::Playing);
            expectEquals (r.callbackAllocations, 0LL);
            recovery.committed (background.job);
            const auto temp = recovery.folder();
            expect (recovery.capture (*r.engine, info, folder, error), error);
            expectEquals (temp.findChildFiles (juce::File::findFiles, false, "t2_s3_*.wav").size(), 1);
            const auto manifest = temp.getChildFile (ProjectIO::kProjectFileName);
            const auto beforeFailure = manifest.loadFileAsString();
            ProjectIO::SaveJob failed;
            expect (recovery.prepare (*r.engine, info, folder, failed, error), error);
            expectEquals (failed.reused.size(), 1);
            failed.assets.emplace_back (temp.getChildFile ("failure.wav"), [] (juce::String&) { return false; });
            expect (! failed.commit (error));
            expectEquals (manifest.loadFileAsString(), beforeFailure);
            expectEquals (temp.findChildFiles (juce::File::findFiles, false, "t2_s3_*.wav").size(), 1);
            expect (recovery.clear() && ! temp.exists());
            expect (recovery.capture (*r.engine, info, folder, error), error);
            const auto extra = recovery.folder().getChildFile ("keep.wav");
            expect (extra.replaceWithText ("unrelated"));
            expect (! recovery.clear() && extra.existsAsFile());
            expect (! recovery.capture (*r.engine, info, extra, error));
            expect (folder.getChildFile (ProjectIO::kProjectFileName).existsAsFile());
        }

        beginTest ("load restores clips, names and settings");
        {
            Rig r (48000.0, 20.0, 0, kDefaultTrackCount);
            ProjectInfo loaded;
            juce::String error;
            expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
            r.run (64);

            expect (r.state (1, 2) == ClipState::Stopped);
            expectEquals ((juce::int64) r.length (1, 2), (juce::int64) len);
            expectEquals (r.slot (1, 2).channels.load(), 2);
            expectEquals (r.slot (1, 2).layerCount.load(), 3);
            int bad = 0;
            for (int64_t i = 0; i < len; ++i)
                if (r.sample (1, 2, i, 0) != l[(size_t) i] || r.sample (1, 2, i, 1) != rch[(size_t) i])
                    ++bad;
            expectEquals (bad, 0);

            const auto& ts = r.engine->transport();
            expectEquals (ts.numTracks.load(), 5);
            expectEquals (ts.numScenes.load(), 6);
            expectWithinAbsoluteError (ts.bpm.load(), 97.0, 1.0e-9);
            expectEquals (ts.mode.load(), (int) LoopMode::Tempo);
            expectEquals (ts.quantize.load(), (int) Quantize::Beat);
            expectEquals (ts.numerator.load(), 7);
            expectEquals (ts.denominator.load(), 8);
            expect (ts.metronomeOn.load());
            expectEquals (ts.metronomeLevel.load(), 0.6f);
            expectEquals (ts.metronomeAccentDb.load(), 3.0f);
            expectEquals (ts.metronomeSubdivisionDb.load(), -21.0f);
            expect (ts.metronomeBeats[2].load() == MetronomeBeat::Silent);
            expect (ts.metronomeSubdivision.load() == MetronomeSubdivision::Sixteenths);
            expect (ts.metronomeSound.load() == MetronomeSound::Wood);
            expect (ts.metronomeTiming.load() == MetronomeTiming::RecordingAndOverdub);
            expectEquals ((juce::int64) ts.masterLength.load(), (juce::int64) len);
            expectEquals (loaded.trackNames[1], juce::String ("Guitar"));
            expectEquals (loaded.sceneNames[2], juce::String ("Chorus"));
            expectEquals (loaded.clipNames[1][2], juce::String ("riff"));
            const auto& tp = r.engine->trackParams (1);
            expectWithinAbsoluteError (tp.volume.load(), 0.7f, 1.0e-6f);
            expectWithinAbsoluteError (tp.pan.load(), -0.3f, 1.0e-6f);
            expect (tp.stereoInput.load());
            expect (! tp.liveFx.load());
            expect (! tp.monitor.load());
            expectEquals (tp.inputTrim.load(), 1.5f);
            expectEquals (tp.outputBus.load(), 2);
            expectEquals (tp.sendBus.load(), 3);
            expectEquals (tp.sendLevel.load(), 0.25f);
            expectEquals (loaded.busNames[2], juce::String ("Guitar group"));
            expectEquals (r.engine->getBusOutputBus (2), 3);
            expectWithinAbsoluteError (r.engine->busParams (2).volume.load(), 0.8f, 1.0e-6f);
            expectEquals (r.engine->busParams (3).outputChannel.load(), 2);
            expect (r.engine->outputParams (1).mute.load());
            expectWithinAbsoluteError (r.engine->getMasterVolume(), 0.9f, 1.0e-6f);
            expectEquals (r.engine->streamParams().source.load(), 1);
            expectEquals (r.engine->streamParams().destination.load(), 2);
            expect (r.engine->streamParams().includeClick.load());
            expectWithinAbsoluteError (r.engine->streamParams().volume.load(), 0.5f, 1.0e-6f);
            // the stacks were saved in an older free layout: they load as the full track chain,
            // each effect on its slot with its on/off and settings, the other slots off
            expect (isTrackChain (loaded.trackFx[1]));
            expect (loaded.fxNotes.isEmpty());
            if (isTrackChain (loaded.trackFx[1]))
            {
                const auto& chain = loaded.trackFx[1];
                expect (chain[TrackSlot::Drive1] == [] { auto d = defaultFxSlot (FxType::Drive); d.bypassed = true; return d; }());
                expect (! chain[TrackSlot::Delay].bypassed);
                expectWithinAbsoluteError (chain[TrackSlot::Delay].mix, 0.33f, 1.0e-6f);
                expectEquals (fxActiveCount (chain), 1);
            }
            expect (dynamic_cast<MixerFxStack*> (r.engine->getTrackChain (1)) != nullptr);
            expect (r.engine->getTrackInstrument (1) != nullptr);
            // the input chain: its stack, the input it is on and its trim
            expect (loaded.inputFxLoaded);
            expect (isTrackChain (loaded.inputFx) && fxActiveCount (loaded.inputFx) == 1 && ! loaded.inputFx[TrackSlot::Wah].bypassed);
            expect (dynamic_cast<MixerFxStack*> (r.engine->getInputChain()) != nullptr);
            expect (r.engine->boardInput() == TrackInput { 1, true });
            expectEquals (r.engine->getBoardTrim(), 1.25f);
            // an audio track saves no FX: it has none
            {
                const auto saved = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
                expectEquals (saved.getProperty ("format", {}).toString(), juce::String ("LoopMind2"));
                expectEquals ((int) saved.getProperty ("version", 0), ProjectIO::kFormatVersion);
                expect (saved.getProperty ("requires", {}).toString().isNotEmpty());
                const auto tracks = saved.getProperty ("tracks", {});
                expect (! tracks[0].hasProperty ("fx") && ! tracks[0].hasProperty ("sceneFx"));
                expect (tracks[1].hasProperty ("fx") && ! tracks[1].hasProperty ("sceneFx"));
                for (const auto* gone : { "replayFx", "captureFxChanges", "replayFxChanges" })
                    expect (! tracks[1].hasProperty (gone), gone);
                const auto loop = saved.getProperty ("clips", {})[0];
                expect (loop.isObject() && ! loop.hasProperty ("printedFx") && ! loop.hasProperty ("fxChanges"), "a loop is its audio");
            }
            expect (dynamic_cast<MixerFxStack*> (r.engine->getBusChain (2)) != nullptr);
            expect (dynamic_cast<MixerFxStack*> (r.engine->getOutputChain (1)) != nullptr);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("legacy projects identify one layer and use direct hardware routes by default");
        {
            const auto manifest = folder.getChildFile (ProjectIO::kProjectFileName);
            const auto root = juce::JSON::parse (manifest.loadFileAsString());
            auto clips = root.getProperty ("clips", {});
            auto* array = clips.getArray();
            expect (array != nullptr && array->size() == 1);
            if (array != nullptr && array->size() == 1)
            {
                array->getReference (0).getDynamicObject()->removeProperty ("layers");
                root.getDynamicObject()->removeProperty ("mixer");
                root.getDynamicObject()->removeProperty ("numTracks");
                // as LoopMind 1 wrote it: format 1, no input chain, no instruments
                root.getDynamicObject()->setProperty ("format", "LoopMind");
                root.getDynamicObject()->setProperty ("version", 1);
                root.getDynamicObject()->removeProperty ("requires");
                root.getDynamicObject()->removeProperty ("inputFx");
                auto tracks = root.getProperty ("tracks", {});
                auto* track = tracks.getArray()->getReference (1).getDynamicObject();
                for (const auto* field : { "inputTrim", "outputBus", "sendBus", "sendLevel", "fx", "sceneFx", "instrument",
                                          "liveFx" })
                    track->removeProperty (field);
                track->setProperty ("printFx", true);
                expect (manifest.replaceWithText (juce::JSON::toString (root)));

                Rig r;
                ProjectInfo loaded;
                juce::String error;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                r.run (64);
                expectEquals (r.engine->transport().numTracks.load(), 4);
                expectEquals (r.slot (1, 2).layerCount.load(), 1);
                expectEquals (r.engine->trackParams (1).inputTrim.load(), 1.0f);
                expectEquals (r.engine->trackParams (1).outputBus.load(), kMixerHardware);
                expect (r.engine->trackParams (1).liveFx.load());
                expect (isTrackChain (loaded.trackFx[1]) && fxStackIsDry (loaded.trackFx[1]));
            }
        }

        beginTest ("app settings round trip incl. MIDI mappings");
        {
            MidiMapping m;
            m.bind (Target::action (Action::CycleTrack2), { MidiBinding::Type::CC, 1, 81, TriggerMode::AnyChange }, BoardSlot::B);
            AppSettings s;
            s.projectsDirectory = folder.getFullPathName();
            s.calibrationMs = -3.5;
            s.wantedMidiInputs.add ("usb-fbv-id");
            s.midiMappings = m.toVar();
            s.hasMetronomeRoutes = true;
            s.metronomeRouteDevice = "Scarlett 18i20";
            s.metronomeRoutes = defaultMetronomeRoutes (6);
            s.metronomeRoutes[2] = { 2, 1, -9.0f, true };
            const auto file = folder.getChildFile ("settings.json");
            expect (s.save (file));

            AppSettings s2;
            expect (s2.load (file));
            expectEquals (s2.projectsDirectory, s.projectsDirectory);
            expectWithinAbsoluteError (s2.calibrationMs, -3.5, 1.0e-9);
            expect (s2.wantedMidiInputs.contains ("usb-fbv-id"));
            expect (s2.hasMetronomeRoutes);
            expectEquals (s2.metronomeRouteDevice, juce::String ("Scarlett 18i20"));
            expectEquals (s2.metronomeRoutes[0].channel, 6);
            expectEquals (s2.metronomeRoutes[0].channels, 2);
            expectEquals (s2.metronomeRoutes[2].channel, 2);
            expectEquals (s2.metronomeRoutes[2].channels, 1);
            expectEquals (s2.metronomeRoutes[2].levelDb, -9.0f);
            expect (s2.metronomeRoutes[2].enabled);
            expect (! s2.metronomeRoutes[1].enabled);
            MidiMapping m2;
            m2.fromVar (s2.midiMappings);
            const auto e = m2.getEntry (m2.findBoardEntry (BoardSlot::B));
            expect (e.valid);
            expect (e.target == Target::action (Action::CycleTrack2));
            expect (e.binding.mode == TriggerMode::AnyChange);
            expectEquals ((int) e.binding.number, 81);
        }

        beginTest ("the record hold round trips in the app settings: 1.5 s when missing, out of range values clamp");
        {
            const auto file = folder.getChildFile ("recordHold.json");
            AppSettings s;
            expectEquals (s.recordHoldSeconds, 1.5);
            s.recordHoldSeconds = 2.3;
            expect (s.save (file));
            AppSettings restored;
            expect (restored.load (file));
            expectWithinAbsoluteError (restored.recordHoldSeconds, 2.3, 1.0e-9);

            const auto loaded = [&] (const juce::String& json)
            {
                expect (file.replaceWithText (json));
                AppSettings settings;
                settings.recordHoldSeconds = 2.0;
                expect (settings.load (file));
                return settings.recordHoldSeconds;
            };
            expectEquals (loaded (R"({"muteTiming":"bar"})"), 1.5);
            expectEquals (loaded (R"({"recordHoldSeconds":0.1})"), 0.6);
            expectEquals (loaded (R"({"recordHoldSeconds":99})"), 3.0);
        }

        beginTest ("Tiles opens all four performance views and split layouts respect the board choice");
        {
            AppSettings settings;
            auto& panes = settings.panes;
            expect (panes.preset() == PanePreset::Default);
            expectEquals (juce::String (panePresetName (panes.preset())), juce::String ("Tiles"));
            expect (panes.arrangement == PaneArrangement::Columns);
            expectEquals (panes.visibleCount(), 4);
            expect (! panes.isVisible (Pane::Edit));
            expect (footerBoardHidden (FooterBoard::Auto, panes));
            expect (! footerBoardHidden (FooterBoard::Full, panes));

            panes.applyPreset (PanePreset::Arrange);
            expect (panes.preset() == PanePreset::Arrange);
            expectEquals (panes.visibleCount(), 2);
            expect (panes.isVisible (Pane::Looper) && panes.isVisible (Pane::Song));
            expectEquals (paneRunPixels (1000, { panes.weights[(size_t) Pane::Looper],
                                                panes.weights[(size_t) Pane::Song] }, { 0, 0 })[0], 460);
            expect (footerBoardHidden (FooterBoard::Auto, panes));
            expect (! footerBoardHidden (FooterBoard::Full, panes));

            panes.applyPreset (PanePreset::Perform);
            expect (panes.preset() == PanePreset::Perform);
            expect (panes.visibleCount() == 1 && panes.isVisible (Pane::Looper));
            expect (! footerBoardHidden (FooterBoard::Auto, panes));
            expect (footerBoardHidden (FooterBoard::Hidden, panes));

            panes.applyPreset (PanePreset::Studio);
            expect (panes.preset() == PanePreset::Studio);
            expectEquals (panes.visibleCount(), 3);
            expect (panes.isVisible (Pane::Looper) && panes.isVisible (Pane::Pedalboard) && panes.isVisible (Pane::Keys));
            expect (panes.arrangement == PaneArrangement::Columns);
            expectWithinAbsoluteError (panes.mainSplit, 0.48, 1.0e-9);
            expectEquals (panes.weights[(size_t) Pane::Pedalboard], panes.weights[(size_t) Pane::Keys]);
            expect (footerBoardHidden (FooterBoard::Auto, panes));
            expect (! footerBoardHidden (FooterBoard::Full, panes));
        }

        beginTest ("Focus switches a single full-size pane and restores the saved Studio dividers after restart");
        {
            AppSettings settings;
            settings.footerBoard = FooterBoard::Full;
            auto& layout = settings.panes;
            layout.applyPreset (PanePreset::Studio);
            layout.setSplits (0.61, 0.37);
            const auto studio = layout;
            layout.applyPreset (PanePreset::Focus);
            expect (layout.focused == Pane::Looper);
            expectEquals (juce::String (panePresetName (layout.preset())), juce::String ("Focus"));
            for (auto pane : { Pane::Looper, Pane::Song, Pane::Pedalboard, Pane::Keys, Pane::Edit })
            {
                expect (layout.toggle (pane));
                expect (layout.preset() == PanePreset::Focus);
                expectEquals (layout.visibleCount(), 3);
                for (int p = 0; p < kPaneCount; ++p)
                {
                    expect (layout.isShown ((Pane) p) == (pane == (Pane) p));
                    expect (layout.isVisible ((Pane) p) == studio.isVisible ((Pane) p));
                }
                expect (footerBoardHidden (FooterBoard::Full, layout));
                expect (footerBoardHidden (FooterBoard::Auto, layout));
            }
            layout.applyPreset (PanePreset::Focus);
            expect (! layout.toggle (Pane::Count));
            expect (layout.isShown (Pane::Edit) && ! layout.isVisible (Pane::Edit));
            const auto file = folder.getChildFile ("focus.json");
            expect (settings.save (file));
            AppSettings back;
            expect (back.load (file));
            expect (back.panes == layout);
            back.panes.setFocus (Pane::Count);
            expect (back.panes == studio);
            expect (! footerBoardHidden (back.footerBoard, back.panes));
        }

        beginTest ("Focus preserves custom layouts and ignores malformed or missing saved pane names");
        {
            PaneLayout layout (PanePreset::Arrange);
            layout.arrangement = PaneArrangement::Stack;
            layout.setPairSplit (Pane::Looper, Pane::Song, 0.36);
            const auto custom = layout;
            layout.setFocus (Pane::Keys);
            layout.boardModeChanged (BoardMode::Pedalboard);
            expect (layout.isShown (Pane::Keys));
            layout.setFocus (Pane::Count);
            expect (layout == custom);
            auto saved = layout.toVar();
            expect (! saved.hasProperty ("focused"));
            expect (PaneLayout::fromVar (saved) == custom);
            saved.getDynamicObject()->setProperty ("focused", "unknown");
            expect (PaneLayout::fromVar (saved) == custom);
            saved.getDynamicObject()->setProperty ("focused", 2);
            expect (PaneLayout::fromVar (saved) == custom);

            layout.showOnly (Pane::Song);
            layout.applyPreset (PanePreset::Focus);
            expect (layout.focused == Pane::Song);
            layout.showOnly (Pane::Pedalboard);
            expect (layout.focused == Pane::Count && layout.isShown (Pane::Pedalboard));
            for (auto preset : { PanePreset::Default, PanePreset::Perform, PanePreset::Arrange, PanePreset::Studio })
            {
                layout.setFocus (Pane::Edit);
                layout.applyPreset (preset);
                expect (layout.focused == Pane::Count && layout.preset() == preset);
            }
        }

        beginTest ("switching the board leaves every named layout in place");
        {
            PaneLayout layout;
            for (const auto preset : { PanePreset::Default, PanePreset::Perform, PanePreset::Studio, PanePreset::Arrange })
            {
                layout.applyPreset (preset);
                const auto before = layout;
                layout.boardModeChanged (BoardMode::Pedalboard);
                expect (layout == before);
                layout.boardModeChanged (BoardMode::Loop);
                expect (layout == before);
            }
            layout.toggle (Pane::Edit);
            expect (footerBoardHidden (FooterBoard::Auto, layout));
        }

        beginTest ("Track sits beside Multitrack and gets its own main column");
        {
            PaneLayout panes;
            panes.showOnly (Pane::Song);
            panes.toggle (Pane::Edit);
            expect (PaneLayout::kMainGroup[1] == Pane::Song && PaneLayout::kMainGroup[2] == Pane::Edit);
            expect (footerBoardHidden (FooterBoard::Auto, panes));
            expect (! footerBoardHidden (FooterBoard::Full, panes));
            panes.toggle (Pane::Keys);
            expectWithinAbsoluteError (panes.mainSplit, 2.0 / 3.0, 1.0e-9);
            panes.setPairSplit (Pane::Song, Pane::Edit, 0.55);
            expect (PaneLayout::fromVar (panes.toVar()) == panes);
        }

        beginTest ("new split views balance by column and by pane in a row");
        {
            PaneLayout panes (PanePreset::Arrange);
            panes.setPairSplit (Pane::Looper, Pane::Song, 0.8);
            expect (panes.toggle (Pane::Pedalboard));
            expectWithinAbsoluteError (panes.mainSplit, 2.0 / 3.0, 1.0e-9);
            expectEquals (panes.weights[(size_t) Pane::Looper], panes.weights[(size_t) Pane::Song]);
            expect (panes.toggle (Pane::Keys));
            expectWithinAbsoluteError (panes.mainSplit, 2.0 / 3.0, 1.0e-9);
            expectEquals (panes.stackSplit, 0.5);
            panes.setArrangement (PaneArrangement::Row);
            expectEquals (panes.mainSplit, 0.5);
            expect (panes.toggle (Pane::Edit));
            expectEquals (panes.mainSplit, 0.6);
            expect (panes.weights == PaneLayout().weights);
            expect (panes.toggle (Pane::Song));
            expectEquals (panes.mainSplit, 0.5);
            panes.setArrangement (PaneArrangement::Columns);
            expectWithinAbsoluteError (panes.mainSplit, 2.0 / 3.0, 1.0e-9);
            panes.applyPreset (PanePreset::Arrange);
            expectEquals (panes.weights[(size_t) Pane::Looper], 1.6);
        }

        beginTest ("Tiles from 6.3 with its untouched Loops divider takes the wider default; a dragged one stays");
        {
            const auto saved = [] (double loops, const char* visible)
            {
                auto v = PaneLayout (PanePreset::Default).toVar();
                auto* o = v.getDynamicObject();
                o->setProperty ("visible", juce::JSON::parse (visible));
                o->setProperty ("defaultLoops", loops);
                auto* w = o->getProperty ("weights").getDynamicObject();
                w->setProperty ("looper", 2.0 * loops);
                w->setProperty ("song", 2.0 - 2.0 * loops);
                return PaneLayout::fromVar (juce::JSON::parse (juce::JSON::toString (v)));
            };
            const char* tiles = R"(["looper","song","pedalboard","keys"])";
            expect (saved (0.45, tiles) == PaneLayout (PanePreset::Default));
            expectEquals (saved (0.4, tiles).weights[(size_t) Pane::Looper], 0.8);
            auto alone = saved (0.45, R"(["looper"])");   // another layout was up
            expect (alone.preset() == PanePreset::Perform);
            alone.applyPreset (PanePreset::Default);
            expectEquals (alone.weights[(size_t) Pane::Looper], 2.0 * PaneLayout::kDefaultLoops);

            // Tiles reached by adding panes: equal shares on screen, the old default only remembered
            PaneLayout balanced (PanePreset::Arrange);
            balanced.setVisible (Pane::Pedalboard, true);
            balanced.setVisible (Pane::Keys, true);
            auto v = balanced.toVar();
            v.getDynamicObject()->setProperty ("defaultLoops", 0.45);
            auto back = PaneLayout::fromVar (v);
            expect (back == balanced);
            back.applyPreset (PanePreset::Default);
            expectEquals (back.weights[(size_t) Pane::Looper], 2.0 * PaneLayout::kDefaultLoops);
        }

        beginTest ("the divider above tools placed below has its own saved position");
        {
            PaneLayout panes (PanePreset::Default);
            panes.setMainSplit (0.55);
            expectEquals (panes.belowSplit, PaneLayout::kDefaultBelow);
            panes.setBelowSplit (0.6);
            expectEquals (panes.mainSplit, 0.55);
            auto back = PaneLayout::fromVar (panes.toVar());
            expect (back == panes);
            for (const auto other : { PanePreset::Arrange, PanePreset::Studio })
            {
                back.applyPreset (other);
                back.applyPreset (other, true);   // its own dividers only
                back = PaneLayout::fromVar (back.toVar());
                back.applyPreset (PanePreset::Default);
                expectEquals (back.belowSplit, 0.6);
            }
            back.setVisible (Pane::Edit, true);   // a custom layout's divider stays its own
            expectEquals (back.belowSplit, PaneLayout::kDefaultBelow);
            back.setBelowSplit (0.8);
            back = PaneLayout::fromVar (back.toVar());
            expectEquals (back.belowSplit, 0.8);
            back.setVisible (Pane::Edit, false);
            expectEquals (back.belowSplit, 0.6);
            back.applyPreset (PanePreset::Default, true);
            expectEquals (back.belowSplit, PaneLayout::kDefaultBelow);
        }

        beginTest ("an existing four-view layout seeds Tiles and keeps all three dividers independently");
        {
            const auto old = juce::JSON::parse (R"({"visible":["looper","song","pedalboard","keys"],"mainSplit":0.72,"weights":{"looper":0.8,"song":1.2,"pedalboard":1.1,"keys":0.9}})");
            auto panes = PaneLayout::fromVar (old);
            expect (panes.preset() == PanePreset::Default);
            panes.applyPreset (PanePreset::Arrange);
            panes.setPairSplit (Pane::Looper, Pane::Song, 0.35);
            panes.applyPreset (PanePreset::Studio);
            panes.setSplits (0.6, 0.3);
            auto restored = PaneLayout::fromVar (panes.toVar());
            restored.applyPreset (PanePreset::Default);
            expectEquals (restored.mainSplit, 0.72);
            expectEquals (restored.weights[(size_t) Pane::Looper], 0.8);
            expectEquals (restored.weights[(size_t) Pane::Pedalboard], 1.1);
            restored.setMainSplit (0.64);
            restored.setPairSplit (Pane::Looper, Pane::Song, 0.42);
            restored.setPairSplit (Pane::Pedalboard, Pane::Keys, 0.53);
            const auto original = restored;
            expect (restored.toggle (Pane::Edit) && restored.toggle (Pane::Edit));
            expect (restored == original);
            restored.applyPreset (PanePreset::Focus);
            auto back = PaneLayout::fromVar (restored.toVar());
            expect (back == restored);
            back.applyPreset (PanePreset::Default, true);
            expectEquals (back.mainSplit, PaneLayout::kDefaultSplit);
            expectEquals (back.weights[(size_t) Pane::Looper], 2.0 * PaneLayout::kDefaultLoops);
            expectEquals (back.stackSplit, PaneLayout::kDefaultStack);
            back.applyPreset (PanePreset::Arrange);
            expectEquals (back.weights[(size_t) Pane::Looper], 0.7);
            back.applyPreset (PanePreset::Studio);
            expectEquals (back.mainSplit, 0.6);
            expectEquals (back.stackSplit, 0.3);
        }

        beginTest ("preset dividers survive custom arrangements, a restart and resetting just one workspace");
        {
            AppSettings settings;
            auto& panes = settings.panes;
            panes.applyPreset (PanePreset::Arrange);
            panes.setPairSplit (Pane::Looper, Pane::Song, 0.56);
            panes.applyPreset (PanePreset::Studio);
            panes.setMainSplit (0.63);
            panes.setPairSplit (Pane::Pedalboard, Pane::Keys, 0.39);
            panes.arrangement = PaneArrangement::Row;
            expect (panes.preset() == PanePreset::Custom);
            panes.setSplits (0.42, 0.71);
            panes.applyPreset (PanePreset::Arrange);
            expectWithinAbsoluteError (panes.weights[(size_t) Pane::Looper], 1.12, 1.0e-9);
            panes.toggle (Pane::Edit);
            expect (panes.preset() == PanePreset::Custom);
            panes.setPairSplit (Pane::Looper, Pane::Song, 0.31);
            const auto file = folder.getChildFile ("workspace.json");
            expect (settings.save (file));

            AppSettings restored;
            expect (restored.load (file));
            auto& back = restored.panes;
            expect (back == panes);
            back.applyPreset (PanePreset::Perform);
            back.applyPreset (PanePreset::Arrange);
            expectWithinAbsoluteError (back.weights[(size_t) Pane::Looper], 1.12, 1.0e-9);
            back.applyPreset (PanePreset::Arrange, true);
            expectWithinAbsoluteError (back.weights[(size_t) Pane::Looper], 0.92, 1.0e-9);
            back.applyPreset (PanePreset::Studio);
            expectWithinAbsoluteError (back.mainSplit, 0.63, 1.0e-9);
            expectWithinAbsoluteError (back.weights[(size_t) Pane::Pedalboard], 0.78, 1.0e-9);
            back.applyPreset (PanePreset::Studio, true);
            expectWithinAbsoluteError (back.mainSplit, 0.48, 1.0e-9);
            expectWithinAbsoluteError (back.stackSplit, 0.5, 1.0e-9);
        }

        beginTest ("existing splits seed matching presets and invalid saved positions are safe");
        {
            const auto old = juce::JSON::parse (R"({"visible":["looper","song"],"weights":{"looper":1.4,"song":0.6}})");
            auto layout = PaneLayout::fromVar (old);
            layout.applyPreset (PanePreset::Studio);
            layout.applyPreset (PanePreset::Arrange);
            expectWithinAbsoluteError (layout.weights[(size_t) Pane::Looper], 1.4, 1.0e-9);
            layout.arrangement = PaneArrangement::Stack;
            expect (layout.preset() == PanePreset::Custom);
            expect (! footerBoardHidden (FooterBoard::Auto, layout));

            auto broken = PaneLayout::fromVar (juce::JSON::parse (R"({"studioSplit":9,"studioStack":"invalid"})"));
            broken.applyPreset (PanePreset::Studio);
            expectEquals (broken.mainSplit, PaneLayout::kMaxSplit);
            expectEquals (broken.stackSplit, 0.5);
        }

        beginTest ("each interface keeps its click destinations after switching and restarting");
        {
            AppSettings devices;
            expect (devices.selectMetronomeRoutes ("First interface", defaultMetronomeRoutes (6)));
            devices.setMetronomeRoute (0, { 4, 2, -5.0f, true });
            expect (devices.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (devices.metronomeRoutes[0].channel, 2);
            devices.setMetronomeRoute (0, { 5, 1, -13.0f, true });
            const auto file = folder.getChildFile ("devices.json");
            expect (devices.save (file));

            AppSettings reloaded;
            expect (reloaded.load (file));
            expect (! reloaded.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 5);
            expect (reloaded.selectMetronomeRoutes ("First interface", defaultMetronomeRoutes (6)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 4);
            expectEquals (reloaded.metronomeRoutes[0].levelDb, -5.0f);
            expect (reloaded.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 5);
            expectEquals (reloaded.metronomeRoutes[0].channels, 1);
            expectEquals (reloaded.metronomeRoutes[0].levelDb, -13.0f);
        }

        beginTest ("v0 settings retain the selected stereo output for migration");
        {
            const auto file = folder.getChildFile ("legacySettings.json");
            expect (file.replaceWithText (R"({"metronomeOutput":4})"));
            AppSettings legacy;
            expect (legacy.load (file));
            expect (! legacy.hasMetronomeRoutes);
            expectEquals (legacy.metronomeOutput, 4);
        }

        folder.deleteRecursively();
    }
};

static ProjectRoundTripTest projectRoundTripTest;
