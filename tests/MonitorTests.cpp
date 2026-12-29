// Live monitoring: one monitoring track per input, a monitored instrument as loud as the guitar and
// under its track fader, and the master volume (transport OUT slider, mixer strip, fader 9).

#include "TestRig.h"
#include "ToneRig.h"
#include "engine/VolumeLaw.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"

#include <juce_core/juce_core.h>

#include <cmath>
#include "instruments/Instrument.h"
#include "instruments/KeyboardLayouts.h"
#include "model/SceneMerge.h"

namespace
{
using namespace lmtest;

float dB (double v) { return (float) (20.0 * std::log10 (std::max (1.0e-9, v))); }

/** The app's own balance: the output headroom and the live monitor lift it ships with. */
const float kAppHeadroomDb = EngineConfig {}.outputHeadroomDb, kAppLiftDb = EngineConfig {}.liveMonitorLiftDb;

struct Levels
{
    double guitar = 0.0, keys = 0.0, keysAtFaderPlus6 = 0.0;   // RMS of the stereo output, linear
};

/** The loudest stretch of what the outputs make next: the RMS of both channels over the loudest
    400 ms window (stepping by 100 ms) within `samples`. A struck note and a strummed chord both
    decay, so the average over a long window says little about how loud they are heard. */
double gPeak = 0.0;
double loudestRms (Rig& r, int64_t samples)
{
    gPeak = 0.0;
    constexpr int kWindow = 19200, kStep = 4800;
    std::vector<double> power;   // per step: the sum of squares of both channels
    int64_t done = 0;
    double acc = 0.0;
    int inStep = 0;
    while (done < samples)
    {
        const auto n = (int) std::min<int64_t> (64, samples - done);
        r.block (n);
        for (int i = 0; i < n; ++i)
        {
            gPeak = std::max ({ gPeak, (double) std::abs (r.out[0][(size_t) i]), (double) std::abs (r.out[1][(size_t) i]) });
            acc += (double) r.out[0][(size_t) i] * r.out[0][(size_t) i] + (double) r.out[1][(size_t) i] * r.out[1][(size_t) i];
            if (++inStep == kStep)
            {
                power.push_back (acc);
                acc = 0.0;
                inStep = 0;
            }
        }
        done += n;
    }
    double best = 0.0;
    const auto steps = kWindow / kStep;
    for (size_t i = 0; i + (size_t) steps <= power.size(); ++i)
    {
        double sum = 0.0;
        for (int k = 0; k < steps; ++k)
            sum += power[i + (size_t) k];
        best = std::max (best, sum);
    }
    return std::sqrt (best / (2.0 * kWindow));
}

/** A guitar track (the factory Clean sound, the app's first track) fed a DI at -12 dBFS peak:
    the loudest-window RMS of the monitored output. */
double guitarRms()
{
    const auto di = tonerig::diGuitar (48000.0, -12.0f);
    Rig r (48000.0, 20.0, 0, 4, true, true, kAppHeadroomDb, kAppLiftDb);
    ProjectInfo info;
    ProjectIO::installTrackChains (*r.engine, info);
    const auto& factory = FxPresets::factory();
    const auto clean = std::find_if (factory.begin(), factory.end(), [] (const FxPreset& p) { return p.name == "Clean"; });
    FxPresets::applyToInput (*r.engine, info, clean->stack);   // the looper's one chain, on the guitar's input
    r.source = [&di] (int64_t clock, int) { return clock < (int64_t) di.size() ? di[(size_t) clock] : 0.0f; };
    r.block (64);
    r.run (48000 * 6);   // the strummed chords follow
    return loudestRms (r, 48000 * 6);
}

/** A keys track on `preset`, monitored at `volume` (its track fader), playing a velocity-100 C major
    triad: the loudest-window RMS of the output. */
double keysRms (int preset, float volume = 1.0f, bool monitor = true)
{
    Rig r (48000.0, 20.0, 0, 4, true, true, kAppHeadroomDb, kAppLiftDb);
    ProjectInfo info;
    ProjectIO::installTrackChains (*r.engine, info);
    r.source = [] (int64_t, int) { return 0.0f; };
    int created = -1;
    juce::String error;
    InstrumentTracks::addInstrumentTrack (*r.engine, info, preset, created, error);
    r.block (64);
    r.post (Command::Type::Select, created, 0);
    r.engine->setTrackMonitor (created, monitor);
    r.engine->trackParams (created).volume.store (volume);
    r.run (4800);
    for (const auto note : { 60, 64, 67 })
    {
        const uint8_t on[3] { 0x90, (uint8_t) note, 100 };
        r.engine->pushKeyboardMidi (3, on, 3);
    }
    return loudestRms (r, 48000 * 3);
}
}

//==============================================================================
class MonitorLevelsTest : public juce::UnitTest
{
public:
    MonitorLevelsTest() : juce::UnitTest ("MonitorLevels", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a monitored keys track at its defaults sits near the monitored guitar");
        {
            const auto guitar = guitarRms();
            logMessage ("monitored guitar (Clean, DI -12 dBFS peak): loudest 400 ms RMS " + juce::String (dB (guitar), 1) + " dBFS");
            for (int i = 0; i < InstrumentPresets::count(); ++i)
            {
                const auto rms = keysRms (i);
                logMessage ("keys " + juce::String (InstrumentPresets::get (i).id) + ": " + juce::String (dB (rms), 1)
                            + " dBFS, peak " + juce::String (dB (gPeak), 1));
                expectLessThan (gPeak, 1.0, "peaks stay under full scale");
                if (InstrumentPresets::get (i).engine != InstrumentEngine::Pads)
                {
                    // Keep every melodic patch within a few dB of the reference.
                    const auto gap = dB (rms) - dB (guitar);
                    expect (gap > -4.0f && gap < 1.0f, InstrumentPresets::get (i).id + juce::String (" is ") + juce::String (gap, 1) + " dB from the guitar");
                }
            }
            const auto grand = keysRms (InstrumentPresets::defaultIndex());
            expect (dB (grand) - dB (guitar) > -2.0f, "the default Concert Grand is " + juce::String (dB (grand) - dB (guitar), 1) + " dB from the guitar");
        }

        beginTest ("the track fader turns a monitored instrument up (past 0 dB) and down");
        {
            const auto unity = keysRms (InstrumentPresets::defaultIndex(), 1.0f);
            const auto plus6 = keysRms (InstrumentPresets::defaultIndex(), VolumeLaw::faderToGain (0.75));
            const auto plus12 = keysRms (InstrumentPresets::defaultIndex(), VolumeLaw::kMaxTrackGain);
            const auto minus12 = keysRms (InstrumentPresets::defaultIndex(), VolumeLaw::faderToGain (0.25));
            const auto silent = keysRms (InstrumentPresets::defaultIndex(), 0.0f);
            logMessage ("Concert Grand at fader -12 / 0 / +6 / +12 dB: " + juce::String (dB (minus12), 1) + " / " + juce::String (dB (unity), 1)
                        + " / " + juce::String (dB (plus6), 1) + " / " + juce::String (dB (plus12), 1) + " dBFS");
            expectWithinAbsoluteError (dB (plus6) - dB (unity), 6.0f, 0.5f);
            // the output limiter rounds the piano's peaks off: +12 on the fader is still at least +10 dB, which already
            // puts the Concert Grand above the monitored guitar
            const auto lift12 = dB (plus12) - dB (unity);
            expect (lift12 > 10.0f && lift12 < 12.5f, "the fader's +12 dB gave " + juce::String (lift12, 1) + " dB");
            expectWithinAbsoluteError (dB (minus12) - dB (unity), -12.0f, 0.5f);
            expectLessThan (silent, 1.0e-3);
        }

        beginTest ("the guitar's live input is not scaled by its track fader (the IN slider is its level)");
        {
            const auto di = tonerig::diGuitar (48000.0, -12.0f);
            double level[2] {};
            int i = 0;
            for (const auto volume : { 1.0f, 0.25f })
            {
                Rig r (48000.0, 20.0, 0, 4, false, true, 0.0f, 0.0f);
                r.source = [&di] (int64_t clock, int) { return clock < (int64_t) di.size() ? di[(size_t) clock] : 0.0f; };
                r.engine->trackParams (0).volume.store (volume);
                r.run (48000);
                level[i++] = loudestRms (r, 48000 * 2);
            }
            expectWithinAbsoluteError (dB (level[0]), dB (level[1]), 0.1f);
        }
    }
};

static MonitorLevelsTest monitorLevelsTest;

//==============================================================================
namespace
{
/** Which tracks monitor, as a string of 1 / 0 for tracks [0, n). */
juce::String monitors (Rig& r, int n)
{
    juce::String s;
    for (int t = 0; t < n; ++t)
        s << (r.engine->trackParams (t).monitor.load() ? "1" : "0");
    return s;
}

void everyoneMonitors (Rig& r)
{
    for (int t = 0; t < kMaxTracks; ++t)
        r.engine->trackParams (t).monitor.store (true);
}
}

static juce::File tempFolder()
{
    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("loopmind-monitor-" + juce::Uuid().toString());
}

/** Rewrites every track's "monitor" in a saved project (what an older LoopMind wrote: all on). */
static void setSavedMonitors (const juce::File& folder, const std::vector<bool>& values)
{
    const auto file = folder.getChildFile (ProjectIO::kProjectFileName);
    auto root = juce::JSON::parse (file.loadFileAsString());
    if (auto* tracks = root.getProperty ("tracks", {}).getArray())
        for (int t = 0; t < tracks->size() && t < (int) values.size(); ++t)
            if (auto* o = tracks->getReference (t).getDynamicObject())
                o->setProperty ("monitor", (bool) values[(size_t) t]);
    file.replaceWithText (juce::JSON::toString (root));
}

class MonitorRuleTest : public juce::UnitTest
{
public:
    MonitorRuleTest() : juce::UnitTest ("MonitorRule", "LoopMind") {}

    void runTest() override
    {
        beginTest ("MON on turns it off on the other tracks with the same input, and only those");
        {
            Rig r;   // tracks 0-3
            auto& e = *r.engine;
            e.trackParams (2).stereoInput.store (true);   // the pair 1+2 is not input 1 alone
            e.trackParams (3).inputChannel.store (1);     // input 2
            everyoneMonitors (r);
            e.enforceMonitorRule();
            expectEquals (monitors (r, 4), juce::String ("1011"));   // tracks 0 and 1 share input 1: the selected (0) keeps it
            e.setTrackMonitor (1, true);
            expectEquals (monitors (r, 4), juce::String ("0111"));
            e.setTrackMonitor (0, true);
            expectEquals (monitors (r, 4), juce::String ("1011"));
            e.setTrackMonitor (0, false);
            expectEquals (monitors (r, 4), juce::String ("0011"), "switching MON off hands it to no one");
            e.setTrackMonitor (3, true);
            e.setTrackMonitor (2, true);
            expectEquals (monitors (r, 4), juce::String ("0011"), "a different input or pair is never touched");
        }

        beginTest ("a keys track (no audio input) keeps monitoring alongside the guitar");
        {
            Rig r;
            auto& e = *r.engine;
            ProjectInfo info;
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (e, info, InstrumentPresets::defaultIndex(), created, error), error);
            r.block (64);
            expectEquals (created, 4);
            e.setTrackMonitor (0, true);
            e.setTrackMonitor (created, true);
            expect (e.trackParams (0).monitor.load() && e.trackParams (created).monitor.load());
            e.setTrackMonitor (1, true);   // another guitar track takes the input: keys stay on
            expectEquals (monitors (r, 5), juce::String ("01001"));
            r.run (4800);                  // service() keeps the rule, the keys stay
            expectEquals (monitors (r, 5), juce::String ("01001"));
        }

        beginTest ("selecting a track moves the monitor to it from the track that holds its input");
        {
            Rig r;
            auto& e = *r.engine;
            e.trackParams (3).inputChannel.store (1);
            everyoneMonitors (r);
            r.block (64);
            expectEquals (monitors (r, 4), juce::String ("1001"));   // service(): the selected track, then the rule
            r.post (Command::Type::Select, 2, 0);
            r.block (64);
            expectEquals (monitors (r, 4), juce::String ("0011"));   // heard through the selected track's live effects
            r.post (Command::Type::Select, 3, 0);
            r.block (64);
            expectEquals (monitors (r, 4), juce::String ("0011"));   // its own input is its own: nothing else moves
            e.setTrackMonitor (3, false);
            r.post (Command::Type::Select, 0, 0);
            r.block (64);
            expectEquals (monitors (r, 4), juce::String ("1000"), "track 4 keeps its own MON off, track 1 takes input 1 from track 3");
        }

        beginTest ("the input menu: a free input starts monitoring, a monitored one is not taken over");
        {
            Rig r;
            auto& e = *r.engine;
            e.setTrackMonitor (0, true);
            r.block (64);
            expectEquals (monitors (r, 4), juce::String ("1000"));
            e.setTrackInput (1, 1, false);
            expectEquals (monitors (r, 4), juce::String ("1100"));
            e.setTrackInput (2, 0, false);   // onto track 1's input
            expectEquals (monitors (r, 4), juce::String ("1100"));
            e.setTrackInput (1, 0, false);   // track 2 (index 1) joins input 1: not taken over
            expectEquals (monitors (r, 4), juce::String ("1000"));
        }

        beginTest ("a saved project with several monitoring tracks on one input loads with one kept");
        {
            const auto folder = tempFolder();
            juce::String error;
            {
                Rig r;
                ProjectInfo info;
                int created = -1;
                InstrumentTracks::addInstrumentTrack (*r.engine, info, InstrumentPresets::defaultIndex(), created, error);
                r.block (64);
                r.engine->trackParams (3).inputChannel.store (1);
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            for (const auto& [saved, expected] : { std::pair<std::vector<bool>, juce::String> { { true, true, true, true, true }, "10011" },
                                                  { { false, true, true, false, true }, "01001" } })
            {
                setSavedMonitors (folder, saved);
                Rig r;
                ProjectInfo loaded;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                expectEquals (monitors (r, 5), expected, "no wait for a block: the load applies the rule");
                r.block (64);
                r.block (64);
                expectEquals (monitors (r, 5), expected, "and a block later");
            }
            folder.deleteRecursively();
        }

        beginTest ("the FBV's new live track takes the monitor from the previous live track");
        {
            Rig r;
            ProjectInfo info;
            BoardController controller (*r.engine, info, juce::File());
            r.block (64);
            r.engine->setTrackMonitor (0, true);
            r.engine->postAction (Action::AddTrack);
            r.block (64);
            controller.update();
            r.block (64);
            expectEquals (r.engine->transport().numTracks.load(), 5);
            expectEquals (monitors (r, 5), juce::String ("00001"));
        }

        beginTest ("the keyboard's IN knob is the input monitoring level, not a track's MON");
        {
            Rig r;
            const auto device = midiDeviceId ("Oxygen 49");
            r.engine->keyboardHub().attachDevice (device, KeyboardLayouts::kOxygen49);
            r.engine->setTrackMonitor (0, true);
            r.block (64);
            const auto before = monitors (r, 4);
            for (const uint8_t value : { 127, 110, 90, 64, 32 })   // sweeping down from the current value (the knob picks it up)
            {
                const uint8_t knob[3] { 0xb0, 43, value };   // knob 7
                r.engine->pushKeyboardMidi (device, knob, 3);
                r.block (64);
            }
            expectWithinAbsoluteError (r.engine->getInputMonitorLevel(), 32.0f / 127.0f, 0.01f);
            expectEquals (monitors (r, 4), before);
        }

        beginTest ("the SONG strips follow the same rule");
        {
            Rig r;
            auto& e = *r.engine;
            e.setNumSongTracks (3);
            e.songTrackParams (2).inputChannel.store (1);
            for (int t = 0; t < 3; ++t)
                e.songTrackParams (t).monitor.store (true);
            e.enforceMonitorRule();
            const auto on = [&e] { juce::String s; for (int t = 0; t < 3; ++t) s << (e.songTrackParams (t).monitor.load() ? "1" : "0"); return s; };
            expectEquals (on(), juce::String ("101"));
            e.setSongTrackMonitor (1, true);
            expectEquals (on(), juce::String ("011"));
        }

        beginTest ("every MON route goes through the engine's rule: no UI or board code stores the flag itself");
        {
            const juce::File root (LOOPMIND_SOURCE_DIR);
            for (const auto& entry : juce::RangedDirectoryIterator (root.getChildFile ("src/ui"), false, "*.cpp"))
                expect (! entry.getFile().loadFileAsString().contains (".monitor.store"), entry.getFile().getFileName());
            expect (! root.getChildFile ("src/model/BoardController.cpp").loadFileAsString().contains (".monitor.store"));
        }
    }
};

static MonitorRuleTest monitorRuleTest;

//==============================================================================
namespace
{
/** A mono clip of `length` samples from `f(i)`. */
template <typename F>
void putMono (Rig& r, int track, int scene, int64_t length, F f)
{
    std::vector<float> data ((size_t) length);
    for (int64_t i = 0; i < length; ++i)
        data[(size_t) i] = f (i);
    const float* ptrs[] { data.data() };
    r.engine->installClip (track, scene, ptrs, 1, length);
    r.block (16);
    r.engine->service();
}

/** A quiet rig for scene tests: no live input, no limiter, the click off, starts at once. */
struct SceneRig
{
    SceneRig() : r (48000.0, 20.0, 0, 4, false, true, 0.0f, 0.0f)
    {
        r.source = [] (int64_t, int) { return 0.0f; };
        for (int t = 0; t < kMaxTracks; ++t)
            r.engine->trackParams (t).monitor.store (false);
        r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
        ProjectIO::installTrackChains (*r.engine, info);
        r.block (16);
    }

    /** Both output channels' averages over `samples` after launching `scene` and letting it run. */
    std::pair<float, float> heard (int scene, int64_t settle = 48000, int64_t samples = 960)
    {
        r.post (Command::Type::StopAll);
        r.run (4800);
        r.post (Command::Type::LaunchScene, 0, scene);
        r.run (settle);
        double l = 0.0, rr = 0.0;
        for (int64_t done = 0; done < samples; done += 64)
        {
            r.block (64);
            for (int i = 0; i < 64; ++i)
            {
                l += r.out[0][(size_t) i];
                rr += r.out[1][(size_t) i];
            }
        }
        return { (float) (l / (double) samples), (float) (rr / (double) samples) };
    }

    std::vector<float> clip (int t, int s, int ch) const { return r.copyClip (t, s, ch); }

    Rig r;
    ProjectInfo info;
};
}

class MergeSceneTest : public juce::UnitTest
{
public:
    MergeSceneTest() : juce::UnitTest ("MergeScene", "LoopMind") {}

    void runTest() override
    {
        beginTest ("two known clips sum, with each track's level and pan, and it plays as the scene did");
        {
            SceneRig s;
            auto& e = *s.r.engine;
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            putMono (s.r, 2, 0, 4800, [] (int64_t) { return 0.3f; });
            e.trackParams (0).volume.store (0.5f);                       // the target's own fader is divided out
            e.trackParams (1).volume.store (2.0f);
            e.trackParams (1).pan.store (0.5f);                          // left x0.5, right x1
            e.trackParams (2).mute.store (true);                         // muted: not in the mix
            s.info.clipNames[1][0] = "Bass";
            const auto before = s.heard (0);
            expectWithinAbsoluteError (before.first, 0.2f * 0.5f + 0.1f * 2.0f * 0.5f, 1.0e-3f);
            expectWithinAbsoluteError (before.second, 0.2f * 0.5f + 0.1f * 2.0f, 1.0e-3f);

            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (e, s.info, 0, false, error, &landed), error);
            expectEquals (landed, 0);
            s.r.run (4800);
            expect (s.r.state (0, 0) != ClipState::Empty);
            expect (s.r.state (1, 0) == ClipState::Empty && s.r.state (2, 0) == ClipState::Empty, "the other tracks are cleared");
            expectEquals (s.r.length (0, 0), (int64_t) 4800);
            expectEquals (s.r.slot (0, 0).channels.load(), 2);
            expectEquals (s.info.clipNames[1][0], juce::String());
            expectWithinAbsoluteError (e.trackParams (0).volume.load(), 0.5f, 1.0e-6f);   // the track's fader is left alone
            ClipSnapshot snap;
            expect (e.readClip (0, 0, snap) && snap.audio->printedFx, "marked as printed: no replay effects on top");
            expectWithinAbsoluteError (s.clip (0, 0, 0)[100], 0.2f / 0.5f, 2.0e-3f);   // the scene's 0.2, stored against the target's 0.5 fader

            const auto after = s.heard (0);
            expectWithinAbsoluteError (after.first, before.first, 1.0e-3f);
            expectWithinAbsoluteError (after.second, before.second, 1.0e-3f);
            expectEquals (s.r.callbackAllocations, 0LL);
        }

        beginTest ("the merged loop is the scene's longest, shorter loops repeat inside it");
        {
            SceneRig s;
            putMono (s.r, 0, 0, 4000, [] (int64_t i) { return (float) i / 4000.0f; });
            putMono (s.r, 1, 0, 1500, [] (int64_t i) { return 0.5f + (float) i / 3000.0f; });   // does not divide 4000
            putMono (s.r, 2, 0, 2000, [] (int64_t) { return 0.125f; });                          // divides it twice
            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (*s.r.engine, s.info, 0, false, error, &landed), error);
            s.r.run (480);
            expectEquals (s.r.length (0, 0), (int64_t) 4000);
            const auto left = s.clip (0, 0, 0), right = s.clip (0, 0, 1);
            double worst = 0.0;
            for (int64_t n = 0; n < 4000; ++n)
            {
                const auto expected = (float) n / 4000.0f + (0.5f + (float) (n % 1500) / 3000.0f) + 0.125f;
                worst = std::max (worst, (double) std::abs (left[(size_t) n] - expected));
                worst = std::max (worst, (double) std::abs (right[(size_t) n] - left[(size_t) n]));
            }
            expectLessThan (worst, 1.0e-3, "samples are the sum of every loop, each on its own period");
        }

        beginTest ("duplicate as one loop leaves the original scene intact and lands in the next empty scene");
        {
            SceneRig s;
            putMono (s.r, 0, 0, 3000, [] (int64_t i) { return (float) (i % 100) / 100.0f; });
            putMono (s.r, 1, 0, 3000, [] (int64_t) { return 0.25f; });
            putMono (s.r, 0, 1, 1000, [] (int64_t) { return 0.7f; });   // scene 2 is taken
            s.info.sceneNames[0] = "Verse";
            const auto a0 = s.clip (0, 0, 0), b0 = s.clip (1, 0, 0);
            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (*s.r.engine, s.info, 0, true, error, &landed), error);
            s.r.run (480);
            expectEquals (landed, 2);
            expect (s.clip (0, 0, 0) == a0 && s.clip (1, 0, 0) == b0, "the original loops are untouched");
            expectEquals (s.r.length (0, 0), (int64_t) 3000);
            expect (s.r.state (0, 2) != ClipState::Empty && s.r.state (1, 2) == ClipState::Empty);
            expectEquals (s.r.length (0, 2), (int64_t) 3000);
            expectEquals (s.info.sceneNames[2], juce::String ("Verse merged"));
            const auto merged = s.clip (0, 2, 0);
            for (int64_t n : { 0, 7, 1499, 2999 })
                expectWithinAbsoluteError (merged[(size_t) n], a0[(size_t) n] + 0.25f, 1.0e-3f);
            expect (s.r.engine->slotStatus (0, 1).getState() != ClipState::Empty, "an unrelated scene is not touched");

            // no empty scene left: one is added, as for Duplicate scene
            const auto scenes = s.r.engine->transport().numScenes.load();
            for (int sc = 3; sc < scenes; ++sc)
                putMono (s.r, 3, sc, 1000, [] (int64_t) { return 0.1f; });
            expect (SceneMerge::merge (*s.r.engine, s.info, 0, true, error, &landed), error);
            s.r.block (64);
            s.r.engine->service();
            expectEquals (landed, scenes);
            expectEquals (s.r.engine->transport().numScenes.load(), scenes + 1);
        }

        beginTest ("the replay effects are printed once: the merged loop does not get its track's effects again");
        {
            SceneRig s;
            auto& e = *s.r.engine;
            e.installsDryClips = true;   // the replay rack, as before project format 4
            auto gain = defaultFxSlot (FxType::Gain);
            gain.values[0] = 6.0f;
            // track 1 is an instrument track (silent here): its loops play through its replay rack, +6 dB
            e.setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            s.info.trackFx[0] = { gain };
            ProjectIO::installTrackChains (e, s.info);
            s.r.block (64);
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.1f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            const auto g = std::pow (10.0f, 0.3f);
            const auto before = s.heard (0);
            expectWithinAbsoluteError (before.first, 0.1f * g + 0.1f, 2.0e-3f);

            juce::String error;
            expect (SceneMerge::merge (e, s.info, 0, false, error), error);
            s.r.run (4800);
            expectWithinAbsoluteError (s.clip (0, 0, 0)[2000], 0.1f * g + 0.1f, 4.0e-3f);
            const auto after = s.heard (0);
            expectWithinAbsoluteError (after.first, before.first, 3.0e-3f);
            expectWithinAbsoluteError (after.second, before.second, 3.0e-3f);
            expectLessThan (after.first, 0.1f * g * g + 0.1f * g - 0.02f);   // not the effect twice

            // and as a duplicate: the same mix in the new scene, the original still plays through its rack
            SceneRig d;
            d.r.engine->installsDryClips = true;
            d.r.engine->setTrackInstrument (0, std::make_unique<SignalInstrument> (0.0f));
            d.info.trackFx[0] = { gain };
            ProjectIO::installTrackChains (*d.r.engine, d.info);
            d.r.block (64);
            putMono (d.r, 0, 0, 4800, [] (int64_t) { return 0.1f; });
            putMono (d.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            int landed = -1;
            expect (SceneMerge::merge (*d.r.engine, d.info, 0, true, error, &landed), error);
            d.r.run (4800);
            expectWithinAbsoluteError (d.heard (landed).first, 0.1f * g + 0.1f, 3.0e-3f);
            expectWithinAbsoluteError (d.heard (0).first, 0.1f * g + 0.1f, 3.0e-3f);
        }

        beginTest ("Free mode: the new scene keeps the original's loop length and tempo, the clip is the longest loop");
        {
            SceneRig s;
            putMono (s.r, 0, 0, 2000, [] (int64_t) { return 0.1f; });   // sets the scene's loop L
            putMono (s.r, 1, 0, 4000, [] (int64_t) { return 0.1f; });   // 2 x L
            const auto& ts = s.r.engine->transport();
            const auto length = ts.sceneLength[0].load();
            juce::String error;
            int landed = -1;
            expect (SceneMerge::merge (*s.r.engine, s.info, 0, true, error, &landed), error);
            s.r.run (480);
            expectEquals (s.r.length (0, landed), (int64_t) 4000);
            expectEquals (ts.sceneLength[(size_t) landed].load(), length);
            expectEquals (ts.sceneLength[0].load(), length);
        }

        beginTest ("nothing to merge: a lone loop, a take still recording, an empty or all-muted scene");
        {
            SceneRig s;
            juce::String error;
            expect (! SceneMerge::merge (*s.r.engine, s.info, 0, false, error) && error.isNotEmpty());
            putMono (s.r, 0, 0, 1000, [] (int64_t) { return 0.1f; });
            expect (! SceneMerge::merge (*s.r.engine, s.info, 0, false, error), "one loop: nothing to mix");
            expectEquals (SceneMerge::loopCount (*s.r.engine, 0), 1);
            putMono (s.r, 1, 0, 1000, [] (int64_t) { return 0.1f; });
            s.r.engine->trackParams (0).mute.store (true);
            s.r.engine->trackParams (1).mute.store (true);
            expect (! SceneMerge::merge (*s.r.engine, s.info, 0, false, error), "every loop muted");
            s.r.engine->trackParams (0).mute.store (false);
            s.r.cycle (2, 0);   // track 3 starts a take in the scene
            s.r.run (480);
            expect (! SceneMerge::merge (*s.r.engine, s.info, 0, false, error), "a take is recording");
            expect (error.containsIgnoreCase ("recording"));
            expect (s.r.state (0, 0) != ClipState::Empty && s.r.state (1, 0) != ClipState::Empty, "nothing was cleared");
        }

        beginTest ("a muted or soloed-out target track: the merged loop is still heard (in place); the duplicate warns instead");
        {
            SceneRig s;
            auto& e = *s.r.engine;
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            e.trackParams (0).mute.store (true);   // the first track is muted, the second plays
            juce::String error;
            auto p = SceneMerge::prepare (e, s.info, 0, true, error);
            expect (p != nullptr && p->targetMuted);
            SceneMerge::render (*p);
            int landed = -1;
            expect (SceneMerge::commit (e, s.info, *p, false, landed, error), error);
            s.r.run (4800);
            expect (! e.trackParams (0).mute.load());
            expectWithinAbsoluteError (s.heard (0).first, 0.1f, 2.0e-3f);   // what was heard: only the second track
        }

        beginTest ("a target fader near silence cannot be divided out: it goes back to 0 dB, centre");
        {
            SceneRig s;
            auto& e = *s.r.engine;
            putMono (s.r, 0, 0, 4800, [] (int64_t) { return 0.2f; });
            putMono (s.r, 1, 0, 4800, [] (int64_t) { return 0.1f; });
            e.trackParams (0).volume.store (0.01f);
            juce::String error;
            expect (SceneMerge::merge (e, s.info, 0, false, error), error);
            s.r.run (4800);
            expectEquals (e.trackParams (0).volume.load(), 1.0f);
            expectWithinAbsoluteError (s.heard (0).first, 0.1f + 0.2f * 0.01f, 2.0e-3f);
        }
    }
};

static MergeSceneTest mergeSceneTest;

//==============================================================================
class MasterVolumeTest : public juce::UnitTest
{
public:
    MasterVolumeTest() : juce::UnitTest ("MasterVolume", "LoopMind") {}

    void runTest() override
    {
        beginTest ("master volume takes the track law's range: up to +12 dB, never negative");
        {
            Rig r;
            r.engine->setMasterVolume (2.0f);
            expectEquals (r.engine->getMasterVolume(), 2.0f);
            r.engine->setMasterVolume (100.0f);
            expectEquals (r.engine->getMasterVolume(), VolumeLaw::kMaxTrackGain);
            r.engine->setMasterVolume (-1.0f);
            expectEquals (r.engine->getMasterVolume(), 0.0f);
        }

        beginTest ("fader 9 sets it, the OUT slider and the mixer strip read and write it with the same law");
        {
            Rig r;
            const auto device = midiDeviceId ("Oxygen 49");
            r.engine->keyboardHub().attachDevice (device, KeyboardLayouts::kOxygen49);
            for (const uint8_t value : { 64, 70, 80, 90, 95 })   // a sweep up from the fader's current place (it picks the value up)
            {
                const uint8_t fader[3] { 0xb0, 30, value };   // fader 9: 95/127 is about +6 dB
                r.engine->pushKeyboardMidi (device, fader, 3);
                r.block (64);
            }
            const auto gain = r.engine->getMasterVolume();
            expectWithinAbsoluteError (gain, VolumeLaw::faderToGain (95.0 / 127.0), 1.0e-3f);
            expectGreaterThan (gain, 1.9f);   // above 0 dB
            // what the OUT slider and the mixer's Master strip show for it: a position, and back
            const auto position = VolumeLaw::gainToFader (gain);
            expectWithinAbsoluteError (position, 95.0 / 127.0, 1.0e-3);
            r.engine->setMasterVolume (VolumeLaw::faderToGain (position));   // a slider's value change
            expectWithinAbsoluteError (r.engine->getMasterVolume(), gain, 1.0e-4f);
            expectWithinAbsoluteError (r.engine->getKeyTargetValue (KeyTarget::MasterVolume, 0), (float) position, 1.0e-3f);
            for (double p = 0.0; p <= 1.0; p += 0.05)
            {
                r.engine->setMasterVolume (VolumeLaw::faderToGain (p));
                expectWithinAbsoluteError (VolumeLaw::gainToFader (r.engine->getMasterVolume()), p, 1.0e-6);
            }
        }

        beginTest ("the master level is saved with the project, above 0 dB too");
        {
            const auto folder = tempFolder();
            juce::String error;
            for (const auto level : { 0.5f, 1.0f, 2.0f, VolumeLaw::kMaxTrackGain })
            {
                {
                    Rig r;
                    ProjectInfo info;
                    r.engine->setMasterVolume (level);
                    expect (ProjectIO::save (*r.engine, info, folder, error), error);
                }
                Rig r;
                ProjectInfo loaded;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                expectWithinAbsoluteError (r.engine->getMasterVolume(), level, 1.0e-5f);
            }
            folder.deleteRecursively();
        }

        beginTest ("the master level scales the outputs");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.1f; };
            r.run (4800);
            const auto unity = r.out[0][10];
            r.engine->setMasterVolume (2.0f);
            r.run (9600);
            expectWithinAbsoluteError (r.out[0][10], unity * 2.0f, 1.0e-3f);
        }

        beginTest ("the transport bar's OUT slider and the mixer's Master strip use the engine's value and the track law");
        {
            const juce::File root (LOOPMIND_SOURCE_DIR);
            const auto bar = root.getChildFile ("src/ui/TransportBar.cpp").loadFileAsString();
            const auto mixer = root.getChildFile ("src/ui/MixerPanel.cpp").loadFileAsString();
            expect (bar.contains ("engine.setMasterVolume (VolumeLaw::faderToGain (masterVolume.getValue()))"));
            expect (bar.contains ("VolumeLaw::gainToFader (engine.getMasterVolume())"), "the bar follows the mixer and the fader");
            expect (mixer.contains ("VolumeLaw::gainToFader (owner.engine.getMasterVolume())"), "the strip follows the bar and the fader");
            expect (mixer.contains ("case MixerStripKind::Master: owner.engine.setMasterVolume (gain)"));
            expect (bar.contains ("onMasterVolumeChanged"));
        }
    }
};

static MasterVolumeTest masterVolumeTest;
