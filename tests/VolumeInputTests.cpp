#include "TestRig.h"
#include "engine/VolumeLaw.h"
#include "model/AppSettings.h"
#include "model/MetronomeRouteEdit.h"
#include "model/Project.h"

using namespace lm;
using namespace lmtest;

namespace
{
float dB (float gain) { return 20.0f * std::log10 (gain); }

void pushCC (Engine& engine, int cc, int value)
{
    const uint8_t message[3] { 0xB0, (uint8_t) cc, (uint8_t) value };
    engine.pushMidi (message, 3);
}

juce::File tempFolder (const juce::String& prefix)
{
    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (prefix + juce::Uuid().toString());
}
} // namespace

/** Track volume headroom (0 dB in the middle of the fader, +12 dB at the top), the
    remembered input choice for new tracks, and the metronome destination edits. */
class TrackVolumeAndInputTests : public juce::UnitTest
{
public:
    TrackVolumeAndInputTests() : juce::UnitTest ("TrackVolumeAndInput", "LoopMind") {}

    void runTest() override
    {
        beginTest ("fader law: middle is 0 dB, top is +12 dB, bottom is silence");
        {
            expectWithinAbsoluteError (VolumeLaw::faderToGain (0.5), 1.0f, 1.0e-6f);
            expectWithinAbsoluteError (dB (VolumeLaw::faderToGain (1.0)), 12.0f, 0.01f);
            expectEquals (VolumeLaw::faderToGain (0.0), 0.0f);
            expectWithinAbsoluteError (dB (VolumeLaw::faderToGain (0.75)), 6.0f, 0.01f);
            expectWithinAbsoluteError (dB (VolumeLaw::faderToGain (0.25)), -12.04f, 0.05f);
            expectWithinAbsoluteError (VolumeLaw::gainToFader (1.0f), 0.5, 1.0e-9);
            expectWithinAbsoluteError (VolumeLaw::gainToFader (VolumeLaw::kMaxTrackGain), 1.0, 1.0e-6);
            expectEquals (VolumeLaw::gainToFader (0.0f), 0.0);
            expectEquals (VolumeLaw::gainToFader (100.0f), 1.0);   // clamped to +12 dB
            float previous = -1.0f;
            bool monotonic = true, roundTrips = true;
            for (int i = 0; i <= 1000; ++i)
            {
                const auto position = i / 1000.0;
                const auto gain = VolumeLaw::faderToGain (position);
                monotonic = monotonic && gain > previous;
                roundTrips = roundTrips && std::abs (VolumeLaw::gainToFader (gain) - position) < 1.0e-5;
                previous = gain;
            }
            expect (monotonic);
            expect (roundTrips);
            expectEquals (VolumeLaw::clampTrackGain (std::numeric_limits<float>::quiet_NaN()), 0.0f);
        }

        beginTest ("old projects keep their track gains (same audible level; unity is the middle of the fader)");
        {
            const auto folder = tempFolder ("LoopMindVolume_");
            folder.createDirectory();
            const auto json = R"({
                "format": "LoopMind", "version": 1, "sampleRate": 48000.0,
                "numTracks": 4, "numScenes": 4, "bpm": 100.0, "mode": "free",
                "tracks": [ { "name": "Full", "volume": 1.0 }, { "name": "Quiet", "volume": 0.25 },
                            { "name": "Old max", "volume": 2.0 }, { "name": "Corrupt", "volume": 50.0 } ],
                "clips": []
            })";
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (json));

            Rig r;
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (64);
            r.run (64);   // (a save waits for the engine to take the load in: two blocks)
            expectEquals (r.engine->trackParams (0).volume.load(), 1.0f);
            expectEquals (r.engine->trackParams (1).volume.load(), 0.25f);
            expectEquals (r.engine->trackParams (2).volume.load(), 2.0f);
            expectEquals (r.engine->trackParams (3).volume.load(), VolumeLaw::kMaxTrackGain);
            expectWithinAbsoluteError (VolumeLaw::gainToFader (1.0f), 0.5, 1.0e-9);   // full = the middle now
            expectWithinAbsoluteError (VolumeLaw::gainToFader (0.25f), 0.25, 1.0e-6);

            // a track boosted above unity saves and reloads exactly
            r.engine->trackParams (1).volume.store (VolumeLaw::faderToGain (0.9));
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            Rig again;
            ProjectInfo reloaded;
            expect (ProjectIO::load (*again.engine, reloaded, folder, error), error);
            again.run (64);
            expectEquals (again.engine->trackParams (1).volume.load(), VolumeLaw::faderToGain (0.9));
            expectEquals (again.engine->trackParams (0).volume.load(), 1.0f);
            folder.deleteRecursively();
        }

        beginTest ("a boosted track is louder, smoothly; the volume pedal never boosts");
        {
            Rig r (48000, 0.1);
            r.source = [] (int64_t, int) { return 0.0f; };
            for (int t = 0; t < kMaxTracks; ++t)
                r.engine->trackParams (t).monitor.store (false);
            std::array<float, 512> loop;
            loop.fill (0.1f);
            const float* samples[] { loop.data() };
            expect (r.engine->installClip (0, 0, samples, 1, (int64_t) loop.size()));
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.post (Command::Type::Launch, 0, 0);
            r.run (16000);
            expectWithinAbsoluteError (r.out[0][0], 0.1f, 1.0e-6f);

            r.engine->trackParams (0).volume.store (VolumeLaw::faderToGain (1.0));
            float maxStep = 0.0f, previous = r.out[0][(size_t) r.lastBlock - 1];
            r.onBlock = [&] (int n)
            {
                for (int i = 0; i < n; ++i)
                {
                    maxStep = std::max (maxStep, std::abs (r.out[0][(size_t) i] - previous));
                    previous = r.out[0][(size_t) i];
                }
            };
            r.run (16000);
            r.onBlock = nullptr;
            expectWithinAbsoluteError (r.out[0][0], 0.1f * VolumeLaw::kMaxTrackGain, 1.0e-5f);
            expect (maxStep < 0.005f, "zipper step " + juce::String (maxStep));

            auto& m = r.engine->mapping();
            const auto pedal = m.prepareEntry (Target::continuous (Continuous::SelectedTrackVolume), BoardSlot::ExpressionPedal);
            auto entry = m.getEntry (pedal);
            entry.valid = true;
            entry.binding = { MidiBinding::Type::CC, 1, 7, TriggerMode::AnyChange };
            m.setEntry (pedal, entry);
            pushCC (*r.engine, 7, 127);   // toe down
            r.block (64);
            expectEquals (r.engine->trackParams (0).volume.load(), 1.0f);   // unity, not +12 dB
            pushCC (*r.engine, 7, 64);
            r.block (64);
            const auto middle = r.engine->trackParams (0).volume.load();
            expect (middle > 0.2f && middle < 0.3f);
            pushCC (*r.engine, 7, 0);     // heel: silent
            r.block (64);
            expectEquals (r.engine->trackParams (0).volume.load(), 0.0f);
            for (int value = 0; value <= 1000; ++value)
                if (VolumeLaw::pedalToGain ((float) value / 1000.0f) > 1.0f)
                    expect (false, "pedal boosts at " + juce::String (value));
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("new tracks start on the board input, whatever input unused tracks were left on; a duplicate keeps its source's");
        {
            Rig r (48000, 0.1, 0, 1);
            const TrackInput remembered { 2, false };
            r.engine->setBoardInput ({ 1, true });
            ProjectIO::setNewTrackInput (*r.engine, 1, remembered);
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 0);   // in use: untouched
            expectEquals (r.engine->trackParams (1).inputChannel.load(), 2);
            expect (r.engine->postAction (Action::AddTrack));                   // + Track
            r.block (32);
            expectEquals (r.engine->transport().numTracks.load(), 2);
            expectEquals (r.engine->trackParams (1).inputChannel.load(), 1);
            expect (r.engine->trackParams (1).stereoInput.load());
            expect (r.engine->postAction (Action::CycleTrack4));                // the board's D adds track 4, not 3
            r.block (32);
            expect (r.engine->trackSlots() == TrackSlots { 2, 0 }.with (3));
            const auto onBoard = [&] (int t) { return r.engine->trackParams (t).inputChannel.load() == 1 && r.engine->trackParams (t).stereoInput.load(); };
            expect (onBoard (3));
            expectEquals (r.engine->trackParams (2).inputChannel.load(), 2, "slot 3 is not in use: nothing touched it");
            expect (r.engine->postAction (Action::AddTrack));                   // the lowest unused slot: 3
            r.block (32);
            expect (r.engine->trackSlots() == TrackSlots { 4, 0 } && onBoard (2));
            r.post (Command::Type::SetGridSize, 2, kDefaultSceneCount);
            r.block (32);

            r.engine->trackParams (0).inputChannel.store (5);
            ProjectInfo info;
            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (*r.engine, info, 0, created, error), error);
            r.block (32);
            expectEquals (r.engine->trackParams (created).inputChannel.load(), 5);

            // the app-open / new project: track 1 too
            ProjectIO::resetMixer (*r.engine, { 3, true });
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 3);
            expect (r.engine->trackParams (0).stereoInput.load());
            expectEquals (r.engine->trackParams (kMaxTracks - 1).inputChannel.load(), 3);
            ProjectIO::resetMixer (*r.engine);
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 0);
        }

        beginTest ("an opened project keeps its inputs; the tracks beyond them wait on its board input, not the remembered one");
        {
            const auto folder = tempFolder ("LoopMindInputs_");
            folder.createDirectory();
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (R"({
                "format": "LoopMind", "version": 1, "sampleRate": 48000.0, "numTracks": 1, "numScenes": 4,
                "tracks": [ { "name": "Gtr", "inputChannel": 1 } ], "clips": [] })"));
            Rig r;
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error, { 2, false }), error);
            r.run (64);
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 1);
            expect (r.engine->boardInput() == TrackInput { 1, false });   // (migrated from track 1)
            expectEquals (r.engine->trackParams (1).inputChannel.load(), 1);
            folder.deleteRecursively();
        }

        beginTest ("the remembered input survives an app restart in settings.json");
        {
            const auto folder = tempFolder ("LoopMindSettings_");
            const auto file = folder.getChildFile ("settings.json");
            AppSettings s;
            expect (! s.lastTrackInput.has_value());
            s.lastTrackInput = TrackInput { 2, true };
            expect (s.save (file));
            AppSettings reloaded;
            expect (reloaded.load (file));
            expect (reloaded.lastTrackInput.has_value() && *reloaded.lastTrackInput == TrackInput { 2, true });

            AppSettings none;
            none.save (file);
            AppSettings empty;
            expect (empty.load (file));
            expect (! empty.lastTrackInput.has_value());

            expect (file.replaceWithText (R"({"lastTrackInput":{"channel":63,"stereo":true}})"));
            AppSettings invalid;
            expect (invalid.load (file));
            expect (! invalid.lastTrackInput.has_value());   // pair 64/65 does not exist
            folder.deleteRecursively();
        }

        beginTest ("a remembered input missing on this device falls back to the live track's, then the first input");
        {
            AppSettings s;
            const auto fourInputs = [] (TrackInput input) { return input.channel + (input.stereo ? 1 : 0) < 4; };
            expect (s.newTrackInput ({ 1, false }, fourInputs) == TrackInput { 1, false });   // nothing remembered
            s.lastTrackInput = TrackInput { 2, false };
            expect (s.newTrackInput ({ 1, false }, fourInputs) == TrackInput { 2, false });
            s.lastTrackInput = TrackInput { 3, true };       // In 4/5 on a four-input device
            expect (s.newTrackInput ({ 1, false }, fourInputs) == TrackInput { 1, false });
            s.lastTrackInput = TrackInput { 9, false };
            expect (s.newTrackInput ({ 7, false }, fourInputs) == TrackInput { 0, false });
            expect (s.newTrackInput ({ -1, false }, {}) == TrackInput { 9, false });   // no device check
        }

        beginTest ("a new track never defaults to a disabled input: the first enabled one");
        {
            AppSettings s;
            // a 10-input interface with inputs 1/2 disabled
            const auto enabled = [] (TrackInput input) { return input.channel >= 2 && input.channel + (input.stereo ? 1 : 0) < 10; };
            expect (s.newTrackInput ({ 0, false }, enabled) == TrackInput { 2, false });   // the live track's In 1 is off
            s.lastTrackInput = TrackInput { 0, true };                                     // remembered In 1/2: off now
            expect (s.newTrackInput ({ 1, false }, enabled) == TrackInput { 2, false });
            s.lastTrackInput = TrackInput { 2, false };                                    // remembered In 3 wins
            expect (s.newTrackInput ({ 5, false }, enabled) == TrackInput { 2, false });
        }

        beginTest ("the remembered input reaches track 1 and new tracks when the device opens after startup");
        {
            Rig r (48000.0, 20.0, 0, 4);
            std::vector<float> audio (1000, 0.1f);
            const float* ptrs[] { audio.data() };
            expect (r.engine->installClip (1, 0, ptrs, 1, 1000));   // track 2 already holds a loop
            r.engine->trackParams (1).inputChannel.store (1);
            r.run (64);
            AppSettings s;
            s.lastTrackInput = TrackInput { 2, false };   // In 3
            // startup: no device yet, every track still on In 1
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 0);

            // the interface opens late, In 3 enabled: the app-open project's fresh tracks follow
            const auto enabled = [] (TrackInput input) { return input.channel + (input.stereo ? 1 : 0) < 10; };
            ProjectIO::applyDeviceTrackInput (*r.engine, s.newTrackInput ({ 0, false }, enabled), true);
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 2);   // track 1
            expectEquals (r.engine->trackParams (1).inputChannel.load(), 1);   // has a loop: keeps its input
            expectEquals (r.engine->trackParams (2).inputChannel.load(), 2);
            expectEquals (r.engine->trackParams (7).inputChannel.load(), 2);   // added later

            // once an input was picked in a selector, a device change moves only unused tracks, onto
            // the board input (In 3, which the fresh tracks took above), not the remembered one
            expect (r.engine->boardInput() == TrackInput { 2, false });
            r.engine->trackParams (0).inputChannel.store (5);
            ProjectIO::applyDeviceTrackInput (*r.engine, { 3, false }, false);
            expectEquals (r.engine->trackParams (0).inputChannel.load(), 5);
            expectEquals (r.engine->trackParams (2).inputChannel.load(), 2);
            expectEquals (r.engine->trackParams (6).inputChannel.load(), 2);
        }

        beginTest ("a click destination picked in the panel is not put back by the refresh, and persists per device");
        {
            MetronomeRouteRow row;
            const MetronomeRoute old { 0, 2, 0.0f, true }, picked { 2, 2, -3.0f, true };
            expect (row.refresh (old, 10));
            row.posted (picked, 10);
            // the engine has not applied it yet (same block, or the device is stopped)
            expect (! row.refresh (old, 10));
            expect (! row.refresh (old, 11));
            expect (sameMetronomeRoute (row.shown, picked));
            // ...then it reports the new route
            expect (row.refresh (picked, 12));
            expect (sameMetronomeRoute (row.shown, picked));
            // a later change made elsewhere (device switch, another panel) is shown again
            expect (row.refresh (old, 40));
            expect (sameMetronomeRoute (row.shown, old));

            const auto folder = tempFolder ("LoopMindClick_");
            const auto file = folder.getChildFile ("settings.json");
            AppSettings s;
            s.selectMetronomeRoutes ("ASIO:Focusrite USB ASIO", defaultMetronomeRoutes());
            s.setMetronomeRoute (0, picked);
            expect (s.save (file));
            AppSettings restarted;
            expect (restarted.load (file));
            expect (! restarted.selectMetronomeRoutes ("ASIO:Focusrite USB ASIO", defaultMetronomeRoutes()));
            expect (sameMetronomeRoute (restarted.metronomeRoutes[0], picked));
            // a fallback device at start-up, then the interface again
            expect (restarted.selectMetronomeRoutes ("Windows Audio:Speakers", defaultMetronomeRoutes()));
            expect (restarted.save (file));
            AppSettings third;
            expect (third.load (file));
            expect (third.selectMetronomeRoutes ("ASIO:Focusrite USB ASIO", defaultMetronomeRoutes()));
            expect (sameMetronomeRoute (third.metronomeRoutes[0], picked));
            folder.deleteRecursively();
        }
    }
};

static TrackVolumeAndInputTests trackVolumeAndInputTests;
