// SONG tracks (docs/SONG-TRACKS.md, Phase 1): their own strips with their own chains and
// mixer settings, the LOOP / SONG monitor owner, and the chunked recorder.

#include "AllocGuard.h"
#include "TestRig.h"
#include "engine/SongRecorder.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;

/** A one-channel item of `length` samples, every sample `value`, on SONG track `track`. */
SongItem constItem (int id, int track, int64_t start, int64_t length, float value)
{
    auto take = std::make_shared<SongTake>();
    take->channels.push_back (std::vector<float> ((size_t) length, value));
    SongItem item;
    item.id = id;
    item.track = track;
    item.start = start;
    item.length = length;
    item.take = take;
    return item;
}

void publish (Rig& r, const std::vector<SongItem>& items, int songTracks)
{
    r.engine->setNumSongTracks (songTracks);
    r.engine->song().publish (SongSnapshot::build (items));
}

std::unique_ptr<MixerFxStack> gainStack (float db)
{
    auto gain = defaultFxSlot (FxType::Gain);
    gain.values[0] = db;
    return std::make_unique<MixerFxStack> (FxStackConfig { gain });
}

/** Run until the smoothed gains settle, then return the average of output channel `ch` over one block. */
float level (Rig& r, int ch = 0, int settle = 4096)
{
    r.run (settle);
    r.block (256);
    double sum = 0.0;
    for (int i = 0; i < 256; ++i)
        sum += r.out[(size_t) ch][(size_t) i];
    return (float) (sum / 256.0);
}

class SongTrackTest : public juce::UnitTest
{
public:
    SongTrackTest() : juce::UnitTest ("SongTracks", "SongTracks") {}

    void runTest() override
    {
        beginTest ("items play on their song track through its own chain, never through the LOOPER input chain");
        {
            Rig r (48000.0, 5.0, 0, 2);
            r.source = [] (int64_t, int) { return 0.0f; };
            publish (r, { constItem (1, 0, 0, 480000, 0.25f) }, 1);
            r.engine->setInputChain (gainStack (6.0f));   // the LOOPER input chain: song items must not touch it
            r.engine->trackParams (0).monitor.store (false);
            r.engine->song().locate (0);
            r.engine->song().play();
            expectWithinAbsoluteError (level (r), 0.25f, 0.002f);   // no song chain: dry

            auto stack = gainStack (6.0f);
            auto* controls = stack.get();
            r.engine->setSongTrackChain (0, std::move (stack));
            expectWithinAbsoluteError (level (r), 0.25f * 1.995f, 0.004f);   // chain slot on
            expect (controls->setEffectBypassed (FxType::Gain, true));
            expectWithinAbsoluteError (level (r), 0.25f, 0.002f);           // slot off
            expect (controls->setEffectBypassed (FxType::Gain, false));
            expectWithinAbsoluteError (level (r), 0.25f * 1.995f, 0.004f);
            expect (r.engine->getSongTrackChain (0) == controls);
            expect (r.engine->getSongTrackPlaybackChain (0) != nullptr, "a stack gets its own playback instance");

            // an item on a song track that does not run is silent
            publish (r, { constItem (1, 3, 0, 480000, 0.25f) }, 1);
            expectWithinAbsoluteError (level (r), 0.0f, 1e-4f);
            publish (r, { constItem (1, 3, 0, 480000, 0.25f) }, 4);
            expectWithinAbsoluteError (level (r), 0.25f, 0.002f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("volume, pan, mute and solo are per song track; solo is among song tracks only");
        {
            const auto levels = [&] (auto setup)
            {
                Rig r (48000.0, 5.0, 0, 2);
                r.source = [] (int64_t, int) { return 0.0f; };
                publish (r, { constItem (1, 0, 0, 480000, 0.5f) }, 2);
                setup (*r.engine);
                r.engine->song().locate (0);
                r.engine->song().play();
                r.run (16384);   // the smoothed gains settle
                r.block (256);
                float l = 0.0f, rr = 0.0f;
                for (int i = 0; i < 256; ++i)
                {
                    l += r.out[0][(size_t) i] / 256.0f;
                    rr += r.out[1][(size_t) i] / 256.0f;
                }
                return std::pair { l, rr };
            };
            const auto base = levels ([] (Engine&) {});
            expectWithinAbsoluteError (base.first, 0.5f, 0.002f);
            expectWithinAbsoluteError (base.second, 0.5f, 0.002f);
            const auto quiet = levels ([] (Engine& e) { e.songTrackParams (0).volume.store (0.5f); });
            expectWithinAbsoluteError (quiet.first, base.first * 0.5f, 0.01f);
            const auto left = levels ([] (Engine& e) { e.songTrackParams (0).pan.store (-1.0f); });
            expect (left.first > 0.4f && left.second < 1e-3f);
            const auto right = levels ([] (Engine& e) { e.songTrackParams (0).pan.store (1.0f); });
            expect (right.second > 0.4f && right.first < 1e-3f);
            const auto muted = levels ([] (Engine& e) { e.songTrackParams (0).mute.store (true); });
            expectWithinAbsoluteError (muted.first, 0.0f, 1e-3f);
            const auto otherSolo = levels ([] (Engine& e) { e.songTrackParams (1).solo.store (true); });
            expectWithinAbsoluteError (otherSolo.first, 0.0f, 1e-3f);
            const auto ownSolo = levels ([] (Engine& e) { e.songTrackParams (0).solo.store (true); });
            expectWithinAbsoluteError (ownSolo.first, base.first, 0.002f);
        }

        beginTest ("LOOPER solo does not silence song tracks, and song solo does not silence LOOPER tracks");
        {
            const auto total = [&] (auto setup)
            {
                Rig r (48000.0, 5.0, 0, 2);
                r.source = [] (int64_t, int) { return 0.0f; };
                r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                std::vector<float> loop (48000, 0.125f);
                const float* data[] { loop.data() };
                r.engine->installClip (0, 0, data, 1, (int64_t) loop.size());
                r.engine->trackParams (0).monitor.store (false);
                r.block (64);
                r.post (Command::Type::Launch, 0, 0);
                publish (r, { constItem (1, 0, 0, 480000, 0.5f) }, 2);
                setup (*r.engine);
                r.engine->song().locate (0);
                r.engine->song().play();
                return level (r);
            };
            expectWithinAbsoluteError (total ([] (Engine&) {}), 0.625f, 0.003f);
            // LOOPER track 1 soloed: LOOPER track 0 is silenced, the song track is not
            expectWithinAbsoluteError (total ([] (Engine& e) { e.trackParams (1).solo.store (true); }), 0.5f, 0.003f);
            // song track 1 soloed: song track 0 is silenced, the LOOPER loop is not
            expectWithinAbsoluteError (total ([] (Engine& e) { e.songTrackParams (1).solo.store (true); }), 0.125f, 0.003f);
        }

        beginTest ("the live input is monitored through the input chain in Loop mode and the selected song track in Song mode");
        {
            Rig r (48000.0, 5.0, 0, 2);
            r.source = [] (int64_t, int) { return 0.3f; };
            publish (r, {}, 2);
            r.engine->setInputChain (gainStack (6.0f));             // the LOOPER input chain: x1.995
            r.engine->setSongTrackChain (0, gainStack (-6.0f));     // song track 0: x0.501
            r.engine->setSongTrackChain (1, nullptr);               // song track 1: dry
            expect (r.engine->appMode() == AppMode::Loop);
            expectWithinAbsoluteError (level (r), 0.3f * 1.995f, 0.006f);   // Loop mode: the input chain, on one LOOPER track only

            r.engine->setAppMode (AppMode::Song);
            r.engine->setSelectedSongTrack (0);
            expectWithinAbsoluteError (level (r), 0.3f * 0.501f, 0.004f);   // Song mode: the selected song track only
            r.engine->setSelectedSongTrack (1);
            expectWithinAbsoluteError (level (r), 0.3f, 0.004f);
            r.engine->songTrackParams (1).monitor.store (false);
            expectWithinAbsoluteError (level (r), 0.0f, 1e-3f);             // its MON is off: nobody monitors

            r.engine->songTrackParams (1).monitor.store (true);
            r.engine->setAppMode (AppMode::Loop);
            expectWithinAbsoluteError (level (r), 0.3f * 1.995f, 0.006f);   // back: song tracks never monitor in Loop mode
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Song monitor follows armed inputs together and honours each MON switch");
        {
            Rig r (8000.0, 5.0, 0, 1);
            r.source = [] (int64_t, int ch) { return ch == 0 ? 0.25f : 0.5f; };
            publish (r, {}, 2);
            auto& engine = *r.engine;
            engine.setSongTrackInput (0, 0, false);
            engine.setSongTrackInput (1, 1, false);
            engine.setSongTrackMonitor (0, true);
            engine.setSongTrackMonitor (1, true);
            engine.setAppMode (AppMode::Song);
            engine.setSongArmMask (3u);
            expectWithinAbsoluteError (level (r), 0.75f, 0.001f);
            engine.setSongTrackMonitor (1, false);
            expectWithinAbsoluteError (level (r), 0.25f, 0.001f);
            engine.setSongTrackMonitor (1, true);
            engine.setSelectedSongTrack (1);
            engine.setSongArmMask (0);
            expectWithinAbsoluteError (level (r), 0.5f, 0.001f);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Song avoids monitoring the same input twice when stereo and mono routes overlap");
        {
            Rig r;
            auto& engine = *r.engine;
            engine.setNumSongTracks (3);
            engine.setSongTrackInput (0, 0, true);
            engine.setSongTrackInput (1, 0, false);
            engine.setSongTrackInput (2, 1, false);
            engine.setSongTrackMonitor (0, true);
            expect (! engine.songTrackParams (1).monitor.load() && ! engine.songTrackParams (2).monitor.load());
            engine.setSongTrackMonitor (2, true);
            engine.setSongTrackMonitor (1, true);
            expect (! engine.songTrackParams (0).monitor.load());
            expect (engine.songTrackParams (1).monitor.load() && engine.songTrackParams (2).monitor.load());
        }

        beginTest ("one sparse punch records independent mono and stereo lanes across chunks with sample-exact latency");
        {
            Rig r (8000.0, 5.0, 0, 1);
            r.sizes = { 31, 192, 512, 729 };
            r.source = [] (int64_t clock, int ch) { return (ch == 0 ? 1.0f : -2.0f) * (float) (clock + 1); };
            publish (r, {}, 8);
            auto& engine = *r.engine;
            engine.setSongTrackInput (1, 0, false);
            engine.setSongTrackInput (3, 1, false);
            engine.setSongTrackInput (7, 0, true);
            engine.setSongTrackMonitor (3, false);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 37, 0.0, 53);
            r.post (Command::Type::SetCalibration, 0, 0, 0, 1.25);   // +10 samples, 100 total
            engine.song().locate (5123);
            r.block (91);
            expectEquals (engine.song().position(), (int64_t) 5123, "the stopped transport shows the next punch position");
            const auto first = r.clock + 100;
            const auto mask = songTrackBit (1) | songTrackBit (3) | songTrackBit (7);
            expect (! engine.startSongRecordMask (0));
            expect (! engine.startSongRecordMask (mask | songTrackBit (8)));
            expect (engine.startSongRecordMask (mask));
            expect (! engine.startSongRecord (2));
            expect (engine.songRecordStatus (3).requested && ! engine.songRecordStatus (0).requested);
            const int64_t length = 2 * engine.songRecordChunkSamples() + 217;
            r.run (length);
            expect (engine.songRecordStatus (7).active && ! engine.songRecordStatus (2).active);
            expectEquals (engine.songRecordStatus().songTrack, 1);
            expectEquals (engine.songRecordStatus (3).length, length - 100);
            expect (engine.songRecordPeaks (0).empty() && ! engine.songRecordPeaks (7).empty());
            engine.stopSongRecord();
            r.block (99);
            expect (engine.songRecordStatus().active);
            r.block (31);
            SongRecording rec;
            for (int st : { 1, 3, 7 })
            {
                expect (engine.pollSongRecording (rec));
                expectEquals (rec.songTrack, st);
                expectEquals (rec.start, (int64_t) 5123);
                expectEquals (rec.endSample, rec.start + length);
                expect (rec.moreTracks == (st != 7) && rec.end == SongRecordEnd::Punched);
                const auto channels = st == 7 ? 2 : 1;
                expect (rec.take && rec.take->numChannels() == channels && rec.take->length() == length);
                if (! rec.take || rec.take->numChannels() != channels || rec.take->length() != length)
                    continue;
                int wrong = 0;
                for (int ch = 0; ch < channels; ++ch)
                    for (int64_t i = 0; i < length; ++i)
                        if (std::abs (rec.take->channels[(size_t) ch][(size_t) i] - r.source (first + i, st == 3 ? 1 : ch)) > 1.0e-6f)
                            ++wrong;
                expectEquals (wrong, 0);
                const auto& peaks = engine.songRecordPeaks (st);
                const auto bin = engine.songRecordPeakBinSamples();
                expectEquals ((int64_t) peaks.size(), (length + bin - 1) / bin);
                if (! peaks.empty())
                    expectEquals (peaks.back(), (st == 1 ? 1.0f : 2.0f) * (float) (first + length));
            }
            expect (! engine.pollSongRecording (rec) && ! engine.songRecordStatus().requested);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("all song tracks starve together, preserving their common prefix, then another punch succeeds");
        {
            Rig r (8000.0, 5.0, 0, 1);
            publish (r, {}, kMaxSongTracks);
            r.sizes = { 512 };
            r.autoService = false;
            auto& engine = *r.engine;
            expect (engine.startSongRecordMask ((1u << kMaxSongTracks) - 1u));
            const auto capacity = 6 * engine.songRecordChunkSamples();
            r.run (capacity + 1);
            expect (! engine.songRecordStatus().active && engine.songRecordStatus().requested);
            engine.serviceSongRecorder();
            SongRecording rec;
            for (int st = 0; st < kMaxSongTracks; ++st)
            {
                expect (engine.pollSongRecording (rec));
                expectEquals (rec.songTrack, st);
                expect (rec.moreTracks == (st + 1 < kMaxSongTracks));
                expect (rec.end == SongRecordEnd::Starved && rec.take && rec.take->length() == capacity);
            }
            r.autoService = true;
            expect (engine.startSongRecord (2));
            r.run (700);
            engine.stopSongRecord();
            r.block (64);
            expect (engine.pollSongRecording (rec) && rec.songTrack == 2 && rec.take && rec.take->length() == 700);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("disconnecting or re-preparing before service preserves every recorded channel");
        for (int restart = 0; restart < 3; ++restart)
        {
            Rig r (8000.0, 5.0, 0, 1);
            auto& engine = *r.engine;
            publish (r, {}, 2);
            engine.setSongTrackInput (0, 0, false);
            engine.setSongTrackInput (1, 1, false);
            r.source = [] (int64_t, int ch) { return ch == 0 ? 0.25f : -0.5f; };
            r.autoService = false;
            expect (engine.startSongRecordMask (3));
            const auto length = engine.songRecordChunkSamples() + 137;
            r.run (length);
            if (restart == 0)
            {
                engine.audioStopped();
                engine.service();
            }
            else
            {
                if (restart == 1)
                {
                    engine.stopSongRecord();
                    r.block (64);
                }
                engine.prepare (r.sr * 2, 4096, r.numIn, r.numOut);
            }
            SongRecording a, b;
            expect (engine.pollSongRecording (a) && engine.pollSongRecording (b));
            expect (a.moreTracks && ! b.moreTracks && a.take && b.take);
            expect (a.end == (restart == 1 ? SongRecordEnd::Punched : SongRecordEnd::TransportStopped));
            expect (a.end == b.end && a.start == b.start);
            if (a.take && b.take && a.take->length() > 0 && b.take->length() > 0)
            {
                expectEquals (a.take->length(), (int64_t) length);
                expectEquals (b.take->length(), (int64_t) length);
                expectEquals (a.take->channels.front().back(), 0.25f);
                expectEquals (b.take->channels.front().back(), -0.5f);
            }
            expect (! engine.songRecordStatus().requested && ! engine.pollSongRecording (a));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a device restart cancels the pending group and a repeated punch captures each loop only once");
        {
            Rig r (8000.0, 5.0, 0, 1);
            auto& engine = *r.engine;
            publish (r, {}, 2);
            expect (engine.startSongRecordMask (3));
            engine.prepare (r.sr, 4096, r.numIn, r.numOut);
            SongRecording a, b;
            expect (engine.pollSongRecording (a) && engine.pollSongRecording (b));
            expect (a.moreTracks && ! b.moreTracks && ! a.take && ! b.take);
            expect (a.end == SongRecordEnd::Cancelled && b.end == SongRecordEnd::Cancelled);
            r.block (64);
            expect (! engine.songRecordStatus().active && ! engine.songRecordStatus().requested);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            std::vector<float> loop (8000, 0.25f);
            const float* data[] { loop.data() };
            expect (engine.installClip (0, 0, data, 1, (int64_t) loop.size()));
            r.block (64);
            r.post (Command::Type::Launch, 0, 0);
            expect (engine.startSongRecordMask (3));
            r.run (512);
            engine.stopSongRecord();
            r.block (64);
            expect (engine.pollSongRecording (a) && engine.pollSongRecording (b));
            expect (a.take && b.take && a.loops.size() == 1 && b.loops.empty());
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a punched take starts at the punch-in song position, contains the input, and is aligned for latency");
        {
            Rig r;   // 48 kHz; the source is the clock ramp (sample at clock c has value c + 1)
            r.post (Command::Type::SetDeviceLatency, 0, 0, 37, 0.0, 53);   // 90 samples in all
            r.block (64);
            publish (r, {}, 1);
            r.engine->song().locate (5000);
            expect (r.engine->startSongRecord (0));
            expect (! r.engine->startSongRecord (0), "one take at a time");
            r.block (64);
            const auto c0 = r.clock - 64;   // the clock at the block that took the punch-in
            expect (r.engine->songRecordStatus().active);
            expectEquals (r.engine->songRecordStatus().start, (int64_t) 5000);
            for (int i = 0; i < 40; ++i)
                r.block (64);
            expect (r.engine->song().isPlaying(), "the song runs while it records");
            const auto punchOut = r.engine->song().position();
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 10 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (64);
            expect (rec.take != nullptr);
            if (rec.take != nullptr)
            {
                expectEquals (rec.songTrack, 0);
                expectEquals (rec.start, (int64_t) 5000);
                expect (rec.end == SongRecordEnd::Punched);
                expectEquals (rec.take->numChannels(), 1);
                expectEquals (rec.take->length(), punchOut - 5000);
                int wrong = 0;
                // take sample j = input that arrived at song position 5000 + j + 90
                for (int64_t j = 0; j < rec.take->length(); ++j)
                    if (rec.take->channels[0][(size_t) j] != (float) (c0 + j + 90 + 1))
                        ++wrong;
                expectEquals (wrong, 0);
            }
            expect (! r.engine->songRecordStatus().active && ! r.engine->songRecordStatus().requested);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("a stereo input records two channels; the take plays back on its track as recorded");
        {
            Rig r;
            r.source = [] (int64_t clock, int ch) { return ch == 0 ? 0.5f : -0.25f + 0.0f * (float) clock; };
            publish (r, {}, 1);
            auto& tp = r.engine->songTrackParams (0);
            tp.inputChannel.store (0);
            tp.stereoInput.store (true);
            tp.monitor.store (false);
            for (int t = 0; t < 4; ++t)
                r.engine->trackParams (t).monitor.store (false);   // a LOOPER track would monitor the same input
            expect (r.engine->startSongRecord (0));
            r.run (6400);
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 10 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (64);
            expect (rec.take != nullptr && rec.take->numChannels() == 2);
            if (rec.take != nullptr && rec.take->numChannels() == 2)
            {
                expect (rec.take->length() > 6000);
                expectEquals (rec.take->channels[0][100], 0.5f);
                expectEquals (rec.take->channels[1][100], -0.25f);

                SongItem item;
                item.id = 1;
                item.track = 0;
                item.start = 0;
                item.length = rec.take->length();
                item.take = rec.take;
                publish (r, { item }, 1);
                r.engine->song().locate (0);
                r.engine->song().play();
                r.run (2048);
                r.block (256);
                expectWithinAbsoluteError (r.out[0][100], 0.5f, 0.003f);
                expectWithinAbsoluteError (r.out[1][100], -0.25f, 0.003f);
            }
        }

        beginTest ("a take across several chunks joins seamlessly, and the peaks follow it");
        {
            Rig r (8000.0, 5.0, 0, 1);   // 10 s chunks are 80000 samples here
            r.sizes = { 512 };
            publish (r, {}, 1);
            r.engine->songTrackParams (0).monitor.store (false);
            expectEquals (r.engine->songRecordChunkSamples(), 80000);
            expect (r.engine->startSongRecord (0));
            r.block (512);
            const auto c0 = r.clock - 512;
            r.run (8000 * 26);   // 26 s: two full chunks and a partial one
            r.engine->stopSongRecord();
            SongRecording rec;
            for (int i = 0; i < 10 && ! r.engine->pollSongRecording (rec); ++i)
                r.block (512);
            expect (rec.take != nullptr);
            if (rec.take != nullptr)
            {
                const auto length = rec.take->length();
                expect (length > 8000 * 26 && length < 8000 * 26 + 1024);
                int broken = 0;
                for (int64_t j = 0; j < length; ++j)
                    if (rec.take->channels[0][(size_t) j] != (float) (c0 + j + 1))   // no latency set
                        ++broken;
                expectEquals (broken, 0);
            }
            const auto& peaks = r.engine->songRecordPeaks();
            const auto bin = r.engine->songRecordPeakBinSamples();
            expectEquals (bin, 400);
            expect (rec.take != nullptr && (int64_t) peaks.size() == (rec.take->length() + bin - 1) / bin);
            bool rising = ! peaks.empty() && peaks.front() > 0.0f;
            for (size_t i = 1; i < peaks.size(); ++i)
                rising = rising && peaks[i] > peaks[i - 1];
            expect (rising, "the ramp's peak grows bin by bin");
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("running out of free chunks stops the take cleanly and reports it");
        {
            Rig r (8000.0, 5.0, 0, 1);
            r.sizes = { 512 };
            r.autoService = false;   // the message thread stalls: no chunk comes back
            publish (r, {}, 1);
            r.engine->songTrackParams (0).monitor.store (false);
            expect (r.engine->startSongRecord (0));
            r.run (8000 * 80);   // more than the six free chunks hold
            expect (! r.engine->songRecordStatus().active, "the take stopped by itself");
            r.engine->serviceSongRecorder();
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec));
            expect (rec.end == SongRecordEnd::Starved);
            expect (rec.take != nullptr);
            if (rec.take != nullptr)
            {
                expectEquals (rec.take->length(), (int64_t) 6 * 80000);
                int broken = 0;
                for (int64_t j = 1; j < rec.take->length(); ++j)
                    if (rec.take->channels[0][(size_t) j] != rec.take->channels[0][(size_t) j - 1] + 1.0f)
                        ++broken;
                expectEquals (broken, 0);
            }
            // the engine goes on and can record again
            r.autoService = true;
            r.run (512);
            expect (r.engine->startSongRecord (0));
            r.run (8000);
            r.engine->stopSongRecord();
            r.run (1024);
            expect (r.engine->pollSongRecording (rec) && rec.end == SongRecordEnd::Punched && rec.take != nullptr);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("stopping or relocating the song ends the take where it stands");
        {
            Rig r;
            publish (r, {}, 1);
            r.engine->songTrackParams (0).monitor.store (false);
            expect (r.engine->startSongRecord (0));
            r.run (9600);
            r.engine->song().stop();
            r.run (2048);
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec));
            expect (rec.end == SongRecordEnd::TransportStopped || rec.end == SongRecordEnd::Punched);
            expect (rec.take != nullptr && rec.take->length() > 9000 && rec.take->length() <= 9600 + 512);

            expect (r.engine->startSongRecord (0));
            r.run (4800);
            r.engine->song().locate (200000);
            r.run (2048);
            expect (r.engine->pollSongRecording (rec));
            expect (rec.end == SongRecordEnd::Located);
            expect (rec.take != nullptr && rec.take->length() > 4000 && rec.take->length() <= 4800 + 512);

            // a take on a strip that does not exist is refused
            expect (! r.engine->startSongRecord (5));
        }

        beginTest ("recording past the last item keeps the song playing; punching out lets it stop at its end");
        {
            Rig r;
            publish (r, { constItem (1, 0, 0, 2000, 0.1f) }, 1);
            r.engine->songTrackParams (0).monitor.store (false);
            r.engine->song().locate (0);
            expect (r.engine->startSongRecord (0));
            r.run (12000);
            expect (r.engine->song().isPlaying() && r.engine->songRecordStatus().active);
            r.engine->stopSongRecord();
            r.run (2048);
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec) && rec.take != nullptr);
            expect (! r.engine->song().isPlaying(), "after the punch-out the song stops at its end");
        }

        beginTest ("playing, monitoring and recording through song chains allocate nothing on the audio thread");
        {
            Rig r;
            publish (r, { constItem (1, 0, 0, 96000, 0.2f), constItem (2, 1, 1000, 96000, 0.1f) }, 2);
            r.engine->setSongTrackChain (0, gainStack (3.0f));
            r.engine->setSongTrackChain (1, gainStack (-3.0f));
            r.engine->setAppMode (AppMode::Song);
            r.engine->setSelectedSongTrack (1);
            r.engine->song().locate (0);
            r.engine->song().play();
            expect (r.engine->startSongRecord (1));
            r.run (48000);
            r.engine->setSelectedSongTrack (0);   // the monitor owner moves while recording
            r.run (24000);
            r.engine->stopSongRecord();
            r.run (4096);
            SongRecording rec;
            expect (r.engine->pollSongRecording (rec) && rec.take != nullptr);
            expectEquals (r.callbackAllocations, 0LL);
            r.engine->song().collectGarbage();
        }
    }
};

static SongTrackTest songTrackTest;
} // namespace
