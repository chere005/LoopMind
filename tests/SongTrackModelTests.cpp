// SONG tracks, Phase 2 (docs/SONG-TRACKS.md): the track list in the project (save, load, the
// migration of a project made before SONG tracks), SongModel's track edits, printing what comes
// from the LOOPER, and taking a finished recording.

#include "TestRig.h"
#include "instruments/Instrument.h"
#include "model/Project.h"
#include "model/SceneState.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

void putClip (Rig& r, int track, int scene, int64_t length, float value)
{
    std::vector<float> data ((size_t) length, value);
    const float* ptrs[] { data.data() };
    r.engine->installClip (track, scene, ptrs, 1, length);
    r.block (16);
    r.engine->service();
}

juce::File tempFolder()
{
    return juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile ("LoopMindSongTracks-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
}

SongItem constItem (int track, int64_t start, int64_t length, float value)
{
    auto take = std::make_shared<SongTake>();
    take->channels.push_back (std::vector<float> ((size_t) length, value));
    SongItem item;
    item.track = track;
    item.start = start;
    item.length = length;
    item.take = take;
    return item;
}

class SongTrackModelTest : public juce::UnitTest
{
public:
    SongTrackModelTest() : juce::UnitTest ("SongTrackModel", "SongTrackModel") {}

    void runTest() override
    {
        beginTest ("SONG tracks save and load: names, colours, settings, chains, and the items on them");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.addTrack ("Guitar"), 0);
            expectEquals (song.addTrack ("Bass"), 1);
            auto& bass = r.engine->songTrackParams (1);
            bass.volume.store (0.5f);
            bass.pan.store (-0.3f);
            bass.mute.store (true);
            bass.solo.store (true);
            bass.monitor.store (false);
            bass.inputChannel.store (1);
            bass.stereoInput.store (true);
            bass.inputTrim.store (1.5f);
            bass.outputChannel.store (2);
            bass.sendBus.store (1);
            bass.sendLevel.store (0.25f);
            info.songTracks[1].fx[1].bypassed = false;   // one effect on
            info.applyFxStack (*r.engine, MixerStripKind::SongTrack, 1);
            song.insert (constItem (1, 100, 2000, 0.5f));
            const auto guitarColour = info.songTracks[0].colour;

            const auto folder = tempFolder();
            juce::String error;
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            {
                Rig r2;
                ProjectInfo loaded;
                expect (ProjectIO::load (*r2.engine, loaded, folder, error), error);
                expectEquals ((int) loaded.songTracks.size(), 2);
                expectEquals (r2.engine->getNumSongTracks(), 2);
                if (loaded.songTracks.size() == 2)
                {
                    expectEquals (loaded.songTracks[0].name, juce::String ("Guitar"));
                    expectEquals (loaded.songTracks[1].name, juce::String ("Bass"));
                    expectEquals (loaded.songTracks[0].colour, guitarColour);
                    expectEquals (fxActiveCount (loaded.songTracks[0].fx), 0);
                    expectEquals (fxActiveCount (loaded.songTracks[1].fx), 1);
                    expect (r2.engine->getSongTrackChain (1) != nullptr, "the chain is installed in the engine");
                    const auto& p = r2.engine->songTrackParams (1);
                    expectWithinAbsoluteError (p.volume.load(), 0.5f, 1e-6f);
                    expectWithinAbsoluteError (p.pan.load(), -0.3f, 1e-6f);
                    expect (p.mute.load() && p.solo.load() && ! p.monitor.load());
                    expectEquals (p.inputChannel.load(), 1);
                    expect (p.stereoInput.load());
                    expectWithinAbsoluteError (p.inputTrim.load(), 1.5f, 1e-6f);
                    expectEquals (p.outputChannel.load(), 2);
                    expectEquals (p.sendBus.load(), 1);
                    expectWithinAbsoluteError (p.sendLevel.load(), 0.25f, 1e-6f);
                }
                expectEquals ((int) loaded.songItems.size(), 1);
                if (! loaded.songItems.empty())
                    expectEquals (loaded.songItems[0].track, 1);
            }
            folder.deleteRecursively();
        }

        beginTest ("an old project's SONG items get a SONG track per index used, named after the LOOPER track, all default");
        {
            Rig r;
            ProjectInfo info;
            info.trackNames[0] = "Lead";
            info.trackNames[2] = "Pads";
            SongModel song (*r.engine, info);
            song.insert (constItem (0, 0, 1000, 0.5f));
            song.insert (constItem (2, 0, 1000, 0.5f));
            const auto folder = tempFolder();
            juce::String error;
            expect (ProjectIO::save (*r.engine, info, folder, error), error);

            // as a project saved before SONG tracks: the song has no "tracks"
            const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
            auto root = juce::JSON::parse (file.loadFileAsString());
            auto* song_ = root.getProperty ("song", {}).getDynamicObject();
            expect (song_ != nullptr);
            if (song_ != nullptr)
                song_->removeProperty ("tracks");
            expect (file.replaceWithText (juce::JSON::toString (root)));

            Rig r2;
            ProjectInfo loaded;
            expect (ProjectIO::load (*r2.engine, loaded, folder, error), error);
            expectEquals ((int) loaded.songTracks.size(), 3);
            expectEquals (r2.engine->getNumSongTracks(), 3);
            if (loaded.songTracks.size() == 3)
            {
                expectEquals (loaded.songTracks[0].name, juce::String ("Lead"));
                expectEquals (loaded.songTracks[2].name, juce::String ("Pads"));
                for (const auto& t : loaded.songTracks)
                    expectEquals (fxActiveCount (t.fx), 0);
                expectEquals (r2.engine->songTrackParams (2).volume.load(), 1.0f);
                // all three monitor the same input: the load keeps one (the selected strip, the first)
                expect (r2.engine->songTrackParams (0).monitor.load());
                expect (! r2.engine->songTrackParams (2).monitor.load());
            }
            folder.deleteRecursively();
        }

        beginTest ("a project with no song loads with no SONG tracks, and a new project clears them");
        {
            Rig r;
            ProjectInfo info;
            const auto folder = tempFolder();
            juce::String error;
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            Rig r2;
            ProjectInfo loaded;
            SongModel other (*r2.engine, loaded);
            other.addTrack ("Stale");
            expectEquals (r2.engine->getNumSongTracks(), 1);
            expect (ProjectIO::load (*r2.engine, loaded, folder, error), error);
            expect (loaded.songTracks.empty());
            expectEquals (r2.engine->getNumSongTracks(), 0);
            folder.deleteRecursively();

            other.addTrack ("Again");
            ProjectIO::resetMixer (*r2.engine);
            expectEquals (r2.engine->getNumSongTracks(), 0);
        }

        beginTest ("tracks: add, rename and delete are undo steps; deleting takes the track's items and moves later ones up");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addTrack ("A");
            song.addTrack ("B");
            song.addTrack ("C");
            expectEquals (song.numTracks(), 3);
            expectEquals (song.selectedTrack(), 2);
            expectEquals (r.engine->selectedSongTrack(), 2);
            expectEquals (r.engine->getNumSongTracks(), 3);
            const auto a = song.insert (constItem (0, 0, 1000, 0.1f));
            const auto b = song.insert (constItem (1, 0, 1000, 0.2f));
            const auto c = song.insert (constItem (2, 0, 1000, 0.3f));
            r.engine->songTrackParams (2).volume.store (0.25f);

            expect (song.renameTrack (1, "Bass"));
            expectEquals (song.trackName (1), juce::String ("Bass"));
            expect (song.undo());
            expectEquals (song.trackName (1), juce::String ("B"));
            expect (song.redo());

            expect (song.removeTrack (1));
            expectEquals (song.numTracks(), 2);
            expectEquals (r.engine->getNumSongTracks(), 2);
            expect (song.find (b) == nullptr, "its items go with it");
            expect (song.find (a) != nullptr && song.find (a)->track == 0);
            expect (song.find (c) != nullptr && song.find (c)->track == 1, "later tracks move up");
            expectEquals (song.trackName (1), juce::String ("C"));
            expectWithinAbsoluteError (r.engine->songTrackParams (1).volume.load(), 0.25f, 1e-6f);   // its settings moved with it
            expect (song.undo(), "removing a track is one undo step");
            expectEquals (song.numTracks(), 3);
            expect (song.find (b) != nullptr && song.find (b)->track == 1);
            expect (song.find (c)->track == 2);
            expectEquals (song.trackName (1), juce::String ("Bass"));
            expectWithinAbsoluteError (r.engine->songTrackParams (2).volume.load(), 0.25f, 1e-6f);
            expect (! song.removeTrack (5));
        }

        beginTest ("a lane moves with everything it owns, as one undo step, and never while a take records");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            for (const auto* name : { "Same", "Same", "Same", "D" })   // (equal names: the step must still be seen)
                song.addTrack (name);
            for (auto& track : info.songTracks)
                track.colour = 3;
            std::array<int, 4> ids {};
            for (int t = 0; t < 4; ++t)
            {
                ids[(size_t) t] = song.insert (constItem (t, t * 500, 1000, 0.1f));
                r.engine->songTrackParams (t).volume.store (0.2f * (float) (t + 1));
                r.engine->songTrackParams (t).solo.store (t == 0);
            }
            auto stacked = constItem (0, 4000, 1000, 0.2f);
            stacked.stack = 7;
            const auto member = song.insert (stacked);
            info.songTracks[0].captureScene = 2;
            expect (song.setInstrumentPreset (0, 1));
            info.songTracks[0].fx[0].bypassed = ! info.songTracks[0].fx[0].bypassed;
            const auto fx = info.songTracks[0].fx;
            expect (fx != info.songTracks[1].fx);
            juce::var kept (new juce::DynamicObject()), keptItem (new juce::DynamicObject());
            keptItem.getDynamicObject()->setProperty ("track", 0);
            kept.getDynamicObject()->setProperty ("items", juce::Array<juce::var> { keptItem });
            info.unloadedSongTakes.add (kept);
            const auto keptTrack = [&] { return (int) info.unloadedSongTakes[0].getProperty ("items", {})[0].getProperty ("track", -1); };
            expect (song.isArmed (3) && song.toggleArm (0));   // (the last lane added came armed)
            song.selectTrack (0);

            const auto check = [&] (std::array<int, 4> at, const char* what)   // at[t]: where lane t is now
            {
                for (int t = 0; t < 4; ++t)
                {
                    expectEquals (song.find (ids[(size_t) t])->track, at[(size_t) t], what);
                    expectWithinAbsoluteError (r.engine->songTrackParams (at[(size_t) t]).volume.load(), 0.2f * (float) (t + 1), 1.0e-6f, what);
                    expect (r.engine->songTrackParams (at[(size_t) t]).solo.load() == (t == 0), what);
                    expect (song.isArmed (at[(size_t) t]) == (t == 0 || t == 3), what);
                }
                const auto first = at[0];
                expect (song.find (member)->track == first && song.find (member)->stack == 7, what);
                expectEquals (info.songTracks[(size_t) first].captureScene, 2, what);
                expectEquals (info.songTracks[(size_t) first].instrumentPreset, 1, what);
                expect (r.engine->getSongInstrument (first) != nullptr && r.engine->getSongInstrument (at[1]) == nullptr, what);
                expect (info.songTracks[(size_t) first].fx == fx, what);
                expectEquals (keptTrack(), first, what);
                expect (song.selectedTrack() == first && r.engine->selectedSongTrack() == first, what);
                expectEquals (song.trackName (at[3]), juce::String ("D"), what);
            };
            check ({ 0, 1, 2, 3 }, "before");
            expect (song.moveTrack (0, 2));
            check ({ 2, 0, 1, 3 }, "moved down");
            expect (song.undo());
            check ({ 0, 1, 2, 3 }, "undone");
            expect (song.redo());
            check ({ 2, 0, 1, 3 }, "done again");
            expect (song.moveTrack (2, 0));
            check ({ 0, 1, 2, 3 }, "moved up");
            expect (song.moveTrack (3, 1));
            check ({ 0, 2, 3, 1 }, "another past it");
            expect (song.undo() && song.undo() && song.undo());
            check ({ 0, 1, 2, 3 }, "all undone");
            expect (! song.moveTrack (0, 0) && ! song.moveTrack (-1, 0) && ! song.moveTrack (0, 4));

            juce::String said;
            song.onMessage = [&said] (const juce::String& m) { said = m; };
            expect (r.engine->startSongRecord (1));
            r.run (512);
            expect (! song.moveTrack (0, 2) && said.isNotEmpty());
            check ({ 0, 1, 2, 3 }, "a take records");
        }

        beginTest ("a lane's new number moves no MON: move, undo, redo and a lane removed above it");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            for (const auto* name : { "C", "A", "B" })
                song.addTrack (name);
            song.selectTrack (1);
            r.engine->service();
            r.engine->setSongTrackMonitor (2, true);   // B's own button: A stays selected
            r.engine->service();
            const auto check = [&] (int a, int b, const char* what)
            {
                r.engine->service();
                r.engine->service();
                expectEquals (song.selectedTrack(), a, what);
                for (int t = 0; t < song.numTracks(); ++t)
                    expect (r.engine->songTrackParams (t).monitor.load() == (t == b), juce::String (what) + ", lane " + juce::String (t + 1));
            };
            check (1, 2, "before");
            expect (song.moveTrack (1, 2));
            check (2, 1, "A below B");
            expect (song.undo());
            check (1, 2, "undone");
            expect (song.redo());
            check (2, 1, "done again");
            expect (song.removeTrack (0));
            check (1, 0, "C removed");
        }

        beginTest ("an instrument lane is one undo step and plays its sound");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.addInstrumentTrack (2), 0);
            expect (info.songTracks[0].instrumentPreset == 2 && r.engine->getSongInstrument (0) != nullptr);
            expect (song.undo() && song.numTracks() == 0);
            expect (song.redo() && r.engine->getSongInstrument (0) != nullptr);
            expectEquals (song.addInstrumentTrack (-1), -1);
        }

        beginTest ("an item undo does not undo a fader move; there is room for 16 tracks and no more");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addTrack ("A");
            const auto id = song.insert (constItem (0, 0, 1000, 0.1f));
            r.engine->songTrackParams (0).volume.store (0.5f);
            auto item = *song.find (id);
            item.start = 500;
            song.update (item);
            expect (song.undo());
            expectEquals (song.find (id)->start, (int64_t) 0);
            expectWithinAbsoluteError (r.engine->songTrackParams (0).volume.load(), 0.5f, 1e-6f);

            for (int i = 1; i < kMaxSongTracks; ++i)
                expectEquals (song.addTrack(), i);
            expectEquals (song.addTrack(), -1);
            expectEquals (song.numTracks(), kMaxSongTracks);
        }

        beginTest ("a loop brought from the LOOPER arrives as it sounds there, at its loop level: as recorded, printed only through Playback FX");
        {
            Rig r;
            ProjectInfo info;
            // track 1: an audio track. Its loop carries its sound (it was recorded through the
            // input chain); whatever the input chain plays now is not put on top
            putClip (r, 0, 0, 4000, 0.25f);
            for (auto& slot : info.inputFx)
                if (slot.type == FxType::Drive)
                {
                    slot.bypassed = false;
                    break;
                }
            info.applyFxStack (*r.engine, MixerStripKind::Input, 0);
            r.engine->trackParams (0).volume.store (0.5f);
            r.engine->trackParams (0).pan.store (0.4f);
            SongModel song (*r.engine, info);
            song.addTrack ("Song");
            const auto id = song.addClip (0, 0, 0, 0);
            expect (id != 0);
            const auto* item = song.find (id);
            expect (item != nullptr);
            if (item != nullptr)
            {
                expect (! item->printed, "nothing was rendered: the audio is the loop's");
                expectWithinAbsoluteError (item->gain, 0.5f, 1e-4f);   // the loop's level
                expectWithinAbsoluteError (item->pan, 0.4f, 1e-4f);
                expect (item->take->length() == 4000);
                expectEquals (item->take->channels[0][2000], 0.25f, "the wet loop moves sample for sample");
            }

            // track 3: an instrument track. Its loop has its effects in its audio already: what the
            // instrument plays through now is not put on top
            r.engine->setTrackInstrument (2, std::make_unique<SignalInstrument> (0.0f));
            for (auto& slot : info.trackFx[2])
                if (slot.type == FxType::Drive)
                {
                    slot.bypassed = false;
                    break;
                }
            info.applyFxStack (*r.engine, MixerStripKind::Track, 2);
            putClip (r, 2, 1, 4000, 0.25f);
            r.engine->trackParams (2).volume.store (0.5f);
            const auto keysId = song.addClip (2, 1, 0, 8000);
            const auto* keys = song.find (keysId);
            expect (keys != nullptr);
            if (keys != nullptr)
            {
                expect (! keys->printed);
                expectWithinAbsoluteError (keys->gain, 0.5f, 1e-4f);
                expect (keys->take->length() == 4000);
                expectEquals (keys->take->channels[0][2000], 0.25f, "sample for sample");
            }

            // with Playback FX the loop sounds through them in the LOOPER: they are printed
            info.setPlaybackFx (*r.engine, 2, info.trackFx[2]);
            r.block (64);
            const auto fxScene = SceneStates::follow (*r.engine, info);
            putClip (r, 2, fxScene, 4000, 0.25f);
            const auto wetId = song.addClip (2, fxScene, 0, 16000);
            const auto* wet = song.find (wetId);
            expect (wet != nullptr);
            if (wet != nullptr)
            {
                expect (wet->printed);
                expect (wet->take->length() == 4000);
                expect (std::abs (wet->take->channels[0][2000] - 0.25f) > 0.01f, "the Playback FX are in the print");
            }
            r.post (Command::Type::Clear, 2, fxScene);
            r.block (64);
            // a scene comes the same way, on the song tracks of the same number
            putClip (r, 1, 0, 4000, 0.25f);
            const auto ids = song.addScene (0, 8000);
            expectEquals ((int) ids.size(), 2);
            expectEquals (song.numTracks(), 2, "a SONG track is added for the second loop");
        }

        beginTest ("record arms follow tracks across deletion and undo, independently of selection and edits");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expect (! song.startArmedRecording());
            song.addTrack ("A");
            song.addTrack ("B");
            song.addTrack ("C");
            for (int t = 0; t < 3; ++t)
                r.engine->setSongTrackInput (t, t, false);   // an input each: this is not about sharing one
            int changes = 0;
            song.onChanged = [&changes] { ++changes; };
            expect (! song.toggleArm (-1) && ! song.toggleArm (3));
            expect (song.toggleArm (1) && song.isArmed (2));
            song.selectTrack (0);
            expectEquals (changes, 0, "arming does not dirty the project");
            expectEquals ((int) song.armedMask(), 6);
            expect (song.removeTrack (1));
            expect (song.isArmed (1) && ! song.isArmed (2));
            expect (song.toggleArm (1));   // C turned off since the deletion
            expect (song.undo());
            expect (song.isArmed (1) && ! song.isArmed (2), "B returns armed, C stays off");
            expect (song.redo());
            expectEquals ((int) song.armedMask(), 0);
            expectEquals (song.addTrack ("D"), 2);
            expect (song.isArmed (2));
            expect (song.undo());
            expectEquals ((int) song.armedMask(), 0);
            expect (song.redo() && song.isArmed (2));
            song.projectLoaded();
            expectEquals ((int) r.engine->songArmMask(), 0);
        }

        beginTest ("one armed lane per input: arming, adding, another input, and a stereo pair over its channels");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            auto& e = *r.engine;
            r.engine->setTrackInput (0, 0, false);   // the first lane copies the live track's input
            expectEquals (song.addTrack ("A"), 0);
            expectEquals ((int) song.armedMask(), 1, "an added lane comes armed");
            expect (song.addTrack ("B") == 1 && song.selectedTrack() == 1);
            expectEquals ((int) song.armedMask(), 2, "and disarms the lane on its input");
            expect (song.toggleArm (0));
            expectEquals ((int) song.armedMask(), 1);
            expect (song.toggleArm (0));
            expectEquals ((int) song.armedMask(), 0, "disarming arms nothing");

            e.setSongTrackInput (1, 1, false);
            song.inputChanged (1);
            expectEquals ((int) song.armedMask(), 0, "an input change arms nothing");
            expect (song.toggleArm (0) && song.toggleArm (1));
            expectEquals ((int) song.armedMask(), 3, "inputs 1 and 2 record together");

            expectEquals (song.addTrack ("Pair"), 2);
            expectEquals ((int) song.armedMask(), 5, "only the lane on input 2 gives way");
            e.setSongTrackInput (2, 0, true);
            song.inputChanged (2);
            expectEquals ((int) song.armedMask(), 4, "the lane just changed to 1-2 keeps its arm");
            expect (song.toggleArm (1));
            expectEquals ((int) song.armedMask(), 2, "mono 2 disarms stereo 1-2");
            expect (song.toggleArm (0) && song.armedMask() == 3 && song.toggleArm (2));
            expectEquals ((int) song.armedMask(), 4, "stereo 1-2 disarms both of its channels");

            // the armed lane changes onto another armed lane's input
            e.setSongTrackInput (2, 2, false);
            expect (song.toggleArm (0) && song.armedMask() == 5);
            e.setSongTrackInput (0, 2, false);
            song.inputChanged (0);
            expectEquals ((int) song.armedMask(), 1);

            // a take running: nothing changes
            expect (song.toggleArm (1) && song.armedMask() == 3);
            expect (song.startArmedRecording());
            e.setSongTrackInput (1, 2, false);   // onto lane 1's input
            song.inputChanged (1);
            expectEquals ((int) song.armedMask(), 3, "an input change during a take disarms nothing");
            expect (! song.toggleArm (2) && song.armedMask() == 3);
        }

        beginTest ("the keys play the armed instrument lane, else the selected one, whatever audio lanes are armed");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            auto& e = *r.engine;
            song.addTrack ("Guitar");
            expectEquals (song.addInstrumentTrack (0), 1);
            expect (song.toggleArm (1));   // off: only audio is armed from here
            expectEquals (song.addTrack ("Voice"), 2);
            e.setAppMode (AppMode::Song);
            r.run (256);
            const auto playsOnly = [&] (int lane, const char* what)
            {
                const uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 }, silence[3] { 0xb0, 120, 0 };
                e.pushKeyboardMidi (3, on, 3);
                r.run (256);
                for (int t = 0; t < song.numTracks(); ++t)
                    if (const auto* sound = e.getSongInstrument (t))
                        expect ((sound->activeVoices() > 0) == (t == lane), juce::String (what) + ", lane " + juce::String (t + 1));
                expectEquals ((int) e.songKeysMask(), lane >= 0 ? (int) songTrackBit (lane) : 0, what);
                e.pushKeyboardMidi (3, off, 3);
                e.pushKeyboardMidi (3, silence, 3);
                r.run (4096);
            };
            expectEquals ((int) song.armedMask(), 4);
            playsOnly (-1, "Voice armed and selected: no lane");
            song.selectTrack (1);
            playsOnly (1, "Voice armed, Keys selected");
            expectEquals ((int) e.songPerformanceMask(), 4, "Record still takes the armed lane");
            expect (song.startArmedRecording());
            r.run (512);
            playsOnly (1, "and while Voice records");
            e.stopSongRecord();
            r.run (1024);
            song.serviceRecording();
            expect (song.toggleArm (1));
            playsOnly (1, "Keys armed and selected");
            expectEquals (song.addInstrumentTrack (1), 3);
            song.selectTrack (1);
            r.run (256);
            playsOnly (3, "another instrument lane armed");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("one armed instrument lane: they all play the same keys; audio arms are apart from it");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addTrack ("Guitar");
            expectEquals (song.addInstrumentTrack (0), 1);
            expectEquals ((int) song.armedMask(), 3, "the guitar and the keys record together");
            expectEquals (song.addInstrumentTrack (1), 2);
            expectEquals ((int) song.armedMask(), 5);
            expect (song.toggleArm (1));
            expectEquals ((int) song.armedMask(), 3);

            // an armed lane changing its source follows the input rule
            expect (song.setInstrumentPreset (0, 2));
            expectEquals ((int) song.armedMask(), 1, "it plays the keys now, and keeps its arm");
            expect (song.toggleArm (1) && song.toggleArm (2) && song.armedMask() == 4);
            expect (song.undo());
            expectEquals ((int) song.armedMask(), 4);
        }

        beginTest ("undo, redo, removing and moving a lane keep one armed lane per input");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            auto& e = *r.engine;
            song.addTrack ("A");
            song.addTrack ("B");   // the same input: B is armed
            expect (song.removeTrack (1));
            expectEquals ((int) song.armedMask(), 0);
            expect (song.toggleArm (0));
            expect (song.undo());
            expect (song.numTracks() == 2 && song.armedMask() == 1, "B returns, and loses to A, armed since");
            expect (song.redo() && song.armedMask() == 1);
            expect (song.undo() && song.toggleArm (1) && song.removeTrack (1) && song.undo());
            expectEquals ((int) song.armedMask(), 2, "with nothing else armed B returns armed");

            // the same for a lane an undone add takes away and a redo brings back
            expectEquals (song.addTrack ("C"), 2);
            expectEquals ((int) song.armedMask(), 4);
            expect (song.undo() && song.armedMask() == 0 && song.toggleArm (0) && song.redo());
            expect (song.numTracks() == 3 && song.armedMask() == 1);

            // a lane removed above, and lanes in another order: the arms follow their lanes
            e.setSongTrackInput (2, 1, false);
            expect (song.toggleArm (2) && song.armedMask() == 5);
            expect (song.moveTrack (0, 2));
            expectEquals ((int) song.armedMask(), 6);
            expect (song.undo() && song.armedMask() == 5);
            expect (song.removeTrack (1) && song.armedMask() == 3);
            expect (song.undo() && song.armedMask() == 5);

            // a source change undone: the lane that goes back loses to the one armed meanwhile
            expect (song.setInstrumentPreset (0, 0) && song.toggleArm (1));
            expectEquals ((int) song.armedMask(), 7);
            expect (song.undo());
            expectEquals ((int) song.armedMask(), 6);
        }

        beginTest ("changing between audio and keys preserves existing clips, undo and one monitor per hardware input");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addTrack ("Guitar");
            song.addTrack ("Keys");
            const auto original = constItem (1, 1000, 800, 0.3f);
            const auto id = song.insert (original);
            song.selectTrack (0);
            r.engine->setSongTrackMonitor (0, true);
            auto& guitar = r.engine->songTrackParams (0);
            const auto& keys = r.engine->songTrackParams (1);
            expect (guitar.monitor.load() && ! keys.monitor.load());
            expect (song.isArmed (1));
            const auto preset = InstrumentPresets::defaultIndex();
            expect (! song.setInstrumentPreset (1, InstrumentPresets::count()));
            expect (song.setInstrumentPreset (1, preset));
            expect (r.engine->getSongInstrument (1) != nullptr && guitar.monitor.load() && keys.monitor.load());
            expect (song.find (id) && song.find (id)->take == original.take);
            expect (song.setInstrumentPreset (1, -1));
            expect (r.engine->getSongInstrument (1) == nullptr && guitar.monitor.load() && ! keys.monitor.load());
            guitar.volume.store (0.37f);
            expect (song.undo() && r.engine->getSongInstrument (1) != nullptr);
            expectEquals (guitar.volume.load(), 0.37f);
            expect (song.undo() && r.engine->getSongInstrument (1) == nullptr);
            expectEquals (guitar.volume.load(), 0.37f);
            expect (guitar.monitor.load() && ! keys.monitor.load());
            expect (song.redo() && r.engine->getSongInstrument (1) != nullptr);
            expect (song.isArmed (1) && song.find (id) && song.find (id)->take == original.take);
        }

        beginTest ("nonadjacent armed tracks land together, Undo takes the group, a pedal hold takes only its lane");
        {
            Rig r (48000.0, 5.0, 0, 2);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addTrack ("Left");
            song.addTrack ("Unarmed");
            song.addTrack ("Right");
            song.selectTrack (1);
            r.engine->setAppMode (AppMode::Song);
            r.source = [] (int64_t, int channel) { return channel == 0 ? 0.5f : -0.25f; };
            r.engine->songTrackParams (0).inputChannel.store (0);
            r.engine->songTrackParams (2).inputChannel.store (1);
            expect (song.toggleArm (0) && song.isArmed (2));
            int changes = 0;
            song.onChanged = [&changes] { ++changes; };
            r.engine->song().locate (4000);
            expect (song.startArmedRecording());
            expect (! song.toggleArm (1) && ! song.removeTrack (1) && ! song.undo());
            expect (! song.setInstrumentPreset (0, InstrumentPresets::defaultIndex()));
            r.run (4096);
            expect (! song.startArmedRecording());
            expect (! song.toggleArm (0) && song.addTrack() == -1);
            const auto finish = [&]
            {
                r.engine->stopSongRecord();
                r.run (1024);
                song.serviceRecording();
            };
            song.beginGesture();
            finish();
            expect (song.items().empty(), "a punch waits for the active drag to finish");
            song.endGesture();
            song.serviceRecording();
            expectEquals (changes, 1, "publish once for the group");
            expectEquals ((int) song.items().size(), 2);
            if (song.items().size() == 2)
            {
                const auto& a = song.items()[0];
                const auto& b = song.items()[1];
                expect (a.track == 0 && b.track == 2);
                expect (a.start == 4000 && b.start == a.start && a.length > 0 && a.length == b.length);
                if (a.take && b.take && a.take->length() > 0 && b.take->length() > 0)
                {
                    expectWithinAbsoluteError (a.take->channels[0][0], 0.5f, 1e-6f);
                    expectWithinAbsoluteError (b.take->channels[0][0], -0.25f, 1e-6f);
                }
                else
                    expect (false, "each armed track has audio");
            }
            expect (song.undo() && song.items().empty());
            expect (song.redo() && song.items().size() == 2);
            expect (! song.undoLastTake (1));
            expect (song.undoLastTake (2));
            expect (song.items().size() == 1 && song.items()[0].track == 0);
            expect (song.startArmedRecording());
            r.run (2048);
            song.discardNextTake (0);
            finish();
            expect (song.items().size() == 2 && song.items().back().track == 2);
            expect (song.toggleArm (0) && song.toggleArm (2));
            expect (song.startArmedRecording());
            r.run (2048);
            finish();
            expect (song.items().size() == 3 && song.items().back().track == 1, "no arms uses the selection");
            expect (song.toggleArm (0) && song.toggleArm (2) && song.startArmedRecording());
            r.run (2048);
            song.projectLoaded();   // closing the old project must not land its punch on the new lanes
            r.run (1024);
            song.serviceRecording();
            expect (song.items().size() == 3 && song.armedMask() == 0);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a finished take becomes an item at its punch-in on its song track, one undo step; hold undoes it");
        {
            Rig r (48000.0, 5.0, 0, 2);
            r.source = [] (int64_t, int) { return 0.5f; };
            ProjectInfo info;
            SongModel song (*r.engine, info);
            std::vector<juce::String> messages;
            song.onMessage = [&messages] (const juce::String& m) { messages.push_back (m); };
            song.addTrack ("Guitar");
            song.addTrack ("Vox");
            for (int t = 0; t < 2; ++t)
                r.engine->trackParams (t).monitor.store (false);
            r.engine->songTrackParams (1).monitor.store (false);
            r.engine->song().locate (4000);
            expect (r.engine->startSongRecord (1), "punch in");
            r.run (9600);
            r.engine->stopSongRecord();
            for (int i = 0; i < 12; ++i)
                r.block (64);
            song.serviceRecording();
            expectEquals ((int) song.items().size(), 1, "the take landed as an item");
            if (! song.items().empty())
            {
                const auto& item = song.items().front();
                expectEquals (item.track, 1);
                expectEquals (item.start, (int64_t) 4000);
                expect (item.take->length() > 9000 && item.length == item.take->length());
                expectWithinAbsoluteError (item.take->channels[0][100], 0.5f, 1e-6f);
                expect (! item.printed);
            }
            expect (messages.empty(), "a punch-out needs no message");
            expect (! song.undoLastTake (0), "only that track's take");
            expect (song.undoLastTake (1));
            expect (song.items().empty());
            expect (song.redo());
            expectEquals ((int) song.items().size(), 1);

            // a discarded take never lands
            song.discardNextTake (0);
            r.engine->song().locate (0);
            r.engine->songTrackParams (0).monitor.store (false);
            expect (r.engine->startSongRecord (0));
            r.run (2000);
            r.engine->stopSongRecord();
            for (int i = 0; i < 12; ++i)
                r.block (64);
            song.serviceRecording();
            expectEquals ((int) song.items().size(), 1);
        }

        beginTest ("board A-D in Song mode reach the message thread as presses on song tracks (paged by four)");
        {
            Rig r (48000.0, 5.0, 0, 2);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            for (int i = 0; i < 6; ++i)
                song.addTrack();
            expectEquals (r.engine->boardTracks(), 2);   // Loop mode: the LOOPER tracks
            r.engine->setAppMode (AppMode::Song);
            expectEquals (r.engine->boardTracks(), 6);   // Song mode: the SONG tracks
        }
    }
};

static SongTrackModelTest songTrackModelTest;
} // namespace
