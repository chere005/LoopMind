// Loops that start playing while SONG records are written into the song (docs/SONG-TRACKS.md,
// "Loops captured while SONG records"): the engine's span events (sample-exact, no audio-thread
// allocation) and SongModel's stacks, one SONG track per scene, one undo step per take.

#include "AllocGuard.h"
#include "TestRig.h"
#include "model/Project.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

constexpr int64_t kLoopA = 4800, kLoopB = 2400;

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
        .getChildFile ("LoopMindSongCapture-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt64()));
}

/** Scene 1: track 1 (4800) and track 2 (2400). Scene 2: track 1 (4800). Free mode, no quantize. */
struct Fixture
{
    Fixture (SceneSwitch sw, std::vector<int> blockSizes, int songTracks = 1)
        : r (48000.0, 5.0, 0, 2), song (*r.engine, info)
    {
        r.sizes = std::move (blockSizes);
        for (int t = 0; t < 2; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Free);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        r.engine->setSceneSwitch (sw);
        r.engine->trackParams (1).volume.store (0.5f);
        r.engine->trackParams (1).pan.store (-0.5f);
        r.engine->trackParams (1).mute.store (true);   // a muted source track: the member is muted, the loop still counts
        putClip (r, 0, 0, kLoopA, 0.5f);
        putClip (r, 1, 0, kLoopB, 0.3f);
        putClip (r, 0, 1, kLoopA, 0.25f);
        info.sceneNames[1] = "Verse";
        for (int i = 0; i < songTracks; ++i)
            song.addTrack (i == 0 ? "Guitar" : "Extra " + juce::String (i));
        r.engine->songTrackParams (0).monitor.store (false);
        song.onMessage = [this] (const juce::String& m) { messages.push_back (m); };
    }

    int64_t songPos() const { return r.engine->song().position(); }
    void blocks (int n) { for (int i = 0; i < n; ++i) r.block (r.nextSize()); }
    void runUntil (const std::function<bool()>& done, int limit = 400)
    {
        for (int i = 0; i < limit && ! done(); ++i)
            r.block (r.nextSize());
    }
    /** Poll the engine for the finished take (not through the model). */
    bool poll (SongRecording& rec)
    {
        for (int i = 0; i < 40; ++i)
        {
            r.engine->serviceSongRecorder();
            if (r.engine->pollSongRecording (rec))
                return true;
            r.block (64);
        }
        return false;
    }

    Rig r;
    ProjectInfo info;
    SongModel song;
    std::vector<juce::String> messages;
    // what the scenario saw (song samples)
    int64_t punchIn = 0, launch1 = 0, switchPost = 0, stopTrack2 = 0;

    /** punch in, launch scene 1, later scene 2, stop track 2's loop, punch out. */
    void scenario (bool launchFirst)
    {
        r.engine->song().locate (1000);
        r.block (64);
        if (launchFirst)
        {
            r.post (Command::Type::LaunchScene, 0, 0);
            blocks (3);
        }
        expect (r.engine->startSongRecord (0));
        blocks (10);
        if (! launchFirst)
        {
            launch1 = songPos();
            r.post (Command::Type::LaunchScene, 0, 0);
            blocks (1);
        }
        blocks (110);
        switchPost = songPos();
        r.post (Command::Type::LaunchScene, 0, 1);
        runUntil ([this] { return r.state (0, 1) == ClipState::Playing && r.state (0, 0) == ClipState::Stopped; });
        blocks (20);
        stopTrack2 = songPos();
        r.post (Command::Type::StopTrack, 1);
        blocks (30);
        r.engine->stopSongRecord();
    }
    void expect (bool b) { ok = ok && b; }
    bool ok = true;
};

const SongLoopSpan* spanOf (const SongRecording& rec, int track, int scene)
{
    for (const auto& s : rec.loops)
        if (s.track == track && s.scene == scene)
            return &s;
    return nullptr;
}

class SongCaptureEngineTest : public juce::UnitTest
{
public:
    SongCaptureEngineTest() : juce::UnitTest ("SongCaptureEngine", "SongCaptureEngine") {}

    void runTest() override
    {
        for (const auto sw : { SceneSwitch::LoopEnd, SceneSwitch::Immediate })
            for (const auto& sizes : { std::vector<int> { 64 }, std::vector<int> { 100, 37, 211 } })
            {
                beginTest (juce::String ("launch, scene switch and stop during a take: sample-exact spans (") + (sw == SceneSwitch::LoopEnd ? "loop end" : "immediate")
                           + ", blocks " + juce::String ((int) sizes.size()) + ")");
                Fixture f (sw, sizes);
                f.scenario (false);
                expect (f.ok);
                SongRecording rec;
                expect (f.poll (rec), "the take is delivered");
                expect (rec.end == SongRecordEnd::Punched);
                expect (! rec.loopsDropped);
                expectEquals ((int) rec.loops.size(), 3);
                const auto* a = spanOf (rec, 0, 0);
                const auto* b = spanOf (rec, 1, 0);
                const auto* c = spanOf (rec, 0, 1);
                expect (a != nullptr && b != nullptr && c != nullptr);
                if (a == nullptr || b == nullptr || c == nullptr)
                    continue;
                // scene 1 started on the launch (sample exact), both its loops from phase 0
                expectEquals (a->start, f.launch1);
                expectEquals (b->start, f.launch1);
                expectEquals (a->readPos, (int64_t) 0);
                expectEquals (b->readPos, (int64_t) 0);
                // scene 2 takes track 1 over exactly where scene 1's loop stopped
                expectEquals (a->end, c->start);
                expectEquals (c->readPos, (int64_t) 0);
                if (sw == SceneSwitch::Immediate)
                    expectEquals (c->start, f.switchPost);
                else
                {
                    expect (c->start > f.switchPost, "waited for the loop end");
                    expectEquals ((c->start - a->start) % kLoopA, (int64_t) 0);   // a whole number of loop passes
                }
                // track 2's loop stopped on its stop
                expectEquals (b->end, f.stopTrack2);
                // scene 2's loop was still playing at the punch-out: closed there
                expectEquals (c->end, rec.endSample);
                expectEquals (rec.endSample, rec.start + rec.take->length());
                expectEquals (f.r.callbackAllocations, 0LL);
            }

        beginTest ("a loop playing at the punch-in starts at the punch-in, with its read position");
        {
            Fixture f (SceneSwitch::LoopEnd, { 64 });
            f.r.engine->song().locate (1000);
            f.r.block (64);
            f.r.post (Command::Type::LaunchScene, 0, 0);
            f.blocks (7);
            expect (f.r.engine->startSongRecord (0));
            f.blocks (20);
            f.r.engine->stopSongRecord();
            SongRecording rec;
            expect (f.poll (rec));
            expectEquals ((int) rec.loops.size(), 2);
            for (const auto& s : rec.loops)
            {
                expectEquals (s.start, rec.start);
                expectEquals (s.end, rec.endSample);
            }
            const auto* a = spanOf (rec, 0, 0);
            const auto* b = spanOf (rec, 1, 0);
            if (a != nullptr && b != nullptr)
            {
                expect (a->readPos > 0 && a->readPos < kLoopA);
                expect (b->readPos > 0 && b->readPos < kLoopB);
                // the loop's own phase: the engine's anchor says where it was at the punch-in
                const auto loopPos = f.r.anchor (0, 0);
                const auto d = f.songPos() - f.r.pos();   // song sample minus looper position (constant)
                expectEquals (a->readPos, (rec.start - d - loopPos) % kLoopA);
            }
            expectEquals (f.r.callbackAllocations, 0LL);
        }

        beginTest ("loops that stop and a scene that never played produce nothing; stop all ends the spans");
        {
            Fixture f (SceneSwitch::LoopEnd, { 64 });
            f.r.engine->song().locate (0);
            f.r.block (64);
            expect (f.r.engine->startSongRecord (0));
            f.blocks (10);
            f.r.post (Command::Type::Launch, 1, 0);
            f.blocks (20);
            f.r.post (Command::Type::StopAll);
            f.blocks (40);
            f.r.engine->stopSongRecord();
            SongRecording rec;
            expect (f.poll (rec));
            expectEquals ((int) rec.loops.size(), 1);
            if (const auto* s = spanOf (rec, 1, 0))
                expect (s->end > s->start && s->end < rec.endSample);
        }
    }
};

class SongCaptureModelTest : public juce::UnitTest
{
public:
    SongCaptureModelTest() : juce::UnitTest ("SongCaptureModel", "SongCaptureModel") {}

    void runTest() override
    {
        for (const auto sw : { SceneSwitch::LoopEnd, SceneSwitch::Immediate })
        {
            beginTest (juce::String ("a take captures one SONG track per scene with a stack of its loops (")
                       + (sw == SceneSwitch::LoopEnd ? "loop end" : "immediate") + ")");
            Fixture f (sw, { 64 });
            f.scenario (false);
            for (int i = 0; i < 30 && f.song.items().empty(); ++i)
            {
                f.r.block (64);
                f.song.serviceRecording();
            }
            expectEquals (f.song.numTracks(), 3, "the recording track and one per scene");
            expectEquals (f.info.songTracks[1].name, juce::String ("Scene 1"));
            expectEquals (f.info.songTracks[2].name, juce::String ("Verse"));
            expectEquals (f.info.songTracks[0].captureScene, -1);
            expectEquals (f.info.songTracks[1].captureScene, 0);
            expectEquals (f.info.songTracks[2].captureScene, 1);
            expectEquals (f.song.selectedTrack(), 0, "the selected record track stays");
            expectEquals ((int) f.song.items().size(), 4, "the audio take and three loop spans");
            expect (! f.messages.empty() && f.messages.back() == "Captured 2 scenes into Multitrack");

            const SongItem* m00 = nullptr; const SongItem* m10 = nullptr; const SongItem* m01 = nullptr;
            for (const auto& item : f.song.items())
            {
                if (item.sourceTrack == 0 && item.sourceScene == 0) m00 = &item;
                if (item.sourceTrack == 1 && item.sourceScene == 0) m10 = &item;
                if (item.sourceTrack == 0 && item.sourceScene == 1) m01 = &item;
            }
            expect (m00 != nullptr && m10 != nullptr && m01 != nullptr);
            if (m00 == nullptr || m10 == nullptr || m01 == nullptr)
                continue;
            expectEquals (m00->track, 1);
            expectEquals (m10->track, 1);
            expectEquals (m01->track, 2);
            expect (m00->stack != 0 && m00->stack == m10->stack && m01->stack != m00->stack);
            expectEquals (m00->start, f.launch1);
            expectEquals (m10->start, f.launch1);
            expectEquals (m00->end(), m01->start);
            expectEquals (m10->end(), f.stopTrack2);
            expectEquals (m00->offset, (int64_t) 0);
            expect (m00->printed && m10->printed && m01->printed);
            expect (m00->take != nullptr && m00->take->length() == kLoopA);
            expect (m10->take != nullptr && m10->take->length() == kLoopB);
            expectWithinAbsoluteError (m10->gain, 0.5f, 1e-5f);   // the source track's volume
            expectWithinAbsoluteError (m10->pan, -0.5f, 1e-5f);
            expect (m10->muted && ! m00->muted);
            expectWithinAbsoluteError (m00->gain, 1.0f, 1e-5f);

            // one undo takes the audio and every stack (and the tracks made for them) away
            expect (f.song.undo());
            expect (f.song.items().empty());
            expectEquals (f.song.numTracks(), 1);
            expect (f.song.redo());
            expectEquals ((int) f.song.items().size(), 4);
            expectEquals (f.song.numTracks(), 3);
            expectEquals (f.info.songTracks[2].captureScene, 1);
            expectEquals (f.r.callbackAllocations, 0LL);
        }

        beginTest ("a second take reuses each scene's track; a loop already playing starts at the punch-in with its offset");
        {
            Fixture f (SceneSwitch::Immediate, { 64 });
            f.scenario (false);
            for (int i = 0; i < 30 && f.song.items().empty(); ++i)
            {
                f.r.block (64);
                f.song.serviceRecording();
            }
            const auto firstCount = (int) f.song.items().size();
            f.messages.clear();
            // scene 2's track-1 loop is still playing: take two starts with it
            f.r.engine->song().locate (200000);
            f.r.block (64);
            expect (f.r.engine->startSongRecord (0));
            f.blocks (40);
            const auto punchIn = f.r.engine->songRecordStatus().start;
            f.r.engine->stopSongRecord();
            for (int i = 0; i < 30 && (int) f.song.items().size() == firstCount; ++i)
            {
                f.r.block (64);
                f.song.serviceRecording();
            }
            expectEquals (f.song.numTracks(), 3, "no new tracks");
            expectEquals ((int) f.song.items().size(), firstCount + 2, "the audio take and scene 2's loop");
            const auto& item = f.song.items().back();
            expectEquals (item.track, 2);
            expectEquals (item.start, punchIn);
            expectEquals (item.sourceScene, 1);
            expect (item.offset > 0 && item.offset < kLoopA);
            const auto d = f.songPos() - f.r.pos();
            expectEquals (item.offset, (punchIn - d - f.r.anchor (0, 1)) % kLoopA);
            expect (f.song.undo());
            expectEquals ((int) f.song.items().size(), firstCount, "one undo for the whole take");
            expectEquals (f.r.callbackAllocations, 0LL);
        }

        beginTest ("the scene link of SONG tracks is saved and loaded");
        {
            Fixture f (SceneSwitch::Immediate, { 64 });
            f.scenario (false);
            for (int i = 0; i < 30 && f.song.items().empty(); ++i)
            {
                f.r.block (64);
                f.song.serviceRecording();
            }
            const auto folder = tempFolder();
            juce::String error;
            expect (ProjectIO::save (*f.r.engine, f.info, folder, error), error);
            Rig r2;
            ProjectInfo loaded;
            expect (ProjectIO::load (*r2.engine, loaded, folder, error), error);
            expectEquals ((int) loaded.songTracks.size(), 3);
            if (loaded.songTracks.size() == 3)
            {
                expectEquals (loaded.songTracks[0].captureScene, -1);
                expectEquals (loaded.songTracks[1].captureScene, 0);
                expectEquals (loaded.songTracks[2].captureScene, 1);
            }
            int stacked = 0;
            for (const auto& item : loaded.songItems)
                stacked += item.stack != 0 ? 1 : 0;
            expectEquals (stacked, 3);
            folder.deleteRecursively();
        }

        beginTest ("with every SONG track in use a scene is skipped with a message");
        {
            Fixture f (SceneSwitch::Immediate, { 64 }, kMaxSongTracks);
            f.scenario (false);
            for (int i = 0; i < 30 && f.song.items().empty(); ++i)
            {
                f.r.block (64);
                f.song.serviceRecording();
            }
            expectEquals (f.song.numTracks(), kMaxSongTracks);
            expectEquals ((int) f.song.items().size(), 1, "just the audio take");
            bool said = false;
            for (const auto& m : f.messages)
                said = said || m.contains ("No free Multitrack lane to capture the scene");
            expect (said);
        }
    }
};

static SongCaptureEngineTest songCaptureEngineTest;
static SongCaptureModelTest songCaptureModelTest;
} // namespace
