#include "TestRig.h"
#include "model/BoardController.h"
#include "model/FxPresets.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"

#include <map>
#include <set>

namespace
{
using namespace lm;
using namespace lmtest;

juce::File tempFolder (const juce::String& prefix)
{
    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile (prefix + juce::Uuid().toString());
}

class FxPresetTest : public juce::UnitTest
{
public:
    FxPresetTest() : juce::UnitTest ("FxPresets", "LoopMind") {}

    void runTest() override
    {
        beginTest ("the factory presets are bank 1 only: Clean / Crunch / Lead / Ambient, each the full track chain");
        {
            const auto& presets = FxPresets::factory();
            expectEquals ((int) presets.size(), 4);
            std::set<juce::String> names;
            for (const auto& preset : presets)
            {
                expect (names.insert (preset.name).second, "duplicate name " + preset.name);
                expect (isTrackChain (preset.stack), preset.name + " is the full chain in order");
                for (const auto& slot : preset.stack)
                {
                    const auto& info = fxTypeInfo (slot.type);
                    for (int p = 0; p < info.numParameters; ++p)
                    {
                        const auto& spec = info.parameters[(size_t) p];
                        expect (slot.values[(size_t) p] >= spec.minimum && slot.values[(size_t) p] <= spec.maximum,
                                preset.name + " " + info.name + " " + spec.name);
                    }
                }
                MixerFxStack stack (preset.stack);
                stack.prepare (48000.0, 512);
                std::vector<float> signal (4800);
                for (size_t i = 0; i < signal.size(); ++i)
                    signal[i] = 0.3f * (float) std::sin ((double) i * 0.03);
                float* channels[] { signal.data() };
                {
                    allocguard::Scope guard;
                    const auto before = allocguard::count();
                    for (int offset = 0; offset < (int) signal.size(); offset += 32)
                    {
                        float* block[] { channels[0] + offset };
                        stack.process (block, 1, 32);
                    }
                    expectEquals (allocguard::count() - before, 0LL);
                }
                expect (std::all_of (signal.begin(), signal.end(), [] (float v) { return std::isfinite (v); }), preset.name);
            }
            if (presets.size() >= 4)
            {
                expectEquals (presets[0].name, juce::String ("Clean"));
                expectEquals (presets[1].name, juce::String ("Crunch"));
                expectEquals (presets[2].name, juce::String ("Lead"));
                expectEquals (presets[3].name, juce::String ("Ambient"));
            }
        }

        beginTest ("user presets save, list after the factory presets, and round-trip");
        {
            const auto folder = tempFolder ("LoopMindPresets_");
            auto amp = defaultFxSlot (FxType::Amp);
            amp.values[AmpParam::Voicing] = 3.0f;
            amp.values[AmpParam::Gain] = 8.5f;
            amp.bypassed = true;
            auto cab = defaultFxSlot (FxType::Cab);
            cab.values[CabParam::Cabinet] = 5.0f;
            cab.mix = 0.8f;
            const FxStackConfig stack { amp, cab, defaultFxSlot (FxType::Delay) };

            juce::String error;
            juce::File written;
            expect (FxPresets::saveUser (folder, "My Tone", stack, error, &written), error);
            expect (written.existsAsFile());
            expect (FxPresets::saveUser (folder, "A first", { defaultFxSlot (FxType::Gain) }, error), error);
            expect (! FxPresets::saveUser (folder, "   ", stack, error));

            const auto user = FxPresets::loadUser (folder);
            expectEquals ((int) user.size(), 2);
            if (user.size() == 2)
            {
                expectEquals (user[0].name, juce::String ("A first"));
                expectEquals (user[1].name, juce::String ("My Tone"));
                expect (! user[1].factory);
                // saved in the old free layout: read back mapped onto the chain, settings kept
                expect (user[1].stack == toTrackChain (stack).chain);
                expect (user[1].stack[TrackSlot::Amp] == amp && user[1].stack[TrackSlot::Cab] == cab);
                expect (! user[1].stack[TrackSlot::Delay].bypassed);
                expect (user[1].notes.isEmpty());
                // a Gain stage has no slot in the track chain: left out and reported
                expect (fxStackIsDry (user[0].stack));
                expect (user[0].notes.joinIntoString (";").contains ("Gain"));
            }
            // a preset saved from a track (the full chain) round-trips exactly
            auto chain = FxPresets::factory()[2].stack;
            chain[TrackSlot::Phaser].bypassed = false;
            chain[TrackSlot::Delay].values[DelayParam::Time] = 432.0f;
            expect (FxPresets::saveUser (folder, "Chain", chain, error), error);
            for (const auto& preset : FxPresets::loadUser (folder))
                if (preset.name == "Chain")
                    expect (preset.stack == chain && preset.notes.isEmpty());
            folder.getChildFile ("Chain.json").deleteFile();

            const auto all = FxPresets::all (folder);
            expectEquals (all.size(), FxPresets::factory().size() + 2);
            expectEquals (all.back().name, juce::String ("My Tone"));
            expectEquals (FxPresets::bankCount ((int) all.size()), ((int) all.size() + 3) / 4);

            if (user.size() == 2)
            {
                expect (FxPresets::removeUser (user[0], error), error);
                expectEquals ((int) FxPresets::loadUser (folder).size(), 1);
            }
            expect (! FxPresets::removeUser (FxPresets::factory().front(), error));
            folder.deleteRecursively();
        }

        beginTest ("applying a preset replaces the input chain's stack in place, and no track's");
        {
            Rig r;
            ProjectInfo info;
            ProjectIO::installTrackChains (*r.engine, info);
            const auto* before = r.engine->getInputChain();
            expect (before != nullptr);
            for (int t = 0; t < kMaxTracks; ++t)
                expect (r.engine->getTrackChain (t) == nullptr, "an audio track has no chain");
            const auto& lead = FxPresets::factory()[2];
            FxPresets::applyToInput (*r.engine, info, lead.stack);
            expect (info.inputFx == lead.stack);
            const auto* live = dynamic_cast<const MixerFxStack*> (r.engine->getInputChain());
            expect (live != nullptr && live->currentConfig() == lead.stack);
            expect (live == before, "a preset is applied in place: same slots, nothing rebuilt");
            for (int t = 0; t < kMaxTracks; ++t)
                expect (fxStackIsDry (info.trackFx[(size_t) t]) && r.engine->getTrackChain (t) == nullptr);

            // whatever track and scene are selected, it is the one chain
            r.post (Command::Type::Select, 2, 1);
            r.run (64);
            const auto& clean = FxPresets::factory()[0];
            FxPresets::applyPreset (*r.engine, info, clean);
            expect (info.inputFx == clean.stack);
            expect (r.engine->getInputChain() == before);
            r.run (512);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("FBV preset recall and bank actions reach the message thread with the FX track");
        {
            Rig r;
            r.engine->postAction (Action::NextPresetBank);
            r.engine->postAction (Action::RecallPreset3);
            r.block (32);
            Engine::UiRequest request;
            expect (r.engine->popUiRequest (request) && request.action == Action::NextPresetBank);
            expect (r.engine->popUiRequest (request) && request.action == Action::RecallPreset3);
            expectEquals (request.track, 0);
            expect (! r.engine->popUiRequest (request));
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

class DuplicateTrackTest : public juce::UnitTest
{
public:
    DuplicateTrackTest() : juce::UnitTest ("DuplicateTrack", "LoopMind") {}

    void runTest() override
    {
        beginTest ("duplicating an audio track copies its settings onto a new empty track, and no sound");
        {
            Rig r (48000.0, 2.0, 0, 2);
            ProjectInfo info;
            ProjectIO::installTrackChains (*r.engine, info);
            FxPresets::applyToInput (*r.engine, info, FxPresets::factory()[2].stack);
            const auto sound = info.inputFx;
            info.trackNames[1] = "Rhythm gtr";
            auto& source = r.engine->trackParams (1);
            source.volume.store (0.6f);
            source.outputBus.store (1);
            r.block (32);
            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (*r.engine, info, 1, created, error), error);
            r.block (32);
            expectEquals (created, 2);
            expectEquals (info.trackNames[2], juce::String ("Rhythm gtr copy"));
            expectEquals (r.engine->trackParams (2).volume.load(), 0.6f);
            expectEquals (r.engine->trackParams (2).outputBus.load(), 1);
            expect (r.engine->recordsBoardInput (2), "it records the input chain like its source");
            expect (r.engine->getTrackChain (2) == nullptr && fxStackIsDry (info.trackFx[2]));
            expect (info.inputFx == sound, "the input chain is not touched");
            r.run (480);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("duplicating an instrument track copies its instrument, FX and settings onto a new empty track");
        {
            Rig r (48000.0, 2.0, 0, 2);
            ProjectInfo info;
            info.trackNames[1] = "Lead gtr";
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 1, InstrumentPresets::indexOf ("ep-tine")));
            r.block (32);
            info.trackFx[1] = FxPresets::factory()[2].stack;
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1);
            auto& source = r.engine->trackParams (1);
            source.inputChannel.store (1);
            source.stereoInput.store (true);
            source.volume.store (0.6f);
            source.pan.store (0.25f);
            source.inputTrim.store (1.4f);
            source.outputBus.store (1);
            source.sendBus.store (2);
            source.sendLevel.store (0.3f);
            source.monitor.store (false);
            source.liveFx.store (false);
            source.solo.store (true);
            // A footswitch bypass on the live chain is part of the sound being copied.
            r.engine->getTrackChain (1)->toggleEffect (FxType::Delay);

            // Record a loop on the source: the duplicate must start empty.
            r.cycleNow (1, 0);
            r.run (4800);
            r.cycleNow (1, 0);
            r.run (64);
            expect (r.state (1, 0) != ClipState::Empty);

            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (*r.engine, info, 1, created, error), error);
            r.block (32);
            expectEquals (created, 2);
            expectEquals (r.engine->transport().numTracks.load(), 3);
            expectEquals (r.engine->transport().selectedTrack.load(), 2);
            expectEquals (info.trackNames[2], juce::String ("Lead gtr copy"));

            const auto* copy = dynamic_cast<const MixerFxStack*> (r.engine->getTrackChain (2));
            const auto* original = dynamic_cast<const MixerFxStack*> (r.engine->getTrackChain (1));
            expect (copy != nullptr && original != nullptr);
            if (copy != nullptr && original != nullptr)
            {
                expect (copy->currentConfig() == original->currentConfig());
                expect (copy != original);
            }
            expect (info.trackFx[2] == original->currentConfig());
            bool delayBypassed = false;
            for (const auto& slot : info.trackFx[2])
                delayBypassed |= slot.type == FxType::Delay && slot.bypassed;
            expect (delayBypassed);
            expect (r.engine->getTrackInstrument (2) != nullptr && r.engine->getTrackInstrument (2) != r.engine->getTrackInstrument (1));

            const auto& copied = r.engine->trackParams (2);
            expectEquals (copied.inputChannel.load(), 1);
            expect (copied.stereoInput.load());
            expectEquals (copied.volume.load(), 0.6f);
            expectEquals (copied.pan.load(), 0.25f);
            expectEquals (copied.inputTrim.load(), 1.4f);
            expectEquals (copied.outputBus.load(), 1);
            expectEquals (copied.sendBus.load(), 2);
            expectEquals (copied.sendLevel.load(), 0.3f);
            expect (! copied.monitor.load());
            expect (! copied.liveFx.load());
            expect (! copied.solo.load());
            for (int scene = 0; scene < kMaxScenes; ++scene)
                expect (r.state (2, scene) == ClipState::Empty);
            r.run (480);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the track limit is reported clearly");
        {
            Rig r (48000.0, 1.0, 0, kMaxTracks);
            ProjectInfo info;
            int created = -1;
            juce::String error;
            expect (! ProjectIO::duplicateTrack (*r.engine, info, 0, created, error));
            expect (error.contains (juce::String (kMaxTracks)) && error.contains ("tracks"), error);
            expectEquals (created, -1);
            expectEquals (r.engine->transport().numTracks.load(), kMaxTracks);
        }

        beginTest ("the DuplicateTrack action reaches the message thread with the selected track");
        {
            Rig r (48000.0, 1.0, 0, 3);
            r.post (Command::Type::Select, 2, 1);
            r.engine->postAction (Action::DuplicateTrack);
            r.block (32);
            Engine::UiRequest request;
            expect (r.engine->popUiRequest (request) && request.action == Action::DuplicateTrack);
            expectEquals (request.track, 2);
            expectEquals (request.scene, 1);
            expectEquals (juce::String (actionId (Action::DuplicateTrack)), juce::String ("duplicateTrack"));
        }
    }
};

class LegacyProjectFxTest : public juce::UnitTest
{
public:
    LegacyProjectFxTest() : juce::UnitTest ("LegacyProjectFx", "LoopMind") {}

    void runTest() override
    {
        beginTest ("a project saved before Amp and Cab existed loads unchanged");
        {
            const auto folder = tempFolder ("LoopMindLegacy_");
            folder.createDirectory();
            // The shape LoopMind 0.5.0 wrote: three-value effects, no amp/cab, no IR ids.
            const auto json = R"({
                "format": "LoopMind", "version": 1, "sampleRate": 48000.0,
                "numTracks": 2, "numScenes": 4, "bpm": 100.0, "mode": "free",
                "tracks": [
                  { "name": "Gtr", "inputChannel": 0, "volume": 0.8,
                    "fx": [ { "type": "drive", "bypass": false, "mix": 1.0, "values": [ 14.0, 4000.0, -6.0 ] },
                            { "type": "delay", "bypass": true, "mix": 0.3, "values": [ 300.0, 0.4, 5000.0 ] } ],
                    "sceneFx": [ { "scene": 1, "fx": [ { "type": "wah", "mix": 0.85, "values": [ 0.5, 1.8 ] } ] } ] },
                  { "name": "Future", "fx": [ { "type": "someFutureEffect", "values": [ 1.0 ] },
                                              { "type": "amp", "values": [ 2.0, 7.0 ] } ] }
                ],
                "clips": []
            })";
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (json));

            Rig r;
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (64);
            expectEquals (r.engine->transport().numTracks.load(), 2);
            // Track 1's stack becomes the input chain's (docs/INPUT-FX.md), rebuilt as the full
            // track chain with each effect on its slot. No loops: nothing else of the FX is kept.
            expect (info.inputFxLoaded);
            expect (isTrackChain (info.inputFx));
            if (isTrackChain (info.inputFx))
            {
                const auto& drive = info.inputFx[TrackSlot::Drive1];
                expect (! drive.bypassed);
                expectEquals (drive.values[0], 14.0f);
                expect (info.inputFx[TrackSlot::Delay].bypassed);
                expectEquals (info.inputFx[TrackSlot::Delay].values[0], 300.0f);
                expectEquals (fxActiveCount (info.inputFx), 1);
            }
            const auto* live = dynamic_cast<MixerFxStack*> (r.engine->getInputChain());
            expect (live != nullptr && live->currentConfig() == info.inputFx);
            for (int t = 0; t < kMaxTracks; ++t)   // audio tracks have no chain of their own
                expect (r.engine->getTrackChain (t) == nullptr && fxStackIsDry (info.trackFx[(size_t) t]));
            // track 2 sounded different: the one thing the user is told
            expectEquals (info.fxNotes.size(), 1);
            expect (info.fxNotes.joinIntoString (";").contains ("Track 2"), info.fxNotes.joinIntoString (";"));

            // An unknown type is skipped; a short value list keeps the remaining defaults.
            const auto future = toTrackChain (ProjectIO::fxStackFromJson (juce::JSON::parse (
                R"([ { "type": "someFutureEffect", "values": [ 1.0 ] }, { "type": "amp", "values": [ 2.0, 7.0 ] } ])"))).chain;
            expect (isTrackChain (future));
            if (isTrackChain (future))
            {
                const auto& amp = future[TrackSlot::Amp];
                const auto defaults = defaultFxSlot (FxType::Amp);
                expect (amp.type == FxType::Amp);
                expectEquals (amp.values[AmpParam::Voicing], 2.0f);
                expectEquals (amp.values[AmpParam::Gain], 7.0f);
                expectEquals (amp.values[AmpParam::Master], defaults.values[AmpParam::Master]);
                expectEquals (fxActiveCount (future), 1);
            }
            expectEquals (r.callbackAllocations, 0LL);
            folder.deleteRecursively();
        }

        beginTest ("an older project's stack maps onto the chain in chain order; extra effects are reported");
        {
            const auto folder = tempFolder ("LoopMindLegacy_");
            folder.createDirectory();
            // a free stack from before the fixed chain: post-amp compressor, a high-pass, three drives
            const auto json = R"({
                "format": "LoopMind", "version": 1, "sampleRate": 48000.0, "numTracks": 1, "numScenes": 4,
                "tracks": [ { "name": "Gtr", "fx": [
                    { "type": "highPass", "values": [ 90.0 ] },
                    { "type": "drive", "bypass": true, "values": [ 10.0, 4000.0, -6.0 ] },
                    { "type": "drive", "values": [ 20.0, 5000.0, -9.0 ] },
                    { "type": "drive", "values": [ 30.0, 6000.0, -12.0 ] },
                    { "type": "amp", "values": [ 1.0, 6.0 ] },
                    { "type": "comp", "mix": 0.5, "values": [ -28.0, 4.0 ] },
                    { "type": "reverb", "mix": 0.2 },
                    { "type": "delay", "values": [ 410.0 ] } ] } ],
                "clips": []
            })";
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (json));
            Rig r;
            ProjectInfo info;
            juce::String error;
            expect (ProjectIO::load (*r.engine, info, folder, error), error);
            r.run (64);
            r.run (64);   // (a save waits for the engine to take the load in: two blocks)
            const auto chain = info.inputFx;   // track 1's stack is the input chain's now
            expect (isTrackChain (chain));
            if (isTrackChain (chain))
            {
                expect (chain[TrackSlot::Drive1].bypassed && chain[TrackSlot::Drive1].values[DriveParam::Drive] == 10.0f);
                expect (! chain[TrackSlot::Drive2].bypassed && chain[TrackSlot::Drive2].values[DriveParam::Drive] == 20.0f);
                expect (! chain[TrackSlot::Compressor].bypassed && chain[TrackSlot::Compressor].values[0] == -28.0f);
                expect (! chain[TrackSlot::Amp].bypassed && ! chain[TrackSlot::Reverb].bypassed);
                expectEquals (chain[TrackSlot::Delay].values[0], 410.0f);
                expectEquals (fxActiveCount (chain), 5);
            }
            const auto notes = info.fxNotes.joinIntoString ("; ");
            expect (notes.contains ("High-pass") && notes.contains ("Drive 3"), notes);
            expectEquals (info.fxNotes.size(), 2);

            // saved again it is the chain, and reads back without notes
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            ProjectInfo again;
            expect (ProjectIO::load (*r.engine, again, folder, error), error);
            expect (again.inputFx == chain && again.fxNotes.isEmpty());
            expectEquals (r.callbackAllocations, 0LL);
            folder.deleteRecursively();
        }
    }
};

/** Judges processor time, so it is a case of its own: ctest runs it alone, in quiet time (CMakeLists.txt). */
class TrackChainCpuTest : public juce::UnitTest
{
public:
    TrackChainCpuTest() : juce::UnitTest ("TrackChainCpu", "Mixer FX") {}

    /** Best of three: seconds to run a stereo guitar-like signal of the given length through a stack. */
    static double timeStack (const FxStackConfig& config, double seconds)
    {
        constexpr double rate = 48000.0;
        constexpr int block = 128;
        double best = 1.0e9;
        for (int run = 0; run < 3; ++run)
        {
            MixerFxStack stack (config);
            stack.prepare (rate, block);
            std::vector<float> left (block), right (block);
            const auto start = juce::Time::getMillisecondCounterHiRes();
            for (int64_t done = 0; done < (int64_t) (seconds * rate); done += block)
            {
                for (int i = 0; i < block; ++i)
                    left[(size_t) i] = right[(size_t) i] = 0.2f * (float) std::sin (0.05 * (double) (done + i));
                float* channels[] { left.data(), right.data() };
                stack.process (channels, 2, block);
            }
            best = std::min (best, (juce::Time::getMillisecondCounterHiRes() - start) / 1000.0);
        }
        return best;
    }

    void runTest() override
    {
        beginTest ("switched-off slots cost next to nothing");
        auto ampCab = FxStackConfig { defaultFxSlot (FxType::Amp), defaultFxSlot (FxType::Cab) };
        auto chain = trackChain();
        chain[TrackSlot::Amp].bypassed = false;
        chain[TrackSlot::Cab].bypassed = false;
        const auto alone = timeStack (ampCab, 4.0), inChain = timeStack (chain, 4.0), allOff = timeStack (trackChain(), 4.0);
        logMessage ("Amp + Cab alone " + juce::String (alone * 1000.0, 1) + " ms, in the full chain "
                    + juce::String (inChain * 1000.0, 1) + " ms, chain all off " + juce::String (allOff * 1000.0, 1) + " ms (4 s of audio)");
        expectLessThan (inChain, alone * 1.3 + 0.002);
        expectLessThan (allOff, alone * 0.1 + 0.002);
    }
};

class TrackChainTest : public juce::UnitTest
{
public:
    TrackChainTest() : juce::UnitTest ("TrackChain", "Mixer FX") {}

    void runTest() override
    {
        beginTest ("every track starts with the whole chain in the documented order, every slot off");
        {
            using T = FxType;
            const std::array<FxType, kTrackChainSize> documented { T::Whammy, T::Wah, T::AutoFunk, T::Compressor,
                T::Drive, T::Drive, T::Amp, T::Cab, T::Eq, T::Eq, T::Phaser, T::Chorus, T::Tremolo, T::Delay,
                T::Room, T::Reverb };
            expect (trackChainOrder() == documented);
            expect ((int) trackChain().size() <= kMaxFxSlots);
            ProjectInfo info;
            for (int t = 0; t < kMaxTracks; ++t)
                expect (isTrackChain (info.trackFx[(size_t) t]) && fxStackIsDry (info.trackFx[(size_t) t]));
            const auto chain = trackChain();
            for (size_t i = 0; i < chain.size(); ++i)
            {
                auto expected = chain[i].type == FxType::Drive ? driveInstance (i == TrackSlot::Drive1 ? 0 : 1)
                                                               : defaultFxSlot (chain[i].type);
                expected.bypassed = true;
                expect (chain[i] == expected, fxSlotLabel (chain, i));
            }
            expect (fxSlotLabel (chain, TrackSlot::Drive2) == "Drive 2" && fxSlotLabel (chain, TrackSlot::Eq1) == "EQ 1");
        }

        beginTest ("applying each factory preset keeps the chain: same slots, same order, only its effects on");
        {
            Rig r;
            ProjectInfo info;
            ProjectIO::installTrackChains (*r.engine, info);
            const auto* live = r.engine->getInputChain();
            const std::map<juce::String, std::vector<int>> on {
                { "Clean", { TrackSlot::Compressor, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Room, TrackSlot::Reverb } },
                { "Crunch", { TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Room, TrackSlot::Reverb } },
                { "Lead", { TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Delay, TrackSlot::Room, TrackSlot::Reverb } },
                { "Ambient", { TrackSlot::Compressor, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Chorus, TrackSlot::Delay, TrackSlot::Room, TrackSlot::Reverb } } };
            for (const auto& preset : FxPresets::factory())
            {
                FxPresets::applyToInput (*r.engine, info, preset.stack);
                const auto& chain = info.inputFx;
                expect (isTrackChain (chain), preset.name);
                expect (r.engine->getInputChain() == live, preset.name + " applied in place");
                std::vector<int> active;
                for (int i = 0; i < (int) chain.size(); ++i)
                    if (! chain[(size_t) i].bypassed)
                        active.push_back (i);
                expect (on.count (preset.name) == 1 && active == on.at (preset.name), preset.name);
                // the slots it leaves off keep their defaults
                expect (chain[TrackSlot::Phaser] == trackChain()[TrackSlot::Phaser], preset.name);
                expect (chain[TrackSlot::Drive1] == trackChain()[TrackSlot::Drive1], preset.name);
                expect (chain[TrackSlot::Drive2] == trackChain()[TrackSlot::Drive2], preset.name);
                expectEquals (chain[TrackSlot::Drive1].values[DriveParam::Drive], 26.0f);
                expectEquals (chain[TrackSlot::Drive2].values[DriveParam::Drive], 32.0f);
                expectEquals (chain[TrackSlot::Drive1].values[DriveParam::Tone], 3600.0f);
                expectEquals (chain[TrackSlot::Drive2].values[DriveParam::Tone], 3600.0f);
                const auto& amp = chain[TrackSlot::Amp].values;
                if (preset.name == "Crunch")
                {
                    expectEquals (amp[AmpParam::Gain], 7.5f);
                    expectEquals (amp[AmpParam::Bass], 4.5f);
                    expectEquals (amp[AmpParam::Mid], 7.0f);
                }
                if (preset.name == "Lead")
                    expectEquals (amp[AmpParam::Gain], 8.5f);
                r.run (256);
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("the whole chain off is the input");
        {
            MixerFxStack off (trackChain());
            off.prepare (48000.0, 64);
            std::array<float, 64> left {}, right {};
            for (size_t i = 0; i < left.size(); ++i)
                left[i] = right[i] = 0.1f * (float) i;
            const auto input = left;
            float* channels[] { left.data(), right.data() };
            {
                allocguard::Scope guard;
                off.process (channels, 2, 64);
            }
            expect (left == input && right == input);
        }

        beginTest ("a delay switched off rings out (its input is muted), then sleeps; a drive switched off fades to dry");
        {
            auto chain = trackChain();
            chain[TrackSlot::Delay].bypassed = false;
            chain[TrackSlot::Delay].values = { 100.0f, 0.3f, 18000.0f };   // 100 ms repeats
            chain[TrackSlot::Delay].mix = 0.5f;
            MixerFxStack stack (chain);
            constexpr double rate = 48000.0;
            stack.prepare (rate, 480);
            std::array<float, 480> left {}, right {};
            const auto block = [&] { process (stack, left, &right); };
            left[0] = right[0] = 1.0f;   // an impulse, then switch the delay off at once
            block();
            expect (stack.setEffectBypassed (FxType::Delay, true));
            float echo = 0.0f, late = 0.0f;
            for (int b = 0; b < 200; ++b)   // two seconds
            {
                left.fill (0.0f);
                right.fill (0.0f);
                block();
                const auto peak = std::abs (*std::max_element (left.begin(), left.end(), [] (float a, float x) { return std::abs (a) < std::abs (x); }));
                if (b >= 8 && b <= 12)
                    echo = std::max (echo, peak);   // first repeat near 100 ms
                if (b >= 150)
                    late = std::max (late, peak);
            }
            expectGreaterThan (echo, 0.1f, "the repeat after switching off still sounds");
            expectLessThan (late, 1.0e-4f, "and dies away");
            // new input no longer reaches the delay
            left.fill (0.0f);
            right.fill (0.0f);
            left[0] = right[0] = 1.0f;
            block();
            float after = 0.0f;
            for (int b = 0; b < 20; ++b)
            {
                left.fill (0.0f);
                right.fill (0.0f);
                block();
                for (const auto v : left)
                    after = std::max (after, std::abs (v));
            }
            expectLessThan (after, 1.0e-6f, "nothing new goes into a delay that is off");
            expect (stack.setEffectBypassed (FxType::Delay, false));   // and it wakes clean, allocation-free
            left.fill (0.5f);
            right.fill (0.5f);
            block();
            expect (std::all_of (left.begin(), left.end(), [] (float v) { return std::isfinite (v); }));
        }

        beginTest ("switching every slot on and off while playing is allocation-free");
        {
            MixerFxStack stack (trackChain());
            stack.prepare (48000.0, 128);
            std::array<float, 128> left {}, right {};
            for (int round = 0; round < 3; ++round)
                for (const auto type : trackChainOrder())
                    for (const bool off : { false, true })
                    {
                        {
                            allocguard::Scope guard;
                            stack.setEffectBypassed (type, off, type == FxType::Drive || type == FxType::Eq ? round % 2 : 0);
                        }
                        for (size_t i = 0; i < left.size(); ++i)
                            left[i] = right[i] = 0.2f * (float) std::sin (0.07 * (double) i);
                        process (stack, left, &right);
                        expect (std::isfinite (left[5]) && std::isfinite (right[127]));
                    }
            expectEquals (allocationsSeen, 0);
        }
    }

    template <size_t Samples>
    static void process (MixerFxStack& stack, std::array<float, Samples>& left, std::array<float, Samples>* right)
    {
        float* channels[] { left.data(), right->data() };
        allocguard::Scope guard;
        const auto before = allocguard::count();
        stack.process (channels, 2, (int) Samples);
        jassertquiet (allocguard::count() == before);
        if (allocguard::count() != before)
            ++allocationsSeen;
    }
    static inline int allocationsSeen = 0;
};


/** Presets that carry the board's switch table, and the saved default sound new projects start from. */
class BoardPresetsTest : public juce::UnitTest
{
public:
    BoardPresetsTest() : juce::UnitTest ("BoardPresets", "LoopMind") {}

    static BoardStomps::Table custom()
    {
        auto table = BoardStomps::appFromVar ({});
        table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::A] = TrackSlot::Phaser;
        table[(size_t) BoardMode::Pedalboard][(size_t) BoardSlot::Tap] = BoardStomps::pedalCode (PedalAim::DelayTime);
        table[(size_t) BoardMode::Loop][(size_t) BoardSlot::Stomp] = TrackSlot::Chorus;
        return table;
    }

    void runTest() override
    {
        beginTest ("preset JSON round-trips with and without the board's switch table");
        {
            const auto stack = FxPresets::factory()[2].stack;
            const auto table = custom();
            const auto with = FxPresets::fromJson (juce::JSON::parse (juce::JSON::toString (
                FxPresets::toJson ("With board", stack, {}, BoardStomps::toVar (table)))));
            expect (with.has_value());
            if (with)
            {
                expect (with->board.isObject());
                expect (BoardStomps::fromVar (with->board) == table);
                expect (with->stack == stack);
            }
            const auto without = FxPresets::fromJson (juce::JSON::parse (juce::JSON::toString (FxPresets::toJson ("Plain", stack))));
            expect (without.has_value() && ! without->board.isObject());
            expect (! FxPresets::fromJson (juce::JSON::parse ("{\"format\":\"loopmind-fx-preset\",\"version\":1,\"name\":\"Old\",\"fx\":[],\"board\":\"junk\"}"))->board.isObject());

            const auto root = tempFolder ("LoopMindBoardPresets_");
            const auto folder = root.getChildFile ("presets");
            juce::String error;
            expect (FxPresets::saveUser (folder, "Kept", stack, error, nullptr, {}, BoardStomps::toVar (table)), error);
            expect (FxPresets::saveUser (folder, "Plain", stack, error), error);
            const auto user = FxPresets::loadUser (folder);
            expectEquals ((int) user.size(), 2);
            for (const auto& preset : user)
                expect (preset.board.isObject() == (preset.name == "Kept"), preset.name);
            root.deleteRecursively();
        }

        beginTest ("recalling a preset with a board applies its table; one without leaves the switches alone");
        {
            const auto root = tempFolder ("LoopMindBoardPresets_");
            const auto folder = root.getChildFile ("presets");
            const auto stack = FxPresets::factory()[1].stack;
            juce::String error;
            // an older preset file: no "board" field at all
            expect (FxPresets::saveUser (folder, "A old", stack, error), error);
            expect (FxPresets::saveUser (folder, "B new", stack, error, nullptr, {}, BoardStomps::toVar (custom())), error);

            Rig r;
            ProjectInfo project;
            ProjectIO::installTrackChains (*r.engine, project);
            BoardController controller (*r.engine, project, folder);
            int saved = 0;
            controller.onBoardChanged = [&saved] { ++saved; };
            const auto before = r.engine->stompAssignments();
            expect (before == BoardStomps::appFromVar ({}));

            const auto bankOf = [&controller] (const juce::String& name)
            {
                for (size_t i = 0; i < controller.presetList().size(); ++i)
                    if (controller.presetList()[i].name == name)
                        return std::pair { Engine::kNumEffectsBanks + (int) i / 4, (int) i % 4 };
                return std::pair { -1, -1 };
            };
            const auto old = bankOf ("A old");
            controller.recall (old.second, old.first);
            expect (project.inputFx == stack);
            expect (r.engine->stompAssignments() == before && saved == 0, "an old preset leaves the switches alone");

            const auto fresh = bankOf ("B new");
            controller.recall (fresh.second, fresh.first);
            expect (r.engine->stompAssignments() == custom());
            expectEquals (saved, 1);   // the app saves its settings from this hook
            // the factory presets never touch the table either
            controller.recall (0, 0);
            expect (r.engine->stompAssignments() == custom() && saved == 1);
            // the mixer's Presets menu (Input strip) recalls through the board: the table comes too
            r.engine->setStompAssignments (BoardStomps::appFromVar ({}));
            for (const auto& preset : controller.presetList())
                if (preset.name == "B new")
                    controller.recallPreset (preset);
            expect (r.engine->stompAssignments() == custom(), "the mixer's Presets menu brings the switch table");
            expect (project.inputFx == stack);
            expectEquals (saved, 2);
            root.deleteRecursively();
        }

        beginTest ("Save preset stores the live sound and the table; overwriting and factory names");
        {
            const auto root = tempFolder ("LoopMindBoardPresets_");
            const auto folder = root.getChildFile ("presets");
            Rig r;
            ProjectInfo project;
            ProjectIO::installTrackChains (*r.engine, project);
            BoardController controller (*r.engine, project, folder);
            controller.loadStartupSound();
            r.engine->setStompAssignments (custom());
            juce::StringArray messages;
            controller.onStatus = [&messages] (const juce::String& m) { messages.add (m); };

            expectEquals (controller.suggestedPresetName(), juce::String ("My Clean"));   // a factory sound: not its own name
            juce::String error;
            expect (! controller.savePreset ("clean", error) && error.contains ("factory"));
            expect (! controller.userPresetExists ("Mine"));
            expect (controller.savePreset ("Mine", error), error);
            expect (controller.userPresetExists ("Mine"));
            expect (messages.joinIntoString (" ").contains ("Saved preset Mine"));
            expectEquals (controller.soundName(), juce::String ("Mine"));

            const auto loaded = FxPresets::loadUser (folder);
            expectEquals ((int) loaded.size(), 1);
            if (! loaded.empty())
            {
                expect (loaded[0].stack == project.inputFx);
                expect (BoardStomps::fromVar (loaded[0].board) == custom());
            }
            bool listed = false;
            for (const auto& preset : controller.presetList())
                listed = listed || preset.name == "Mine";
            expect (listed, "the saved preset is in the banks' list");
            expect (controller.savePreset ("Mine", error), "saving again overwrites");
            expectEquals ((int) FxPresets::loadUser (folder).size(), 1);
            root.deleteRecursively();
        }

        beginTest ("a saved default replaces the factory Clean on new projects (sound and switches); not a listed preset");
        {
            const auto root = tempFolder ("LoopMindBoardPresets_");
            const auto folder = root.getChildFile ("presets");
            juce::String error;
            const auto cleanStack = FxPresets::factory()[0].stack;

            {   // none saved: the factory Clean, switches untouched
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                expect (! controller.hasSavedDefault());
                expect (controller.loadStartupSound());
                expect (project.inputFx == cleanStack);
                expect (r.engine->stompAssignments() == BoardStomps::appFromVar ({}));
            }
            {   // a default from a Crunch-like live sound with custom switches
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                FxPresets::applyToInput (*r.engine, project, FxPresets::factory()[1].stack);
                r.engine->setStompAssignments (custom());
                expect (controller.saveAsDefault (error), error);
                expect (controller.hasSavedDefault());
                expect (FxPresets::defaultFile (folder).getParentDirectory() == root, "beside the presets folder");
                expect (FxPresets::loadUser (folder).empty() && FxPresets::all (folder).size() == FxPresets::factory().size(),
                        "the default is not listed as a preset");
            }
            {   // a new project: the default's sound and switches
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                int saved = 0;
                controller.onBoardChanged = [&saved] { ++saved; };
                expect (controller.loadStartupSound (true));
                expect (project.inputFx == FxPresets::factory()[1].stack);
                expect (r.engine->stompAssignments() == custom() && saved == 1);
                expectEquals (controller.soundName(), juce::String ("Default"));
            }
            {   // the app opening: the default's sound, the switches stay as the settings left them
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                int saved = 0;
                controller.onBoardChanged = [&saved] { ++saved; };
                expect (controller.loadStartupSound());
                expect (project.inputFx == FxPresets::factory()[1].stack);
                expect (r.engine->stompAssignments() == BoardStomps::appFromVar ({}) && saved == 0);
            }
            {   // an unreadable default falls back to the factory Clean
                FxPresets::defaultFile (folder).replaceWithText ("{ not json");
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                expect (controller.loadStartupSound());
                expect (project.inputFx == cleanStack);
                expect (r.engine->stompAssignments() == BoardStomps::appFromVar ({}));
            }
            {   // restore the factory default: the file goes, Clean is back
                Rig r;
                ProjectInfo project;
                ProjectIO::installTrackChains (*r.engine, project);
                BoardController controller (*r.engine, project, folder);
                FxPresets::applyToInput (*r.engine, project, FxPresets::factory()[2].stack);
                expect (controller.saveAsDefault (error), error);
                expect (controller.restoreFactoryDefault (error), error);
                expect (! controller.hasSavedDefault() && ! FxPresets::defaultFile (folder).existsAsFile());
                expect (controller.restoreFactoryDefault (error), "restoring with none saved is fine");
                FxPresets::applyToInput (*r.engine, project, trackChain());
                expect (controller.loadStartupSound() && project.inputFx == cleanStack);
            }
            root.deleteRecursively();
        }

        beginTest ("an edit in the mixer keeps what the board, the pedal and TAP set on the live chain");
        {
            Rig r;
            ProjectInfo project;
            ProjectIO::installTrackChains (*r.engine, project);
            FxPresets::applyToInput (*r.engine, project, trackChain());
            r.block (64);
            auto* live = dynamic_cast<MixerFxStack*> (r.engine->getInputChain());
            expect (live != nullptr);
            if (live == nullptr)
                return;
            // TAP sets the delay time, the board switches the delay on, the VOL / wah pedal moves the wah
            live->setEffectParameter (FxType::Delay, DelayParam::Time, 500.0f);
            live->setEffectBypassed (FxType::Delay, false);
            live->setWahPosition (0.8f);
            r.block (64);
            const auto delay = (size_t) TrackSlot::Delay, wah = (size_t) TrackSlot::Wah;
            expect (project.inputFx[delay].values[DelayParam::Time] != 500.0f, "(the project's copy does not have them yet)");

            // what the mixer does before an edit: take the live settings, then change one knob
            auto edited = ProjectIO::withLiveSettings (project.inputFx, r.engine->getInputChain());
            expectEquals (edited[delay].values[DelayParam::Time], 500.0f);
            expect (! edited[delay].bypassed);
            expectWithinAbsoluteError (edited[wah].values[0], 0.8f, 1.0e-6f);
            edited[(size_t) TrackSlot::Reverb].mix = 0.5f;
            FxPresets::applyToInput (*r.engine, project, edited);
            r.block (64);
            const auto after = live->readSlot (TrackSlot::Delay);
            expect (after.has_value() && after->values[DelayParam::Time] == 500.0f && ! after->bypassed,
                    "the edit wrote the stack back without reverting TAP or the switch");
        }
    }
};

FxPresetTest fxPresetTest;
BoardPresetsTest boardPresetsTest;
TrackChainTest trackChainTest;
TrackChainCpuTest trackChainCpuTest;
DuplicateTrackTest duplicateTrackTest;
LegacyProjectFxTest legacyProjectFxTest;
} // namespace
