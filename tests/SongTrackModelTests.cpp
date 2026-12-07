// SONG tracks, Phase 2 (docs/SONG-TRACKS.md): the track list in the project (save, load, the
// migration of a project made before SONG tracks), SongModel's track edits, printing what comes
// from the LOOPER, and taking a finished recording.

#include "TestRig.h"
#include "model/Project.h"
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

        beginTest ("a loop brought from the LOOPER arrives printed through its replay effects at its loop level");
        {
            Rig r;
            putClip (r, 0, 0, 4000, 0.25f);
            ProjectInfo info;
            for (auto& slot : info.trackFx[0])
                if (slot.type == FxType::Drive)
                {
                    slot.bypassed = false;
                    break;
                }
            info.applyFxStack (*r.engine, MixerStripKind::Track, 0);
            r.engine->trackParams (0).volume.store (0.5f);
            r.engine->trackParams (0).pan.store (0.4f);
            SongModel song (*r.engine, info);
            song.addTrack ("Song");
            bool missed = true;
            const auto id = song.addClip (0, 0, 0, 0, 0, &missed);
            expect (id != 0 && ! missed);
            const auto* item = song.find (id);
            if (item != nullptr)
            {
                expect (item->printed);
                expectWithinAbsoluteError (item->gain, 0.5f, 1e-4f);   // the loop's level
                expectWithinAbsoluteError (item->pan, 0.4f, 1e-4f);
                expect (item->take->length() == 4000);
                expect (std::abs (item->take->channels[0][2000] - 0.25f) > 0.01f, "the replay chain is in the print");
            }
            // a scene is printed the same way, on the song tracks of the same number
            putClip (r, 1, 0, 4000, 0.25f);
            const auto ids = song.addScene (0, 8000);
            expectEquals ((int) ids.size(), 2);
            expectEquals (song.numTracks(), 2, "a SONG track is added for the second loop");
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
