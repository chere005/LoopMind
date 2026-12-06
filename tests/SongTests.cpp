// The multitrack song (SONG view): items copied from loops, played by their own transport,
// edited (move, trim, fades, reverse, split), undone, and saved with the project.

#include "AllocGuard.h"
#include "TestRig.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

/** A clip of `length` samples, every sample `value` (or a ramp 0, 1, 2... when value < 0). */
void putClip (Rig& r, int track, int scene, int64_t length, float value)
{
    std::vector<float> data ((size_t) length);
    for (int64_t i = 0; i < length; ++i)
        data[(size_t) i] = value < 0.0f ? (float) i : value;
    const float* ptrs[] { data.data() };
    r.engine->installClip (track, scene, ptrs, 1, length);
    r.block (16);
    r.engine->service();
}

/** Output channel 0 over [from, to) of the song's timeline (the song starts at 0). */
std::vector<float> renderSong (Rig& r, int64_t samples)
{
    std::vector<float> out;
    out.reserve ((size_t) samples);
    while ((int64_t) out.size() < samples)
    {
        const auto n = (int) std::min<int64_t> (256, samples - (int64_t) out.size());
        r.block (n);
        out.insert (out.end(), r.out[0].begin(), r.out[0].begin() + n);
    }
    return out;
}

float average (const std::vector<float>& v, int64_t from, int64_t to)
{
    double sum = 0.0;
    for (auto i = from; i < to; ++i)
        sum += v[(size_t) i];
    return (float) (sum / (double) std::max<int64_t> (1, to - from));
}

class SongTest : public juce::UnitTest
{
public:
    SongTest() : juce::UnitTest ("Song", "Song") {}

    void runTest() override
    {
        beginTest ("an item plays its loop's audio at its place on the timeline, and only there");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            putClip (r, 0, 0, 4000, 0.25f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto id = song.addClip (0, 0, 1, 8000);
            expect (id != 0);
            expectEquals ((int64_t) song.find (id)->length, (int64_t) 4000);
            r.engine->song().locate (0);
            r.engine->song().play();
            const auto out = renderSong (r, 16000);
            expectWithinAbsoluteError (average (out, 1000, 7000), 0.0f, 1e-4f);
            expectWithinAbsoluteError (average (out, 9000, 11500), 0.25f, 0.02f);
            expectWithinAbsoluteError (average (out, 12500, 15000), 0.0f, 1e-4f);
            expect (! r.engine->song().isPlaying(), "the song stops after its last item");
        }

        beginTest ("an item longer than its loop repeats it; fades, gain and mute shape it");
        {
            SongItem item;
            auto take = std::make_shared<SongTake>();
            take->channels.push_back (std::vector<float> (100, 1.0f));
            item.take = take;
            item.length = 1000;
            expectEquals (item.sourceIndex (250), (int64_t) 50);
            item.reverse = true;
            expectEquals (item.sourceIndex (0), (int64_t) 99);
            item.reverse = false;
            item.fadeIn = 100;
            item.fadeOut = 200;
            item.gain = 0.5f;
            expectWithinAbsoluteError (item.envelope (0), 0.0f, 1e-6f);
            expectWithinAbsoluteError (item.envelope (500), 0.5f, 1e-6f);
            expectWithinAbsoluteError (item.envelope (999), 0.0f, 1e-6f);
            expect (item.envelope (50) > 0.1f && item.envelope (50) < 0.4f);
        }

        beginTest ("a scene drops every loop on its own track, as long as the longest");
        {
            Rig r;
            putClip (r, 0, 2, 3000, 0.1f);
            putClip (r, 2, 2, 6000, 0.1f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto ids = song.addScene (2, 48000);
            expectEquals ((int) ids.size(), 2);
            for (const auto id : ids)
            {
                expectEquals ((int64_t) song.find (id)->length, (int64_t) 6000);
                expectEquals ((int64_t) song.find (id)->start, (int64_t) 48000);
                expectEquals (song.find (id)->sourceScene, 2);
            }
            expect (song.undo(), "a scene is one undo step");
            expect (song.items().empty());
            expect (song.redo());
            expectEquals ((int) song.items().size(), 2);
        }

        beginTest ("split keeps the audio where it was; undo puts the item back");
        {
            Rig r;
            putClip (r, 0, 0, 1000, -1.0f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto id = song.addClip (0, 0, 0, 500);
            const auto right = song.split (id, 800);
            expect (right != 0);
            const auto* a = song.find (id);
            const auto* b = song.find (right);
            expectEquals ((int64_t) a->length, (int64_t) 300);
            expectEquals ((int64_t) b->start, (int64_t) 800);
            expectEquals ((int64_t) b->length, (int64_t) 700);
            // the right half's first sample is the take sample the whole item played there
            expectEquals (b->sourceIndex (0), (int64_t) 300);
            expect (song.undo());
            expectEquals ((int) song.items().size(), 1);
            expectEquals ((int64_t) song.find (id)->length, (int64_t) 1000);

            auto moved = *song.find (id);
            song.beginGesture();
            for (int step = 1; step <= 5; ++step)
            {
                moved.start = 500 + step * 100;
                song.update (moved);
            }
            song.endGesture();
            expectEquals ((int64_t) song.find (id)->start, (int64_t) 1000);
            expect (song.undo(), "a drag is one undo step");
            expectEquals ((int64_t) song.find (id)->start, (int64_t) 500);
        }

        beginTest ("a loop overdubbed later leaves the song's copy alone");
        {
            Rig r;
            putClip (r, 0, 0, 1000, 0.25f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto id = song.addClip (0, 0, 0, 0);
            putClip (r, 0, 0, 1000, 0.75f);
            expectWithinAbsoluteError (song.find (id)->take->channels[0][10], 0.25f, 1e-6f);
        }

        beginTest ("the song plays without allocating on the audio thread");
        {
            Rig r;
            putClip (r, 0, 0, 2000, 0.2f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            song.addClip (0, 0, 0, 0, 8000);
            song.addClip (0, 0, 1, 1000);
            r.engine->song().play();
            r.block (256);   // takes the snapshot
            song.addClip (0, 0, 2, 3000);   // published while playing
            const auto before = allocguard::count();
            {
                allocguard::Scope guard;
                for (int i = 0; i < 40; ++i)
                    r.block (256);
            }
            expectEquals (allocguard::count() - before, 0LL);
            r.engine->song().collectGarbage();
        }

        beginTest ("the song is saved with the project and comes back");
        {
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindSongTest-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
            {
                Rig r;
                putClip (r, 0, 0, 1200, -1.0f);
                ProjectInfo info;
                SongModel song (*r.engine, info);
                const auto id = song.addClip (0, 0, 3, 2400, 3600);
                auto item = *song.find (id);
                item.fadeIn = 100;
                item.gain = 0.5f;
                item.reverse = true;
                song.update (item);
                song.duplicate (id, 9000);
                juce::String error;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            {
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expectEquals ((int) info.songItems.size(), 2);
                const auto& item = info.songItems[0];
                expectEquals (item.track, 3);
                expectEquals ((int64_t) item.start, (int64_t) 2400);
                expectEquals ((int64_t) item.length, (int64_t) 3600);
                expectEquals ((int64_t) item.fadeIn, (int64_t) 100);
                expect (item.reverse);
                expectWithinAbsoluteError (item.gain, 0.5f, 1e-6f);
                expect (item.take == info.songItems[1].take, "copies share one take file");
                expectWithinAbsoluteError (item.take->channels[0][700], 700.0f, 1e-3f);
                expect (info.songNextId > std::max (info.songItems[0].id, info.songItems[1].id));
            }
            folder.deleteRecursively();
        }
    }
};

static SongTest songTest;
} // namespace
