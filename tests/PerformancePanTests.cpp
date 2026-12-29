// An instrument's performance pan (TrackParams::playPan): part of what it plays, each scene's own,
// saved with the instrument, turned by the keyboard's Pan knob.

#include "TestRig.h"
#include "engine/MixerFx.h"
#include "instruments/KeyboardLayouts.h"
#include "model/FaderRest.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"
#include "model/ProjectState.h"
#include "model/SceneState.h"

#include <juce_core/juce_core.h>

#include <cmath>

namespace
{
using namespace lmtest;

int preset (const char* id) { return InstrumentPresets::indexOf (id); }

/** Three tracks, silent inputs, the model beside the engine. */
struct Stage
{
    Stage() : r (48000.0, 20.0, 0, 3)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        settle();
    }
    Engine& e() { return *r.engine; }
    void settle()
    {
        r.run (512);
        SceneStates::follow (e(), info);
    }
    void choose (int track, const char* id)
    {
        InstrumentTracks::chooseSlot (e(), info, track, preset (id));
        settle();
    }
    void select (int track)
    {
        r.post (Command::Type::Select, track, 0);
        settle();
    }
    void launch (int scene)
    {
        std::vector<float> data (4800, 0.0f);
        const float* ptrs[] { data.data() };
        if (r.state (2, scene) == ClipState::Empty)
            e().installClip (2, scene, ptrs, 1, 4800, 0.0, 1, nullptr, true);
        settle();
        r.post (Command::Type::LaunchScene, 0, scene);
        r.run (9600);
        settle();
    }
    Rig r;
    ProjectInfo info;
};
} // namespace

//==============================================================================
class PerformancePanTest : public juce::UnitTest
{
public:
    PerformancePanTest() : juce::UnitTest ("PerformancePan", "LoopMind") {}

    void runTest() override
    {
        beginTest ("each side keeps its level up to the centre and falls to nothing; the centre changes nothing");
        {
            for (const float pan : { -1.0f, -0.5f, -0.02f, 0.0f, 0.02f, 0.25f, 1.0f })
            {
                Rig r;
                r.source = [] (int64_t, int) { return 0.0f; };
                r.engine->trackParams (0).monitor.store (true);
                r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.3f));
                r.engine->setPlayPan (0, pan);
                r.run (48000);
                expectWithinAbsoluteError (r.out[0][0], 0.3f * std::min (1.0f, 1.0f - pan), 1.0e-4f);
                expectWithinAbsoluteError (r.out[1][0], 0.3f * std::min (1.0f, 1.0f + pan), 1.0e-4f);
                expectEquals (r.callbackAllocations, 0LL);
            }
            expectEquals (Engine::snapPlayPan (0.011f), 0.0f, "a knob's steps beside the centre are the centre");
            expectEquals (Engine::snapPlayPan (-0.008f), 0.0f);
            expectEquals (Engine::snapPlayPan (0.0236f), 0.0236f);
            const auto take = [] (bool turned)
            {
                Rig r;
                r.source = [] (int64_t, int) { return 0.0f; };
                r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
                r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> ([] (int64_t n) { return 0.3f * std::sin (0.013f * (float) n); }));
                if (turned)
                    r.engine->setPlayPan (0, 0.008f);
                r.run (4800);
                r.cycle (0, 0);
                r.run (9600);
                r.cycle (0, 0);
                r.run (19200);
                return r.copyClip (0, 0, 0) == r.copyClip (0, 0, 1) ? r.copyClip (0, 0, 0) : std::vector<float>();
            };
            const auto a = take (false), b = take (true);
            expect (! a.empty() && a == b, "bit for bit");
        }

        beginTest ("turned while it sounds, it moves without a step; the mixer's pan is another");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.engine->trackParams (0).monitor.store (true);
            r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.3f));
            r.run (4800);
            float step = 0.0f, last = r.out[1][(size_t) r.lastBlock - 1];
            r.onBlock = [&] (int n)
            {
                for (int i = 0; i < n; ++i)
                    step = std::max (step, std::abs (r.out[1][(size_t) i] - std::exchange (last, r.out[1][(size_t) i])));
            };
            r.engine->setPlayPan (0, -1.0f);
            r.run (9600);
            expectLessThan (std::abs (last), 1.0e-4f);
            r.engine->setPlayPan (0, 1.0f);
            r.run (9600);
            expectWithinAbsoluteError (last, 0.3f, 1.0e-3f);
            expectLessThan (step, 0.01f);
            expectEquals (r.engine->trackParams (0).pan.load(), 0.0f);
        }

        beginTest ("each scene has its own; another sound keeps it, no instrument has none");
        {
            Stage s;
            s.choose (0, "grand");
            SceneStates::spread (s.e(), s.info, 0);
            s.e().setPlayPan (0, 0.5f);
            s.launch (1);
            expectEquals (s.e().playPan (0, 1), 0.0f);
            s.e().setPlayPan (0, -0.25f);
            s.launch (0);
            expectEquals (s.e().trackParams (0).playPan.load(), 0.5f);
            s.launch (1);
            expectEquals (s.e().trackParams (0).playPan.load(), -0.25f);
            s.choose (0, "organ-jazz");
            expectEquals (s.e().playPan (0, 1), -0.25f, "another preset");
            InstrumentTracks::chooseSlot (s.e(), s.info, 0, InstrumentTracks::kNoInstrument);
            s.settle();
            expectEquals (s.e().playPan (0, 1), 0.0f, "taken out");
            expectEquals (s.e().playPan (0, 0), 0.5f, "here only");
            InstrumentTracks::clearInstrument (s.e(), 0);
            expectEquals (s.e().playPan (0, 0), 0.0f);
        }

        beginTest ("it is saved with the instrument, in every scene; a project without it opens at the centre");
        {
            Stage s;
            s.choose (0, "grand");
            SceneStates::spread (s.e(), s.info, 0);
            s.e().trackParams (0).pan.store (0.3f);
            expect (! InstrumentTracks::toVar (s.e(), s.info, 0).hasProperty ("pan"), "nothing written at the centre");
            s.e().setPlayPan (0, 0.5f);
            s.launch (1);
            s.e().setPlayPan (0, -0.25f);
            const auto folder = juce::File::createTempFile ("-performance-pan");
            juce::String error;
            expect (ProjectIO::save (s.e(), s.info, folder, error), error);
            Stage o;
            expect (ProjectIO::load (o.e(), o.info, folder, error), error);
            o.settle();
            expectWithinAbsoluteError (o.e().playPan (0, 0), 0.5f, 1.0e-6f);
            expectWithinAbsoluteError (o.e().playPan (0, 1), -0.25f, 1.0e-6f);
            expectWithinAbsoluteError (o.e().trackParams (0).pan.load(), 0.3f, 1.0e-6f, "the mixer's stays the mixer's");
            auto v = InstrumentTracks::toVar (o.e(), o.info, 0);
            v.getDynamicObject()->removeProperty ("pan");
            InstrumentTracks::fromVar (o.e(), o.info, 0, v);
            expectEquals (o.e().playPan (0, o.e().stateScene()), 0.0f);
            expect (folder.deleteRecursively());
        }

        beginTest ("the keyboard's Pan knob turns the selected instrument, else the one the keys play, else the selected track's loops");
        {
            Stage s;
            auto& hub = s.e().keyboardHub();
            constexpr int kControl = 0, kCc = 30;
            KeyControlConfig pan;
            pan.target = KeyTarget::SelectedTrackPan;
            pan.binding = { KeyBinding::Type::CC, 0, kCc };
            hub.setControl (kControl, pan);
            const auto turn = [&] (int to)
            {
                // (from both ends: a knob takes over once it has passed the value)
                for (const int v : { 0, 127, to })
                {
                    const uint8_t m[3] { 0xb0, kCc, (uint8_t) v };
                    s.e().pushKeyboardMidi (7, m, 3);
                    s.r.run (64);
                }
            };
            const auto knob = [&] { return s.e().getKeyTargetValue (KeyTarget::SelectedTrackPan, 0); };
            const auto mixer = [&] (int t) { return s.e().trackParams (t).pan.load(); };
            const auto play = [&] (int t) { return s.e().playPan (t, 0); };

            s.select (0);
            turn (127);
            expectWithinAbsoluteError (mixer (0), 1.0f, 1.0e-6f, "no instrument anywhere");
            s.e().trackParams (0).pan.store (0.0f);

            s.choose (0, "grand");
            s.select (0);
            turn (0);
            expectWithinAbsoluteError (play (0), -1.0f, 1.0e-6f);
            expectEquals (mixer (0), 0.0f);
            expectWithinAbsoluteError (knob(), 0.0f, 1.0e-6f);
            turn (64);
            expectEquals (play (0), 0.0f, "its middle is the centre");

            s.select (1);   // an audio track: the keys still play the grand
            turn (127);
            expectWithinAbsoluteError (play (0), 1.0f, 1.0e-6f);
            expectEquals (mixer (1), 0.0f);
            expectWithinAbsoluteError (knob(), 1.0f, 1.0e-6f);

            s.e().setAppMode (AppMode::Song);
            s.settle();
            s.select (0);
            turn (127);
            expectWithinAbsoluteError (mixer (0), 1.0f, 1.0e-6f, "in Multitrack as before");
            expectEquals (juce::String (keyTargetId (KeyTarget::SelectedTrackPan)), juce::String ("selectedTrackPan"));
            expectEquals (s.r.callbackAllocations, 0LL);
        }

        beginTest ("one sweep is one undo step, and an undo turns it back");
        {
            Stage s;
            s.choose (0, "grand");
            ProjectHistory history;
            FaderRest rest;
            juce::String error;
            double now = 1000.0;
            uint64_t kept = 0;
            int steps = 0;
            const auto tick = [&]
            {
                // (as the window's timer does it)
                const auto faders = faderFingerprint (s.e());
                const bool resting = rest.resting (faders, now);
                now += 33.0;
                if ((steps > 0 && ! resting) || (steps > 0 && faders == kept))
                    return;
                expect (history.push (s.e(), s.info, error), error);
                kept = faders;
                ++steps;
            };
            tick();
            expectEquals (steps, 1);
            for (int i = 1; i <= 30; ++i)
            {
                s.e().setPlayPan (0, 0.02f * (float) i);
                tick();
            }
            expectEquals (steps, 1, "not while it turns");
            for (int i = 0; i < 20; ++i)
                tick();
            expectEquals (steps, 2);
            for (const int what : { 0, 1 })
            {
                auto& fader = what == 0 ? s.e().trackParams (1).pan : s.e().trackParams (1).volume;
                for (int i = 1; i <= 10; ++i)
                {
                    fader.store (0.05f * (float) i);
                    tick();
                }
                for (int i = 0; i < 20; ++i)
                    tick();
                expectEquals (steps, 3 + what, "the mixer's faders too");
            }
            for (int i = 0; i < 3; ++i)
                expect (history.step (false, s.e(), s.info, error), error);
            s.settle();
            expectEquals (s.e().playPan (0, 0), 0.0f);
            expect (history.step (true, s.e(), s.info, error), error);
            s.settle();
            expectWithinAbsoluteError (s.e().playPan (0, 0), 0.6f, 1.0e-6f);
        }
    }
};

static PerformancePanTest performancePanTest;
