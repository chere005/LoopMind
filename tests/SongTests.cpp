// The multitrack song (SONG view): items copied from loops, played by their own transport,
// edited (move, trim, fades, reverse, split), undone, and saved with the project.

#include "AllocGuard.h"
#include "TestRig.h"
#include "model/SongLayout.h"
#include "model/FxPresets.h"
#include "model/SongModel.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <thread>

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
        beginTest ("loop playback splits at the exact sample and wraps to the start");
        {
            SongPlayer player;
            player.setLoop (100, 137, true);
            player.startOffline();
            expectEquals (player.limitToLoop (256), 137);
            player.advance (137);
            expectEquals (player.audioPosition(), (int64_t) 100);
            expectEquals (player.limitToLoop (256), 37);
            player.advance (37);
            expectEquals (player.audioPosition(), (int64_t) 100);
            player.setLoop (100, 100, true);
            expect (! player.looping());
            expectEquals (player.limitToLoop (256), 256);
        }

        beginTest ("engine wraps a loop across irregular audio blocks");
        {
            Rig r;
            auto& player = r.engine->song();
            player.setLoop (100, 137, true);
            player.locate (100);
            player.play();
            r.block (17);
            expectEquals (player.position(), (int64_t) 117);
            r.block (51);
            expectEquals (player.position(), (int64_t) 131);
            r.block (6);
            expectEquals (player.position(), (int64_t) 100);

            // a region shorter than one block wraps sample-exactly, chunk by chunk
            player.setLoop (100, 103, true);
            player.locate (100);
            r.block (64);
            expectEquals (player.position(), (int64_t) (100 + 64 % 3));
            // a playhead started past the region plays on (it only wraps when it reaches the end)
            player.setLoop (100, 137, true);
            player.locate (200);
            r.block (64);
            expectEquals (player.position(), (int64_t) 264);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a stop whose fade reaches the loop end stays in the loop");
        {
            Rig r;
            auto& player = r.engine->song();
            player.setLoop (0, 48000, true);
            player.locate (47000);
            player.play();
            r.block (744);   // 256 short of the end: the fade finishes exactly on it
            player.stop();
            r.block (512);
            expect (player.position() < 48000, "the playhead wrapped with the fade");
            player.play();
            r.block (64);
            expect (player.position() < 48000);
        }

        beginTest ("loop wraps bridge the playback discontinuity without changing the timeline");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.engine->setNumSongTracks (1);
            r.engine->songTrackParams (0).monitor.store (false);
            auto take = std::make_shared<SongTake>();
            take->channels.emplace_back (8192, 0.25f);
            std::fill (take->channels[0].begin() + 4096, take->channels[0].end(), -0.25f);
            SongItem item;
            item.id = 1;
            item.length = 8192;
            item.take = take;
            auto& player = r.engine->song();
            player.publish (SongSnapshot::build ({ item }));
            player.setLoop (1024, 7168, true);
            player.locate (1024);
            player.play();
            const auto out = renderSong (r, 2 * 6144 + 1024);
            for (const int wrap : { 6144, 12288 })
            {
                expect (std::abs (out[(size_t) wrap] - out[(size_t) wrap - 1]) < 0.02f,
                        "a loop wrap must not jump straight between opposite sample values");
                expectWithinAbsoluteError (out[(size_t) wrap + 600], 0.25f, 0.02f);
            }
            expectEquals (player.position(), (int64_t) 2048);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the loop region publishes as one consistent triple while the UI rewrites it");
        {
            SongPlayer player;
            std::atomic<bool> done { false };
            std::thread writer ([&]
            {
                for (int i = 0; i < 200000; ++i)
                    i % 2 == 0 ? player.setLoop (100, 200, true) : player.setLoop (1000, 5000, false);
                done.store (true);
            });
            int torn = 0, reads = 0;
            while (! done.load())
            {
                SongPlayer::LoopRange lp;
                if (! player.tryReadLoop (lp))
                    continue;
                ++reads;
                const bool a = lp.first == 100 && lp.last == 200 && lp.enabled;
                const bool b = lp.first == 1000 && lp.last == 5000 && ! lp.enabled;
                const bool initial = lp.first == 0 && lp.last == 0 && ! lp.enabled;
                if (! (a || b || initial))
                    ++torn;
            }
            writer.join();
            expectEquals (torn, 0);
            expect (reads > 0);
        }

        beginTest ("recording over the loop region keeps every pass as its own latency-aligned take");
        {
            Rig r;   // 48 kHz; the source is the clock ramp (sample at clock c has value c + 1)
            r.post (Command::Type::SetDeviceLatency, 0, 0, 37, 0.0, 53);   // 90 samples in all
            r.block (64);
            r.engine->setNumSongTracks (1);
            r.engine->song().publish (SongSnapshot::build ({}));
            r.engine->songTrackParams (0).monitor.store (false);
            constexpr int64_t a = 20000, b = 32000, punchIn = 25000;   // a 0.25 s region
            r.engine->song().setLoop (a, b, true);
            r.engine->song().locate (punchIn);
            expect (r.engine->startSongRecord (0));
            r.block (64);
            const auto c0 = r.clock - 64;   // the clock at the punch-in: timeline k is clock c0 + k
            expect (r.engine->songRecordStatus().active);
            expectEquals (r.engine->songRecordStatus().loopLast, b);
            r.sizes = { 17, 333, 5, 64, 1000, 128 };   // irregular blocks: the loop end falls inside them
            r.run ((b - punchIn) + 2 * (b - a) + 6000 - 64);
            expect (r.engine->song().position() >= a && r.engine->song().position() < b);
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 20 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (64);
            expect (rec.end == SongRecordEnd::Punched);
            expectEquals ((int) rec.passes.size(), 4);
            if (rec.passes.size() == 4)
            {
                const int64_t offsets[] { 0, b - punchIn, b - punchIn + (b - a), b - punchIn + 2 * (b - a) };
                expectEquals (rec.passes[0].start, punchIn);
                expectEquals (rec.passes[0].take->length(), b - punchIn);
                for (int p = 1; p < 4; ++p)
                    expectEquals (rec.passes[(size_t) p].start, a);
                expectEquals (rec.passes[1].take->length(), b - a);
                expectEquals (rec.passes[2].take->length(), b - a);
                expect (rec.passes[3].take->length() > 5000 && rec.passes[3].take->length() < b - a);
                expectEquals (rec.newestPass, 2);   // the newest whole pass
                expect (rec.take == rec.passes[2].take);
                expectEquals (rec.start, a);
                int wrong = 0;
                // pass p sample j = the input that arrived at timeline offsets[p] + j + 90: the
                // latency tail of a pass comes from after the wrap and still lands in that pass
                for (int p = 0; p < 4; ++p)
                {
                    const auto& take = *rec.passes[(size_t) p].take;
                    for (int64_t j = 0; j < take.length(); ++j)
                        if (take.channels[0][(size_t) j] != (float) (c0 + offsets[p] + j + 90 + 1))
                            ++wrong;
                }
                expectEquals (wrong, 0);
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a short final loop pass preserves its recorded samples");
        {
            Rig r;
            r.engine->setNumSongTracks (1);
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().setLoop (0, 12000, true);
            expect (r.engine->startSongRecord (0));
            r.run (12128);
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 20 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (64);
            expectEquals ((int) rec.passes.size(), 2);
            if (rec.passes.size() == 2)
            {
                expect (rec.passes[1].take->length() > 0 && rec.passes[1].take->length() < 2400);
                expectEquals (rec.newestPass, 0);
            }
        }

        beginTest ("a punch-in just before the loop end does not beat a longer pass");
        {
            Rig r;
            r.engine->setNumSongTracks (1);
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().setLoop (0, 24000, true);
            r.engine->song().locate (21000);
            expect (r.engine->startSongRecord (0));
            r.run (3000 + 20000);   // the tail of one pass, most of the next
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 20 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (64);
            expectEquals ((int) rec.passes.size(), 2);
            expectEquals (rec.newestPass, 1);
        }

        beginTest ("recording with the loop off, or punched in past the region, is one ordinary take");
        {
            for (const bool enabled : { false, true })
            {
                Rig r;
                r.engine->setNumSongTracks (1);
                r.engine->song().publish (SongSnapshot::build ({}));
                r.engine->songTrackParams (0).monitor.store (false);
                r.engine->song().setLoop (20000, 32000, enabled);
                r.engine->song().locate (enabled ? 40000 : 25000);   // on: start past the region
                expect (r.engine->startSongRecord (0));
                r.block (64);
                const auto c0 = r.clock - 64;
                r.sizes = { 17, 333, 5, 64, 1000, 128 };
                r.run (30000);
                r.engine->stopSongRecord();
                SongRecording rec;
                for (int i = 0; i < 20 && ! r.engine->pollSongRecording (rec); ++i)
                    r.block (64);
                expect (rec.end == SongRecordEnd::Punched && rec.take != nullptr && rec.passes.empty());
                if (rec.take != nullptr)
                {
                    expectEquals (rec.start, (int64_t) (enabled ? 40000 : 25000));
                    expect (rec.take->length() >= 30000 && rec.take->length() < 30000 + 1100);
                    int wrong = 0;
                    for (int64_t j = 0; j < rec.take->length(); ++j)
                        if (rec.take->channels[0][(size_t) j] != (float) (c0 + j + 1))
                            ++wrong;
                    expectEquals (wrong, 0);
                }
                expectEquals (r.callbackAllocations, 0LL);
            }
        }

        beginTest ("a loop edit while recording ends the take at the change; a too-short region is refused");
        {
            Rig r;
            r.engine->setNumSongTracks (1);
            r.engine->song().publish (SongSnapshot::build ({}));
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().setLoop (20000, 20000 + r.engine->songLoopRecordMinimum() - 1, true);
            expect (r.engine->songLoopTooShortToRecord());
            expect (! r.engine->startSongRecord (0), "a region under a quarter second is refused");
            r.engine->song().setLoop (20000, 32000, true);
            r.engine->song().locate (20000);
            expect (r.engine->startSongRecord (0));
            r.run (20000);   // into the second pass
            r.engine->song().setLoop (20000, 40000, true);   // the UI blocks this; the engine stays safe
            r.run (2048);
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec));
            expect (rec.end == SongRecordEnd::Located);
            expectEquals ((int) rec.passes.size(), 2);
            if (rec.passes.size() == 2)
            {
                expectEquals (rec.passes[0].take->length(), (int64_t) 12000);
                expect (rec.passes[1].take->length() > 7000);
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the passes land in one stack on the track: the newest whole pass sounds, the rest are kept muted");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.addTrack(), 0);
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().setLoop (0, 12000, true);
            r.engine->song().locate (0);
            expect (r.engine->startSongRecord (0));
            r.run (12000 * 3 + 4000);
            r.engine->stopSongRecord();
            for (int i = 0; i < 20 && song.items().empty(); ++i)
            {
                r.block (64);
                song.serviceRecording();
            }
            const auto items = song.items();
            expectEquals ((int) items.size(), 4);
            int sounding = 0, stack = items.empty() ? 0 : items.front().stack;
            for (const auto& item : items)
            {
                expect (item.stack != 0 && item.stack == stack && item.track == 0 && item.start == 0);
                sounding += item.muted ? 0 : 1;
            }
            expectEquals (sounding, 1);
            if (items.size() == 4)
            {
                expect (! items[2].muted && items[2].length == 12000 && items[2].name == "Take 3");
                expect (items[3].muted && items[3].length < 12000);
            }
            expect (song.undo(), "one punch is one undo step");
            expect (song.items().empty());
        }

        beginTest ("Mute on a take stack never stacks the takes; Unmute brings back the one that sounded");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.addTrack(), 0);
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().setLoop (0, 12000, true);
            r.engine->song().locate (0);
            expect (r.engine->startSongRecord (0));
            r.run (12000 * 3 + 4000);
            r.engine->stopSongRecord();
            for (int i = 0; i < 20 && song.items().empty(); ++i)
            {
                r.block (64);
                song.serviceRecording();
            }
            expectEquals ((int) song.items().size(), 4);
            if (song.items().size() == 4)
            {
                const auto ids = song.stackMembers (song.items()[0].stack);
                const auto sounding = [&]
                {
                    std::vector<int> out;
                    for (const auto id : ids)
                        if (! song.find (id)->muted)
                            out.push_back (id);
                    return out;
                };
                expect (song.isTakeStack (ids));
                expect (! song.selectionMuted (ids), "the first take is muted, the stack is not");
                const auto before = sounding();
                song.toggleMuted (ids);
                expect (sounding().empty() && song.selectionMuted (ids));
                song.toggleMuted (ids);
                expect (sounding() == before);

                // a take picked by hand comes back after Mute
                auto first = *song.find (ids[0]);
                auto third = *song.find (before[0]);
                first.muted = false;
                third.muted = true;
                song.update (first);
                song.update (third);
                song.toggleMuted (ids);
                song.toggleMuted (ids);
                expect (sounding() == std::vector<int> { ids[0] });
            }
        }

        beginTest ("Play goes back to the top only with no loop ahead of the playhead");
        {
            const SongPlayer::LoopRange loop { 2000, 3000, true };
            expect (SongPlayer::playsFromTop (1000, 1000, true, {}));
            expect (! SongPlayer::playsFromTop (2500, 1000, true, loop));
            expect (! SongPlayer::playsFromTop (1500, 1000, true, loop));
            expect (SongPlayer::playsFromTop (3000, 1000, true, loop));
            expect (! SongPlayer::playsFromTop (1000, 1000, false, {}));
        }

        beginTest ("Stop and go to the beginning: the selected item, else the loop region, else the song");
        {
            using P = SongPlayer;
            const P::LoopRange region { 2000, 3000, true }, off { 2000, 3000, false }, none;
            expectEquals (P::returnTarget (9000, true, 5000, none), (int64_t) 5000);
            expectEquals (P::returnTarget (9000, true, -1, region), (int64_t) 2000);
            expectEquals (P::returnTarget (9000, true, 5000, region), (int64_t) 5000, "the item wins");
            expectEquals (P::returnTarget (9000, true, -1, off), (int64_t) 0);
            expectEquals (P::returnTarget (9000, true, -1, none), (int64_t) 0);
            expectEquals (P::returnTarget (5000, true, 5000, region), (int64_t) 0, "again: the beginning of the song");
            expectEquals (P::returnTarget (2000, true, -1, region), (int64_t) 0);
            expectEquals (P::returnTarget (2000, true, 5000, region), (int64_t) 5000, "resting on the other one is not resting on it");
            expectEquals (P::returnTarget (5000, false, 5000, none), (int64_t) 5000, "playing across it is not resting there");
            expectEquals (P::returnTarget (0, true, 0, region), (int64_t) 0);
            expectEquals (P::returnTarget (0, true, -1, none), (int64_t) 0);
        }

        beginTest ("a return stops, then rests exactly at its target; a take in progress keeps its last samples first");
        {
            Rig r;
            r.engine->setNumSongTracks (1);
            r.engine->song().publish (SongSnapshot::build ({}));
            r.engine->song().setStopAtEnd (false);
            r.engine->songTrackParams (0).monitor.store (false);
            auto& sp = r.engine->song();
            r.post (Command::Type::SetDeviceLatency, 0, 0, 300, 0.0, 100);
            sp.locate (4000);
            sp.play();
            r.run (5000);
            sp.stop();
            sp.returnTo (2000);
            expect (sp.returning());
            r.run (2048);
            expect (! sp.returning() && ! sp.isPlaying());
            expectEquals (sp.position(), (int64_t) 2000);
            sp.returnTo (0);
            r.run (512);
            expectEquals (sp.position(), (int64_t) 0);
            sp.returnTo (700);
            sp.locate (900);
            r.run (512);
            expectEquals (sp.position(), (int64_t) 900, "a later locate wins");

            sp.locate (8000);
            expect (r.engine->startSongRecord (0));
            r.run (9600);
            r.engine->stopSongRecord();
            sp.returnTo (8000);
            r.run (4096);
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec));
            expect (rec.end == SongRecordEnd::Punched && rec.take != nullptr);
            if (rec.take != nullptr)
            {
                expectEquals (rec.start, (int64_t) 8000);
                expect (rec.take->length() >= 9600 && rec.take->length() < 9600 + 1100);
            }
            expect (! sp.isPlaying() && sp.position() == 8000);
            expectEquals (r.callbackAllocations, 0LL);
        }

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
                const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
                expect (! juce::JSON::parse (file).hasProperty ("equalStems"), "Stems off leaves the file as it was");
                info.folder = folder;
                info.equalStems = true;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
                expect ((bool) juce::JSON::parse (file).getProperty ("equalStems", false));
            }
            {
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expect (info.equalStems);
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

        beginTest ("a take that cannot be read at open stays in the project: saved as it was, its file never deleted");
        {
            const auto base = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getChildFile ("LoopMindUnreadTakeTest-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
            const auto folder = base.getChildFile ("proj");
            int keptA = 0, keptB = 0;
            juce::String relA;
            juce::File fileA;
            const auto aside = base.getChildFile ("aside.wav");
            // a fresh project: take A (two items, on song track 3) and take B (one item)
            const auto makeProject = [&]
            {
                base.deleteRecursively();
                {
                    Rig r;
                    putClip (r, 0, 0, 1200, -1.0f);   // take A: the ramp 0, 1, 2...
                    putClip (r, 1, 0, 900, 0.25f);    // take B
                    ProjectInfo info;
                    SongModel song (*r.engine, info);
                    keptA = song.addClip (0, 0, 2, 2400, 3600);
                    auto item = *song.find (keptA);
                    item.fadeIn = 100;
                    item.offset = 37;
                    item.gain = 0.5f;
                    item.reverse = true;
                    song.update (item);
                    keptB = song.duplicate (keptA, 9000);
                    song.addClip (1, 0, 0, 0, 900);
                    juce::String error;
                    expect (ProjectIO::save (*r.engine, info, folder, error), error);
                }
                const auto root = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
                const auto song = root.getProperty ("song", {});
                int takeA = -1;
                for (const auto& o : *song.getProperty ("items", {}).getArray())
                    if ((int) o.getProperty ("id", 0) == keptA)
                        takeA = (int) o.getProperty ("take", 0);
                for (const auto& t : *song.getProperty ("takes", {}).getArray())
                    if ((int) t.getProperty ("id", 0) == takeA)
                        relA = t.getProperty ("file", "").toString();
                fileA = ProjectIO::projectAudioFile (folder, relA);
                expect (fileA.existsAsFile(), relA);
            };

            // open with take A unreadable, save in place (and Save As), put the file back, open
            // again: every item of take A is there, its audio sample for sample
            const auto openSaveReopen = [&] (const juce::String& what, bool garbageInPlace)
            {
                makeProject();
                expect (fileA.moveFileTo (aside));
                if (garbageInPlace)
                    expect (fileA.replaceWithText ("garbage"));   // 7 bytes, not audio
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    ProjectIO::load (*r.engine, info, folder, error);
                    expect (error.contains ("Multitrack audio"), what + ": the take is reported at open: " + error);
                    // its items are not drawn: the report says where they are (2400 and 9000 at 48 kHz)
                    expect (error.contains ("not shown") && error.contains ("SONG track 3 at 0:00.0, 0:00.1"),
                            what + ": the report names the SONG track and the positions: " + error);
                    expectEquals ((int) info.songItems.size(), 1, what + ": take B's item loads");
                    expectEquals (info.unloadedSongTakes.size(), 1, what);
                    expect (info.songNextId > std::max (keptA, keptB), what + ": a new item never takes a kept item's id");
                    r.block (16);
                    r.block (16);   // (a save waits for the engine to take the load in: two blocks)
                    r.engine->service();
                    info.folder = folder;
                    error.clear();
                    expect (ProjectIO::save (*r.engine, info, folder, error), error);
                    if (garbageInPlace)
                        expect (fileA.existsAsFile() && fileA.getSize() == 7, what + ": the save never deleted or rewrote the unreadable file");
                    // Save As: the kept file goes with the project
                    const auto other = base.getChildFile ("copy");
                    error.clear();
                    expect (ProjectIO::save (*r.engine, info, other, error), error);
                    if (garbageInPlace)
                        expect (ProjectIO::projectAudioFile (other, relA).existsAsFile(), what + ": Save As copies the kept file");
                    other.deleteRecursively();
                }
                fileA.deleteFile();
                expect (aside.moveFileTo (fileA), "the file is put back");
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    expect (ProjectIO::load (*r.engine, info, folder, error), error);
                    expectEquals (info.unloadedSongTakes.size(), 0, what);
                    expectEquals ((int) info.songItems.size(), 3, what + ": the take's items are back");
                    const SongItem* a = nullptr;
                    const SongItem* b = nullptr;
                    for (const auto& i : info.songItems)
                    {
                        if (i.id == keptA)
                            a = &i;
                        else if (i.id == keptB)
                            b = &i;
                    }
                    expect (a != nullptr && b != nullptr, what + ": the items keep their ids");
                    if (a == nullptr || b == nullptr)
                        return;
                    expectEquals (a->track, 2);
                    expectEquals ((int64_t) a->start, (int64_t) 2400);
                    expectEquals ((int64_t) a->length, (int64_t) 3600);
                    expectEquals ((int64_t) a->offset, (int64_t) 37);
                    expectEquals ((int64_t) a->fadeIn, (int64_t) 100);
                    expect (a->reverse);
                    expectWithinAbsoluteError (a->gain, 0.5f, 1e-6f);
                    expectEquals ((int64_t) b->start, (int64_t) 9000);
                    expect (a->take == b->take, what + ": the copies still share one take");
                    expectEquals ((int64_t) a->take->length(), (int64_t) 1200);
                    bool same = true;
                    for (int64_t i = 0; i < a->take->length(); ++i)
                        same = same && a->take->channels[0][(size_t) i] == (float) i;
                    expect (same, what + ": the take is there sample for sample");
                }
            };
            openSaveReopen ("moved away", false);
            openSaveReopen ("unreadable in place", true);

            // the kept take's items, read from ProjectInfo: {track, start} per item
            const auto keptItems = [] (const ProjectInfo& info)
            {
                std::vector<std::pair<int, int64_t>> out;
                for (const auto& kept : info.unloadedSongTakes)
                    if (const auto* list = kept.getProperty ("items", {}).getArray())
                        for (const auto& o : *list)
                            out.emplace_back ((int) o.getProperty ("track", -1), (int64_t) (juce::int64) o.getProperty ("start", 0));
                return out;
            };
            // open with take A's file in place but unreadable (garbage), or missing
            const auto openWithoutA = [&] (Rig& r, ProjectInfo& info, bool garbageInPlace)
            {
                makeProject();
                expect (fileA.moveFileTo (aside));
                if (garbageInPlace)
                    expect (fileA.replaceWithText ("garbage"));
                juce::String error;
                ProjectIO::load (*r.engine, info, folder, error);
                expectEquals (info.unloadedSongTakes.size(), 1);
                info.folder = folder;
                r.block (16);
                r.block (16);
                r.engine->service();
            };
            const auto putBack = [&]
            {
                fileA.deleteFile();
                expect (aside.moveFileTo (fileA), "the file is put back");
            };
            const auto saveIn = [&] (Rig& r, ProjectInfo& info)
            {
                juce::String error;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            };
            const auto expectTakeABack = [&] (const ProjectInfo& info, const juce::String& what)
            {
                const SongItem* a = nullptr;
                const SongItem* b = nullptr;
                for (const auto& i : info.songItems)
                {
                    if (i.id == keptA) a = &i;
                    if (i.id == keptB) b = &i;
                }
                expect (a != nullptr && b != nullptr, what + ": the take's items are back");
                if (a == nullptr || b == nullptr)
                    return;
                expectEquals (a->track, 2, what);
                expectEquals ((int64_t) a->start, (int64_t) 2400, what);
                expectEquals ((int64_t) b->start, (int64_t) 9000, what);
                expect (a->take == b->take && a->take->length() == 1200, what);
                bool same = true;
                for (int64_t i = 0; i < a->take->length(); ++i)
                    same = same && a->take->channels[0][(size_t) i] == (float) i;
                expect (same, what + ": the take is there sample for sample");
            };
            // the unreadable file becomes readable where it is (a cloud file downloaded, a lock
            // released): only possible when no save deleted it
            const auto hydrate = [&] (const juce::String& what)
            {
                const bool there = fileA.existsAsFile();
                expect (there, what + ": no save deleted the kept take's file");
                juce::MemoryBlock data;
                expect (aside.loadFileAsData (data));
                if (there)
                    expect (fileA.replaceWithData (data.getData(), data.getSize()));
                aside.deleteFile();
            };

            beginTest ("a kept multitrack take follows a sample-rate change: its items come back in place");
            {
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, false);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    r.engine->audioStopped();
                    r.engine->prepare (96000.0, 4096, r.numIn, r.numOut);
                    r.engine->process (nullptr, 0, nullptr, 0, 0, nullptr);
                    r.block (16);
                    r.block (16);
                    juce::String error;
                    expect (ProjectIO::resampleSession (*r.engine, 48000.0, error), error);
                    song.rescale (2.0);
                    r.block (16);
                    r.block (16);
                    r.engine->service();
                    const auto items = keptItems (info);
                    expect (items.size() == 2 && items[0].second == 4800 && items[1].second == 18000,
                            "the kept items' positions are at the new rate");
                    saveIn (r, info);
                }
                putBack();
                Rig r;   // back at 48 kHz
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                const SongItem* a = nullptr;
                const SongItem* b = nullptr;
                for (const auto& i : info.songItems)
                {
                    if (i.id == keptA) a = &i;
                    if (i.id == keptB) b = &i;
                }
                expect (a != nullptr && b != nullptr, "the take's items are back");
                if (a != nullptr && b != nullptr)
                {
                    expectEquals ((int64_t) a->start, (int64_t) 2400);
                    expectEquals ((int64_t) a->length, (int64_t) 3600);
                    expectEquals ((int64_t) a->offset, (int64_t) 37);
                    expectEquals ((int64_t) a->fadeIn, (int64_t) 100);
                    expectEquals ((int64_t) b->start, (int64_t) 9000);
                }
            }

            beginTest ("deleting a multitrack track moves and removes kept items like live ones, with undo; their file stays on disk");
            {
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, false);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    expect (keptItems (info) == std::vector<std::pair<int, int64_t>> { { 2, 2400 }, { 2, 9000 } });
                    expect (song.removeTrack (0));   // take B's track: take A's items move up a track
                    expect (keptItems (info) == std::vector<std::pair<int, int64_t>> { { 1, 2400 }, { 1, 9000 } },
                            "the kept items follow their track");
                    expect (song.undo());
                    expect (keptItems (info) == std::vector<std::pair<int, int64_t>> { { 2, 2400 }, { 2, 9000 } }, "undo");
                    expect (song.redo());
                    expect (keptItems (info) == std::vector<std::pair<int, int64_t>> { { 1, 2400 }, { 1, 9000 } }, "redo");
                    saveIn (r, info);
                }
                putBack();
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    expect (ProjectIO::load (*r.engine, info, folder, error), error);
                    expectEquals ((int) info.songItems.size(), 2);
                    for (const auto& i : info.songItems)
                        expectEquals (i.track, 1, "back on the track they moved to");
                }

                // deleting the kept take's own track takes its items out of the project, but a
                // save never deletes its file: undo, save, and the take is back when it can be read
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, true);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    expectEquals (song.itemCount (2), 2, "the kept items count on their track");
                    expect (song.removeTrack (2));
                    expect (keptItems (info).empty(), "the kept items go with their track");
                    saveIn (r, info);
                    expect (fileA.existsAsFile() && fileA.getSize() == 7, "the save never deleted the kept take's file");
                    expect (song.undo());
                    expect (keptItems (info) == std::vector<std::pair<int, int64_t>> { { 2, 2400 }, { 2, 9000 } }, "undo");
                    expect (song.redo());
                    expect (keptItems (info).empty(), "redo");
                    saveIn (r, info);   // a second save without it: still never deleted
                    expect (fileA.existsAsFile() && fileA.getSize() == 7, "the second save never deleted it either");
                    expect (song.undo());
                    saveIn (r, info);
                }
                hydrate ("delete track, save, undo, save");
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    expect (ProjectIO::load (*r.engine, info, folder, error), error);
                    expectEquals (info.unloadedSongTakes.size(), 0);
                    expectEquals ((int) info.songItems.size(), 3);
                    expectTakeABack (info, "delete track, save, undo, save");
                }

                // saved and reopened without it: the project no longer has it, its file stays on disk
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, true);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    expect (song.removeTrack (2));
                    saveIn (r, info);
                }
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    ProjectIO::load (*r.engine, info, folder, error);
                    expect (! error.contains ("Multitrack audio"), "not in the project any more: " + error);
                    expectEquals (info.unloadedSongTakes.size(), 0);
                    expectEquals ((int) info.songItems.size(), 1, "take B's item stays");
                    info.folder = folder;
                    r.block (16);
                    r.block (16);
                    r.engine->service();
                    saveIn (r, info);
                    expect (fileA.existsAsFile() && fileA.getSize() == 7, "its file is never deleted, not even by a later save");
                }
                aside.deleteFile();
            }

            beginTest ("SongModel::clear takes kept items too, with undo; their file is never deleted");
            {
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, true);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    song.clear();
                    expectEquals ((int) info.songItems.size(), 0);
                    expect (keptItems (info).empty(), "the kept items are cleared with the rest");
                    saveIn (r, info);
                    expect (fileA.existsAsFile() && fileA.getSize() == 7, "the save never deleted the kept take's file");
                    expect (song.undo());
                    expectEquals ((int) info.songItems.size(), 1);
                    expectEquals ((int) keptItems (info).size(), 2, "undo brings the kept items back");
                    saveIn (r, info);
                }
                hydrate ("clear, save, undo, save");
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expectEquals (info.unloadedSongTakes.size(), 0);
                expectEquals ((int) info.songItems.size(), 3);
                expectTakeABack (info, "clear, save, undo, save");
            }

            beginTest ("new material over a kept take's items is never overwritten or deleted when the take comes back");
            {
                int fresh = 0;
                {
                    Rig r;
                    ProjectInfo info;
                    openWithoutA (r, info, true);
                    SongModel song (*r.engine, info);
                    song.projectLoaded();
                    putClip (r, 2, 0, 1500, 0.5f);
                    fresh = song.addClip (2, 0, 2, 2400, 1500);   // on the kept take's track, over its first item
                    expect (fresh > std::max (keptA, keptB), "a new item never takes a kept item's id");
                    saveIn (r, info);
                }
                hydrate ("new material");
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expectEquals ((int) info.songItems.size(), 4, "every item, old and new");
                expectTakeABack (info, "new material");
                const SongItem* n = nullptr;
                const SongItem* a = nullptr;
                for (const auto& i : info.songItems)
                {
                    if (i.id == fresh) n = &i;
                    if (i.id == keptA) a = &i;
                }
                expect (n != nullptr, "the new item is there");
                if (n != nullptr && a != nullptr)
                {
                    expectEquals (n->track, 2);
                    expectEquals ((int64_t) n->start, (int64_t) 2400);
                    expectEquals ((int64_t) n->length, (int64_t) 1500);
                    expect (n->take != a->take, "its own take");
                    bool same = n->take->length() == 1500;
                    for (int64_t i = 0; same && i < n->take->length(); ++i)
                        same = n->take->channels[0][(size_t) i] == 0.5f;
                    expect (same, "the new take is there sample for sample");
                }
            }

            beginTest ("a project saved without SONG tracks gets a lane for every kept take's items");
            {
                // as saved before SONG tracks: no "tracks" list, lanes come from the items
                const auto dropTracks = [&]
                {
                    const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
                    auto root = juce::JSON::parse (file.loadFileAsString());
                    if (auto* song = root.getProperty ("song", {}).getDynamicObject())
                        song->removeProperty ("tracks");
                    expect (file.replaceWithText (juce::JSON::toString (root)));
                };
                {
                    makeProject();
                    dropTracks();
                    expect (fileA.moveFileTo (aside));
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    ProjectIO::load (*r.engine, info, folder, error);
                    expectEquals ((int) info.songTracks.size(), 3, "take A's items (track 3) get their lane");
                    fileA.deleteFile();
                    expect (aside.moveFileTo (fileA));
                }
                // every take unreadable: the lanes are still there, and the takes come back on them
                makeProject();
                dropTracks();
                juce::String relB;
                const auto root = juce::JSON::parse (folder.getChildFile (ProjectIO::kProjectFileName).loadFileAsString());
                for (const auto& t : *root.getProperty ("song", {}).getProperty ("takes", {}).getArray())
                    if (t.getProperty ("file", "").toString() != relA)
                        relB = t.getProperty ("file", "").toString();
                const auto fileB = ProjectIO::projectAudioFile (folder, relB);
                const auto asideB = base.getChildFile ("asideB.wav");
                expect (fileA.moveFileTo (aside) && fileB.moveFileTo (asideB));
                {
                    Rig r;
                    ProjectInfo info;
                    juce::String error;
                    ProjectIO::load (*r.engine, info, folder, error);
                    expectEquals (info.unloadedSongTakes.size(), 2);
                    expectEquals ((int) info.songTracks.size(), 3, "a lane for every kept item's track");
                    info.folder = folder;
                    r.block (16);
                    r.block (16);
                    r.engine->service();
                    saveIn (r, info);
                }
                expect (aside.moveFileTo (fileA) && asideB.moveFileTo (fileB), "the files are put back");
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expectEquals ((int) info.songTracks.size(), 3);
                expectEquals ((int) info.songItems.size(), 3);
                expectTakeABack (info, "every take unreadable, no tracks list");
            }
            base.deleteRecursively();
        }

        beginTest ("a project's file paths never reach outside its audio folder: load, save and Save As");
        {
            expect (ProjectIO::isProjectAudioPath ("audio/t1_s1_x.wav"));
            for (auto bad : { "", "audio/", "audio/.wav", "audio/../victim.wav", "audio/a/../../v.wav", "audio/sub/x.wav",
                              "audio/..\\v.wav", "audio/C:v.wav", "/etc/v.wav", "../audio/v.wav", "audio/v.aiff", "audio/.hidden.wav" })
                expect (! ProjectIO::isProjectAudioPath (bad), bad);

            const auto base = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                  .getChildFile ("LoopMindPathTest-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
            const auto folder = base.getChildFile ("proj");
            const auto inFolder = folder.getChildFile ("victim.wav");   // audio/../victim.wav
            const auto outside = base.getChildFile ("outside.wav");     // audio/../../outside.wav
            const auto takeVictim = base.getChildFile ("take.wav");     // audio/../../take.wav
            {
                Rig r;
                putClip (r, 0, 0, 1200, -1.0f);
                ProjectInfo info;
                SongModel song (*r.engine, info);
                song.addClip (0, 0, 3, 2400, 3600);
                juce::String error;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            // real WAVs, so an unchecked load would read them in and the next save would delete them
            std::vector<float> ramp (800, 0.25f);
            const float* ptrs[] { ramp.data() };
            juce::String werr;
            for (const auto& f : { inFolder, outside, takeVictim })
                expect (ProjectIO::writeWav (f, ptrs, 1, 800, 48000.0, werr), werr);

            const auto projectFile = folder.getChildFile (ProjectIO::kProjectFileName);
            auto root = juce::JSON::parse (projectFile.loadFileAsString());
            auto* clips = root.getProperty ("clips", {}).getArray();
            expect (clips != nullptr && clips->size() == 1);
            auto extra = juce::JSON::parse (juce::JSON::toString ((*clips)[0]));
            extra.getDynamicObject()->setProperty ("scene", 1);
            extra.getDynamicObject()->setProperty ("file", "audio/../victim.wav");
            (*clips)[0].getDynamicObject()->setProperty ("file", "audio/../../outside.wav");
            clips->add (extra);
            auto* takes = root.getProperty ("song", {}).getProperty ("takes", {}).getArray();
            expect (takes != nullptr && takes->size() == 1);
            (*takes)[0].getDynamicObject()->setProperty ("file", "audio/../../take.wav");
            expect (projectFile.replaceWithText (juce::JSON::toString (root)));

            {
                Rig r;
                ProjectInfo info;
                juce::String error;
                ProjectIO::load (*r.engine, info, folder, error);
                expect (error.contains ("is not a file in the project's audio folder"), error);
                expectEquals (info.unloadedClips.size(), 2, "both crafted clips are kept unloaded, not read");
                r.block (16);
                r.block (16);   // (a save waits for the engine to take the load in: two blocks)
                r.engine->service();
                expect (r.engine->slotStatus (0, 0).getState() == ClipState::Empty, "the outside file was never read in");

                error.clear();
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
                expect (inFolder.existsAsFile(), "a save never deletes outside audio/");
                expect (outside.existsAsFile(), "a save never deletes outside the project");
                expect (takeVictim.existsAsFile(), "a song take path never deletes outside the project");

                const auto other = base.getChildFile ("sub").getChildFile ("proj2");
                info.folder = folder;
                expect (ProjectIO::save (*r.engine, info, other, error), error);
                expect (! base.getChildFile ("sub").getChildFile ("outside.wav").existsAsFile(), "Save As copies nothing out of the new folder");
                expect (! other.getChildFile ("victim.wav").existsAsFile());
                expect (outside.existsAsFile() && inFolder.existsAsFile() && takeVictim.existsAsFile());
            }
            base.deleteRecursively();
        }

        beginTest ("snapping lands on bar or beat lines, never below zero, and Off leaves the sample");
        {
            using SongLayout::Snap;
            expectEquals (SongLayout::snapSample (1049, 1000, 250, Snap::Bar), (int64_t) 1000);
            expectEquals (SongLayout::snapSample (1500, 1000, 250, Snap::Bar), (int64_t) 2000);
            expectEquals (SongLayout::snapSample (1130, 1000, 250, Snap::Beat), (int64_t) 1250);
            expectEquals (SongLayout::snapSample (1130, 1000, 250, Snap::Off), (int64_t) 1130);
            expectEquals (SongLayout::snapSample (-400, 1000, 250, Snap::Bar), (int64_t) 0);
            const auto bb = SongLayout::barBeat (2600, 1000, 250);
            expectEquals (bb.first, 3);
            expectEquals (bb.second, 3);
        }

        beginTest ("stems end on a bar line after the last item, with a bar for the tails, whatever changes");
        {
            expectEquals (SongLayout::barSamples (120.0, 4, 4, 48000.0), (int64_t) 96000);
            expectEquals (SongLayout::barSamples (0.0, 4, 4, 48000.0), (int64_t) 96000);
            expectEquals (SongLayout::barSamples (90.0, 3, 4, 44100.0), (int64_t) 88200);
            expectEquals (SongLayout::barSamples (130.0, 4, 4, 44100.0), (int64_t) 81415);
            expectEquals (SongLayout::stemsLength (0, 96000), (int64_t) 0);
            expectEquals (SongLayout::stemsLength (1, 96000), (int64_t) 192000);
            expectEquals (SongLayout::stemsLength (96000, 96000), (int64_t) 192000);
            expectEquals (SongLayout::stemsLength (96001, 96000), (int64_t) 288000);
            expectEquals (SongLayout::stemsLength (5, 0), (int64_t) 0);
            Rig r;
            putClip (r, 0, 0, 1200, 0.25f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.stemsEnd(), (int64_t) 0);
            const auto bar = song.barSamples();
            song.addClip (0, 0, 0, bar - 600, 1200);
            expectEquals (song.stemsEnd(), 3 * bar);
            song.undo();
            expectEquals (song.stemsEnd(), (int64_t) 0);
        }

        beginTest ("a loop dropped on the song lands on the lane under the mouse, snapped; its own track over the ruler");
        {
            using SongLayout::Snap;
            auto d = SongLayout::placeDrop (2, 0, 4, 2400, 1000, 250, Snap::Bar);
            expectEquals (d.track, 2);
            expectEquals (d.start, (int64_t) 2000);
            d = SongLayout::placeDrop (-1, 1, 4, 2400, 1000, 250, Snap::Beat);
            expectEquals (d.track, 1);
            expectEquals (d.start, (int64_t) 2500);
            expectEquals (SongLayout::placeDrop (9, 0, 4, 0, 1000, 250, Snap::Bar).track, 3);
            expectEquals (SongLayout::placeDrop (-1, 7, 4, 0, 1000, 250, Snap::Bar).track, 3);
        }

        beginTest ("peaks summarise a take, and follow an item's offset, reverse and repeats");
        {
            SongTake take;
            take.channels.resize (1);
            for (int i = 0; i < 1000; ++i)
                take.channels[0].push_back ((float) i / 1000.0f);   // a ramp up
            const auto peaks = SongLayout::computePeaks (take, 100);
            expectEquals ((int) peaks.lo.size(), 10);
            expectWithinAbsoluteError (peaks.hi[9], 0.999f, 1e-5f);
            expectWithinAbsoluteError (peaks.lo[0], 0.0f, 1e-5f);

            float lo = 0.0f, hi = 0.0f;
            SongLayout::itemPeaks (peaks, 1000, 0, false, 0, 100, lo, hi);
            expectWithinAbsoluteError (hi, 0.099f, 1e-5f);
            SongLayout::itemPeaks (peaks, 1000, 0, true, 0, 100, lo, hi);   // reversed: starts at the loud end
            expectWithinAbsoluteError (lo, 0.9f, 1e-5f);
            SongLayout::itemPeaks (peaks, 1000, 900, false, 100, 200, lo, hi);   // wraps past the end
            expectWithinAbsoluteError (hi, 0.099f, 1e-5f);
            SongLayout::itemPeaks (peaks, 1000, 0, false, 0, 5000, lo, hi);   // longer than the take: all of it
            expectWithinAbsoluteError (hi, 0.999f, 1e-5f);
            expectWithinAbsoluteError (lo, 0.0f, 1e-5f);

            expectEquals ((int) SongLayout::repeatPoints (2500, 0, 1000).size(), 2);
            expectEquals (SongLayout::repeatPoints (2500, 0, 1000)[0], (int64_t) 1000);
            expectEquals (SongLayout::repeatPoints (2500, 300, 1000)[0], (int64_t) 700);   // started 300 in
            expect (SongLayout::repeatPoints (900, 0, 1000).empty());
        }

        beginTest ("a bounce renders the item exactly as it plays: reversed, faded, repeating");
        {
            SongItem item;
            auto source = std::make_shared<SongTake>();
            source->channels.resize (2);
            for (int i = 0; i < 300; ++i)
            {
                source->channels[0].push_back ((float) i / 300.0f);
                source->channels[1].push_back (-(float) i / 300.0f);
            }
            item.take = source;
            item.start = 500;
            item.length = 800;   // loops the 300-sample take 2.67 times
            item.offset = 70;
            item.fadeIn = 120;
            item.fadeOut = 200;
            item.gain = 0.6f;
            item.reverse = true;
            const auto out = SongLayout::renderItem (item);
            expect (out != nullptr);
            expectEquals (out->length(), (int64_t) 800);
            expectEquals (out->numChannels(), 2);
            bool same = true;
            for (int64_t i = 0; i < item.length && same; ++i)
                for (int c = 0; c < 2; ++c)
                    same = same && std::abs (out->channels[(size_t) c][(size_t) i]
                                             - item.take->channels[(size_t) c][(size_t) item.sourceIndex (i)] * item.envelope (i)) < 1e-7f;
            expect (same, "every sample matches sourceIndex and envelope");

            // played as an item with nothing left to apply, it sounds the same
            SongItem flat = item;
            flat.take = out;
            flat.offset = 0;
            flat.fadeIn = flat.fadeOut = 0;
            flat.gain = 1.0f;
            flat.reverse = false;
            same = true;
            for (int64_t i = 0; i < item.length && same; ++i)
                same = std::abs (out->channels[0][(size_t) flat.sourceIndex (i)] * flat.envelope (i)
                                 - item.take->channels[0][(size_t) item.sourceIndex (i)] * item.envelope (i)) < 1e-7f;
            expect (same);

            SongItem none;
            expect (SongLayout::renderItem (none) == nullptr);
        }

        beginTest ("replaceTake swaps the audio and bakes the item in as one undo step; undo brings the old take back");
        {
            Rig r;
            putClip (r, 0, 0, 2000, 0.5f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto id = song.addClip (0, 0, 0, 1000, 0);
            auto item = *song.find (id);
            item.fadeIn = 300;
            item.gain = 0.5f;
            item.reverse = true;
            item.offset = 100;
            song.update (item);
            const auto before = song.find (id)->take;
            const auto rendered = SongLayout::renderItem (*song.find (id));
            int notified = 0;
            const auto listener = song.addListener ([&notified] { ++notified; });
            expect (song.replaceTake (id, rendered));
            expectEquals (notified, 1);
            const auto& now = *song.find (id);
            expect (now.take == rendered);
            expectEquals (now.offset, (int64_t) 0);
            expectEquals (now.fadeIn, (int64_t) 0);
            expect (now.gain == 1.0f);
            expect (! now.reverse);
            expectEquals (now.length, (int64_t) 2000);
            expectEquals (now.start, (int64_t) 1000);
            expect (song.undo());
            expect (song.find (id)->take == before);
            expect (song.find (id)->reverse);
            expectEquals (song.find (id)->fadeIn, (int64_t) 300);
            expect (song.redo());
            expect (song.find (id)->take == rendered);
            expect (! song.replaceTake (id, nullptr));
            expect (! song.replaceTake (999, rendered));
            song.removeListener (listener);
            song.remove (id);
            expectEquals (notified, 3);   // replace, undo, redo; none after removeListener
        }

        beginTest ("insert adds a copy under a fresh id as one undo step, sharing the take");
        {
            Rig r;
            putClip (r, 0, 0, 2000, 0.5f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto id = song.addClip (0, 0, 0, 0, 0);
            auto copy = *song.find (id);
            song.remove (id);   // the original is gone; the copy still has its audio
            copy.start = 5000;
            copy.track = 2;
            const auto made = song.insert (copy);
            expect (made != 0 && made != id);
            expectEquals (song.find (made)->start, (int64_t) 5000);
            expectEquals (song.find (made)->track, 2);
            expect (song.find (made)->take == copy.take);
            expect (song.undo());
            expect (song.find (made) == nullptr);
            SongItem empty;
            expectEquals (song.insert (empty), 0);
        }

        beginTest ("normalize puts the played peak at -1 dBFS, looking only at the part the item plays");
        {
            SongItem item;
            auto source = std::make_shared<SongTake>();
            source->channels.assign (2, std::vector<float> (1000, 0.1f));
            source->channels[1][900] = -0.5f;   // the loudest sample, on the right channel
            item.take = source;
            item.length = 1000;
            expectWithinAbsoluteError (SongLayout::playedPeak (item), 0.5f, 1e-6f);
            const auto g = SongLayout::normalizeGain (SongLayout::playedPeak (item));
            expectWithinAbsoluteError (g * 0.5f, std::pow (10.0f, -1.0f / 20.0f), 1e-5f);
            item.length = 400;   // plays 0..399: the peak is 0.1
            expectWithinAbsoluteError (SongLayout::playedPeak (item), 0.1f, 1e-6f);
            item.offset = 700;   // 700..999 then wraps to 0..99 for a 400-long item: reaches the sample at 900 only up to 1000
            expectWithinAbsoluteError (SongLayout::playedPeak (item), 0.5f, 1e-6f);
            item.offset = 500;   // 500..899: stops just short of it
            expectWithinAbsoluteError (SongLayout::playedPeak (item), 0.1f, 1e-6f);
            expectEquals (SongLayout::normalizeGain (0.0f, -1.0f, 1.25f), 1.25f);   // silence: unchanged
            expectWithinAbsoluteError (SongLayout::dbToGain (0.0f), 1.0f, 1e-6f);
            expectEquals (SongLayout::dbToGain (SongLayout::kMinDb), 0.0f);
            expectWithinAbsoluteError (SongLayout::gainToDb (SongLayout::dbToGain (-6.0f)), -6.0f, 1e-4f);
            expectEquals (SongLayout::gainToDb (0.0f), SongLayout::kMinDb);
        }

        beginTest ("song items honour their song track's own volume, pan, mute and solo");
        {
            // plays a 0.5 item on track 0 and returns the settled left / right levels
            const auto levels = [&] (auto setup)
            {
                Rig r;
                r.source = [] (int64_t, int) { return 0.0f; };
                putClip (r, 0, 0, 12000, 0.5f);
                putClip (r, 1, 0, 12000, 0.1f);
                ProjectInfo info;
                SongModel song (*r.engine, info);
                song.addClip (0, 0, 0, 0);
                r.engine->setNumSongTracks (2);
                setup (*r.engine);
                r.block (2048);   // let the smoothed gains settle
                r.engine->song().locate (0);
                r.engine->song().play();
                std::vector<float> left, right;
                while (left.size() < 9000)
                {
                    r.block (256);
                    left.insert (left.end(), r.out[0].begin(), r.out[0].begin() + 256);
                    right.insert (right.end(), r.out[1].begin(), r.out[1].begin() + 256);
                }
                return std::pair { average (left, 6000, 9000), average (right, 6000, 9000) };
            };

            const auto base = levels ([] (Engine&) {});
            expect (base.first > 0.1f, "the song item is audible at unity");

            const auto quiet = levels ([] (Engine& e) { e.songTrackParams (0).volume.store (0.5f); });
            expectWithinAbsoluteError (quiet.first, base.first * 0.5f, 0.02f);

            const auto left = levels ([] (Engine& e) { e.songTrackParams (0).pan.store (-1.0f); });
            expect (left.first > 0.1f && left.second < 1e-3f, "pan hard left silences the right side");
            const auto right = levels ([] (Engine& e) { e.songTrackParams (0).pan.store (1.0f); });
            expect (right.second > 0.1f && right.first < 1e-3f, "pan hard right silences the left side");

            const auto muted = levels ([] (Engine& e) { e.songTrackParams (0).mute.store (true); });
            expectWithinAbsoluteError (muted.first, 0.0f, 1e-3f);
            expectWithinAbsoluteError (muted.second, 0.0f, 1e-3f);

            const auto otherSolo = levels ([] (Engine& e) { e.songTrackParams (1).solo.store (true); });
            expectWithinAbsoluteError (otherSolo.first, 0.0f, 1e-3f);
            const auto ownSolo = levels ([] (Engine& e) { e.songTrackParams (0).solo.store (true); });
            expectWithinAbsoluteError (ownSolo.first, base.first, 0.02f);
        }

        beginTest ("a scene dropped as a stack lands on one track: each loop keeps its own level and pan, the lane's volume scales them all");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            putClip (r, 0, 0, 12000, 0.5f);
            putClip (r, 1, 0, 12000, 0.2f);
            r.engine->trackParams (1).volume.store (0.5f);
            r.engine->trackParams (1).pan.store (-1.0f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto ids = song.addSceneStack (0, 2, 0);
            expectEquals ((int) ids.size(), 2);
            expectEquals ((int) song.items().size(), 2);
            for (const auto& item : song.items())
            {
                expectEquals (item.track, 2);
                expect (item.printed, "a stack member carries its own source's replay effects");
                expectEquals (item.stack, song.items().front().stack);
                expect (item.stack != 0);
            }
            const auto* second = song.find (ids[1]);
            expect (second != nullptr && second->sourceTrack == 1);
            expectWithinAbsoluteError (second->gain, 0.5f, 1e-4f);
            expectWithinAbsoluteError (second->pan, -1.0f, 1e-6f);
            expect (song.canUndo());

            const auto play = [&] (float laneVolume)
            {
                r.engine->songTrackParams (2).volume.store (laneVolume);   // the lane is song track 2
                r.engine->trackParams (0).mute.store (true);   // the LOOPER loops stay out of it
                r.engine->trackParams (1).mute.store (true);
                r.block (2048);
                r.engine->song().locate (0);
                r.engine->song().play();
                std::vector<float> left, right;
                while (left.size() < 9000)
                {
                    r.block (256);
                    left.insert (left.end(), r.out[0].begin(), r.out[0].begin() + 256);
                    right.insert (right.end(), r.out[1].begin(), r.out[1].begin() + 256);
                }
                r.engine->song().stop();
                r.block (1024);
                return std::pair { average (left, 6000, 9000), average (right, 6000, 9000) };
            };
            const auto full = play (1.0f);
            expectWithinAbsoluteError (full.first, 0.5f + 0.2f * 0.5f, 0.03f);   // the second loop panned hard left
            expectWithinAbsoluteError (full.second, 0.5f, 0.03f);
            const auto half = play (0.5f);
            expectWithinAbsoluteError (half.first, full.first * 0.5f, 0.03f);
            expectWithinAbsoluteError (half.second, full.second * 0.5f, 0.03f);

            // saved and loaded: the stack, its pans and the print flag come back
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getChildFile ("LoopMindStackTest-" + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
            juce::String error;
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            {
                Rig r2;
                ProjectInfo loaded;
                expect (ProjectIO::load (*r2.engine, loaded, folder, error), error);
                expectEquals ((int) loaded.songItems.size(), 2);
                if (loaded.songItems.size() == 2)
                {
                    expect (loaded.songItems[1].printed);
                    expectEquals (loaded.songItems[1].stack, info.songItems[1].stack);
                    expectWithinAbsoluteError (loaded.songItems[1].pan, -1.0f, 1e-6f);
                    expectEquals (loaded.songItems[1].sourceTrack, 1);
                }
            }
            folder.deleteRecursively();
        }

        beginTest ("a whole stack moves, copies and deletes as one undo step; a copy is a new stack");
        {
            Rig r;
            putClip (r, 0, 0, 12000, 0.5f);
            putClip (r, 1, 0, 12000, 0.2f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto ids = song.addSceneStack (0, 2, 4000);
            expectEquals ((int) ids.size(), 2);
            const auto stack = song.find (ids[0])->stack;
            expectEquals ((int) song.stackMembers (stack).size(), 2);
            expect (song.stackMembers (0).empty());

            // a drag moving every member: one undo step
            const auto before = (int) song.items().size();
            song.beginGesture();
            for (const auto id : ids)
            {
                auto moved = *song.find (id);
                moved.start += 3000;
                moved.track = 1;
                song.update (moved);
                moved.start += 500;
                song.update (moved);
            }
            song.endGesture();
            expectEquals (song.find (ids[1])->start, (int64_t) 7500);
            expectEquals (song.find (ids[0])->track, 1);
            expect (song.undo());
            expectEquals (song.find (ids[1])->start, (int64_t) 4000);
            expectEquals (song.find (ids[0])->track, 2);
            expectEquals ((int) song.items().size(), before);

            // copies: a fresh stack, same shape, one undo step
            const auto copies = song.duplicateStack (stack, 20000);
            expectEquals ((int) copies.size(), 2);
            expectEquals ((int) song.items().size(), before + 2);
            const auto fresh = song.find (copies[0])->stack;
            expect (fresh != 0 && fresh != stack);
            expectEquals (song.find (copies[1])->stack, fresh);
            expectEquals (song.find (copies[0])->start, (int64_t) 20000);
            expectEquals ((int) song.stackMembers (stack).size(), 2);
            expectEquals ((int) song.stackMembers (fresh).size(), 2);
            expect (song.undo());
            expectEquals ((int) song.items().size(), before);
            expect (song.stackMembers (fresh).empty());

            // deleting every member in one gesture: one undo brings the stack back
            song.beginGesture();
            for (const auto id : ids)
                song.remove (id);
            song.endGesture();
            expect (song.items().empty());
            expect (song.undo());
            expectEquals ((int) song.stackMembers (stack).size(), 2);
        }

        beginTest ("duplicate scene copies every loop and its name into the next empty scene");
        {
            Rig r;
            putClip (r, 0, 0, 3000, 0.25f);
            putClip (r, 1, 0, 3000, 0.5f);
            putClip (r, 0, 1, 3000, 0.1f);   // scene 2 is taken: the copy goes to scene 3
            ProjectInfo info;
            ProjectIO::installTrackChains (*r.engine, info);
            info.sceneNames[0] = "Verse";
            info.clipNames[1][0] = "Bass";
            int copied = 0;
            const auto target = ProjectIO::duplicateScene (*r.engine, info, 0, copied);
            r.block (64);
            r.engine->service();
            expectEquals (target, 2);
            expectEquals (copied, 2);
            expect (r.engine->slotStatus (0, 2).getState() != ClipState::Empty);
            expect (r.engine->slotStatus (1, 2).getState() != ClipState::Empty);
            expectEquals (info.sceneNames[2], juce::String ("Verse 2"));
            expectEquals (info.clipNames[1][2], juce::String ("Bass"));

            // no empty scene after it: one is added at the end
            const auto scenes = r.engine->transport().numScenes.load();
            for (int s = 3; s < scenes; ++s)
                putClip (r, 2, s, 1000, 0.1f);
            const auto added = ProjectIO::duplicateScene (*r.engine, info, 0, copied);
            r.block (64);
            r.engine->service();
            expectEquals (added, scenes);
            expectEquals (r.engine->transport().numScenes.load(), scenes + 1);
            expect (r.engine->slotStatus (1, scenes).getState() != ClipState::Empty);
        }

        beginTest ("the model reports loop and scene lengths and its beat for the view");
        {
            Rig r;
            putClip (r, 0, 1, 3000, 0.1f);
            putClip (r, 1, 1, 5000, 0.1f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            expectEquals (song.clipLength (0, 1), (int64_t) 3000);
            expectEquals (song.clipLength (0, 0), (int64_t) 0);
            expectEquals (song.sceneLength (1), (int64_t) 5000);
            expectEquals (song.beatSamples() * r.engine->transport().numerator.load(), song.barSamples());
        }
    }
};

static SongTest songTest;
} // namespace
