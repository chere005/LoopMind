#include "TestRig.h"
#include "model/FxPresets.h"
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

        beginTest ("applying a preset replaces the live stack, or the scene's own stack");
        {
            Rig r;
            ProjectInfo info;
            ProjectIO::installTrackChains (*r.engine, info);
            const auto* before = r.engine->getTrackChain (0);
            const auto& lead = FxPresets::factory()[2];
            FxPresets::applyToTrack (*r.engine, info, 0, 0, lead.stack);
            expect (info.trackFx[0] == lead.stack);
            const auto* live = dynamic_cast<const MixerFxStack*> (r.engine->getTrackChain (0));
            expect (live != nullptr && live->currentConfig() == lead.stack);
            expect (live == before, "a preset is applied in place: same slots, nothing rebuilt");

            info.sceneTrackFx[0][1] = trackChain();
            const auto& clean = FxPresets::factory()[0];
            FxPresets::applyToTrack (*r.engine, info, 0, 1, clean.stack);
            expect (info.sceneTrackFx[0][1] == clean.stack);
            expect (info.trackFx[0] == lead.stack);
            expect (r.engine->getSceneTrackChain (0, 1) != nullptr);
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
        beginTest ("duplicating copies the FX stacks and track settings onto a new empty track");
        {
            Rig r (48000.0, 2.0, 0, 2);
            ProjectInfo info;
            info.trackNames[1] = "Lead gtr";
            info.trackFx[1] = FxPresets::factory()[2].stack;
            info.sceneTrackFx[1][2] = FxStackConfig { defaultFxSlot (FxType::Wah) };
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1);
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1, 2);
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
            expect (info.sceneTrackFx[2][2].has_value() && info.sceneTrackFx[2][2]->front().type == FxType::Wah);
            expect (r.engine->getSceneTrackChain (2, 2) != nullptr);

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
            // every stack is rebuilt as the full track chain, each effect on its slot
            expect (isTrackChain (info.trackFx[0]));
            if (isTrackChain (info.trackFx[0]))
            {
                const auto& drive = info.trackFx[0][TrackSlot::Drive1];
                expect (! drive.bypassed);
                expectEquals (drive.values[0], 14.0f);
                expect (info.trackFx[0][TrackSlot::Delay].bypassed);
                expectEquals (info.trackFx[0][TrackSlot::Delay].values[0], 300.0f);
                expectEquals (fxActiveCount (info.trackFx[0]), 1);
            }
            expect (info.sceneTrackFx[0][1].has_value() && isTrackChain (*info.sceneTrackFx[0][1])
                    && ! (*info.sceneTrackFx[0][1])[TrackSlot::Wah].bypassed);
            expect (dynamic_cast<MixerFxStack*> (r.engine->getTrackChain (0)) != nullptr);
            for (int t = 0; t < kMaxTracks; ++t)   // every track's chain is installed
                expect (dynamic_cast<MixerFxStack*> (r.engine->getTrackChain (t)) != nullptr);

            // An unknown type is skipped; a short value list keeps the remaining defaults.
            expect (isTrackChain (info.trackFx[1]));
            if (isTrackChain (info.trackFx[1]))
            {
                const auto& amp = info.trackFx[1][TrackSlot::Amp];
                const auto defaults = defaultFxSlot (FxType::Amp);
                expect (amp.type == FxType::Amp);
                expectEquals (amp.values[AmpParam::Voicing], 2.0f);
                expectEquals (amp.values[AmpParam::Gain], 7.0f);
                expectEquals (amp.values[AmpParam::Master], defaults.values[AmpParam::Master]);
            }
            expect (info.fxNotes.isEmpty());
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
            const auto& chain = info.trackFx[0];
            expect (isTrackChain (chain));
            if (isTrackChain (chain))
            {
                expect (chain[TrackSlot::Drive1].bypassed && chain[TrackSlot::Drive1].values[0] == 10.0f);
                expect (! chain[TrackSlot::Drive2].bypassed && chain[TrackSlot::Drive2].values[0] == 20.0f);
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
            expect (again.trackFx[0] == chain && again.fxNotes.isEmpty());
            expectEquals (r.callbackAllocations, 0LL);
            folder.deleteRecursively();
        }
    }
};

class TrackChainTest : public juce::UnitTest
{
public:
    TrackChainTest() : juce::UnitTest ("TrackChain", "Mixer FX") {}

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
            const auto* live = r.engine->getTrackChain (0);
            const std::map<juce::String, std::vector<int>> on {
                { "Clean", { TrackSlot::Compressor, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Room, TrackSlot::Reverb } },
                { "Crunch", { TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Room, TrackSlot::Reverb } },
                { "Lead", { TrackSlot::Drive1, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Eq1, TrackSlot::Eq2, TrackSlot::Delay, TrackSlot::Room, TrackSlot::Reverb } },
                { "Ambient", { TrackSlot::Compressor, TrackSlot::Amp, TrackSlot::Cab, TrackSlot::Chorus, TrackSlot::Delay, TrackSlot::Room, TrackSlot::Reverb } } };
            for (const auto& preset : FxPresets::factory())
            {
                FxPresets::applyToTrack (*r.engine, info, 0, -1, preset.stack);
                const auto& chain = info.trackFx[0];
                expect (isTrackChain (chain), preset.name);
                expect (r.engine->getTrackChain (0) == live, preset.name + " applied in place");
                std::vector<int> active;
                for (int i = 0; i < (int) chain.size(); ++i)
                    if (! chain[(size_t) i].bypassed)
                        active.push_back (i);
                expect (on.count (preset.name) == 1 && active == on.at (preset.name), preset.name);
                // the slots it leaves off keep their defaults
                expect (chain[TrackSlot::Phaser] == trackChain()[TrackSlot::Phaser], preset.name);
                r.run (256);
            }
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("switched-off slots cost next to nothing; the whole chain off is the input");
        {
            auto ampCab = FxStackConfig { defaultFxSlot (FxType::Amp), defaultFxSlot (FxType::Cab) };
            auto chain = trackChain();
            chain[TrackSlot::Amp].bypassed = false;
            chain[TrackSlot::Cab].bypassed = false;
            const auto alone = timeStack (ampCab, 4.0), inChain = timeStack (chain, 4.0), allOff = timeStack (trackChain(), 4.0);
            logMessage ("Amp + Cab alone " + juce::String (alone * 1000.0, 1) + " ms, in the full chain "
                        + juce::String (inChain * 1000.0, 1) + " ms, chain all off " + juce::String (allOff * 1000.0, 1) + " ms (4 s of audio)");
            expectLessThan (inChain, alone * 1.3 + 0.002);
            expectLessThan (allOff, alone * 0.1 + 0.002);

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

FxPresetTest fxPresetTest;
TrackChainTest trackChainTest;
DuplicateTrackTest duplicateTrackTest;
LegacyProjectFxTest legacyProjectFxTest;
} // namespace
