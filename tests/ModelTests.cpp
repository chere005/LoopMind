#include "TestRig.h"
#include "model/AppSettings.h"
#include "model/Project.h"

using namespace lm;
using namespace lmtest;

class ProjectRoundTripTest : public juce::UnitTest
{
public:
    ProjectRoundTripTest() : juce::UnitTest ("ProjectRoundTrip", "LoopMind") {}

    void runTest() override
    {
        const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                .getChildFile ("LoopMindTest_" + juce::Uuid().toString());

        beginTest ("save project folder (JSON + 32-bit float WAV)");
        const int64_t len = 12345;
        std::vector<float> l ((size_t) len), rch ((size_t) len);
        for (int64_t i = 0; i < len; ++i)
        {
            l[(size_t) i] = std::sin ((float) i * 0.01f) * 0.8f;
            rch[(size_t) i] = (float) (i % 100) / 100.0f - 0.5f;
        }

        ProjectInfo info;
        {
            Rig r;
            r.post (Command::Type::SetGridSize, 5, 6);
            r.post (Command::Type::SetMode, 0, 0, (int) LoopMode::Tempo);
            r.post (Command::Type::SetTempo, 0, 0, 0, 97.0);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Beat);
            r.post (Command::Type::SetTimeSignature, 0, 0, 7, 0.0, 8);
            r.post (Command::Type::SetMetronome, 0, 0, 1);
            r.post (Command::Type::SetMetronomeLevel, 0, 0, 0, 0.6);
            r.post (Command::Type::SetMetronomeAccentLevel, 0, 0, 0, 3.0);
            r.post (Command::Type::SetMetronomeSubdivisionLevel, 0, 0, 0, -21.0);
            r.post (Command::Type::SetMetronomeBeat, 2, 0, (int) MetronomeBeat::Silent);
            r.post (Command::Type::SetMetronomeSubdivision, 0, 0, (int) MetronomeSubdivision::Sixteenths);
            r.post (Command::Type::SetMetronomeSound, 0, 0, (int) MetronomeSound::Wood);
            r.post (Command::Type::SetMetronomeTiming, 0, 0, (int) MetronomeTiming::RecordingAndOverdub);
            const float* ptrs[2] = { l.data(), rch.data() };
            expect (r.engine->installClip (1, 2, ptrs, 2, len, 0.0, 3));
            auto& tp = r.engine->trackParams (1);
            tp.volume.store (0.7f);
            tp.pan.store (-0.3f);
            tp.stereoInput.store (true);
            tp.printFx.store (false);
            tp.monitor.store (false);
            tp.inputTrim.store (1.5f);
            tp.outputBus.store (2);
            tp.sendBus.store (3);
            tp.sendLevel.store (0.25f);
            expect (r.engine->setBusOutputBus (2, 3));
            r.engine->busParams (2).volume.store (0.8f);
            r.engine->busParams (3).outputChannel.store (2);
            r.engine->outputParams (1).mute.store (true);
            r.engine->setMasterVolume (0.9f);
            r.run (64);
            expect (r.state (1, 2) == ClipState::Stopped);

            info.trackNames[1] = "Guitar";
            info.sceneNames[2] = "Chorus";
            info.clipNames[1][2] = "riff";
            info.busNames[2] = "Guitar group";
            info.trackFx[1] = { defaultFxSlot (FxType::Drive), defaultFxSlot (FxType::Delay) };
            info.trackFx[1][0].bypassed = true;
            info.trackFx[1][1].mix = 0.33f;
            info.busFx[2] = { defaultFxSlot (FxType::HighPass) };
            info.outputFx[1] = { defaultFxSlot (FxType::Gain) };
            info.applyFxStack (*r.engine, MixerStripKind::Track, 1);
            info.applyFxStack (*r.engine, MixerStripKind::Bus, 2);
            info.applyFxStack (*r.engine, MixerStripKind::Output, 1);

            juce::String error;
            expect (ProjectIO::save (*r.engine, info, folder, error), error);
            expect (folder.getChildFile (ProjectIO::kProjectFileName).existsAsFile());
            // each save writes new, uniquely named WAVs (the previous save stays intact until the JSON swap)
            expectEquals (folder.getChildFile ("audio").findChildFiles (juce::File::findFiles, false, "t2_s3_*.wav").size(), 1);
        }

        beginTest ("load restores clips, names and settings");
        {
            Rig r;
            ProjectInfo loaded;
            juce::String error;
            expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
            r.run (64);

            expect (r.state (1, 2) == ClipState::Stopped);
            expectEquals ((juce::int64) r.length (1, 2), (juce::int64) len);
            expectEquals (r.slot (1, 2).channels.load(), 2);
            expectEquals (r.slot (1, 2).layerCount.load(), 3);
            int bad = 0;
            for (int64_t i = 0; i < len; ++i)
                if (r.sample (1, 2, i, 0) != l[(size_t) i] || r.sample (1, 2, i, 1) != rch[(size_t) i])
                    ++bad;
            expectEquals (bad, 0);

            const auto& ts = r.engine->transport();
            expectEquals (ts.numTracks.load(), 5);
            expectEquals (ts.numScenes.load(), 6);
            expectWithinAbsoluteError (ts.bpm.load(), 97.0, 1.0e-9);
            expectEquals (ts.mode.load(), (int) LoopMode::Tempo);
            expectEquals (ts.quantize.load(), (int) Quantize::Beat);
            expectEquals (ts.numerator.load(), 7);
            expectEquals (ts.denominator.load(), 8);
            expect (ts.metronomeOn.load());
            expectEquals (ts.metronomeLevel.load(), 0.6f);
            expectEquals (ts.metronomeAccentDb.load(), 3.0f);
            expectEquals (ts.metronomeSubdivisionDb.load(), -21.0f);
            expect (ts.metronomeBeats[2].load() == MetronomeBeat::Silent);
            expect (ts.metronomeSubdivision.load() == MetronomeSubdivision::Sixteenths);
            expect (ts.metronomeSound.load() == MetronomeSound::Wood);
            expect (ts.metronomeTiming.load() == MetronomeTiming::RecordingAndOverdub);
            expectEquals ((juce::int64) ts.masterLength.load(), (juce::int64) len);
            expectEquals (loaded.trackNames[1], juce::String ("Guitar"));
            expectEquals (loaded.sceneNames[2], juce::String ("Chorus"));
            expectEquals (loaded.clipNames[1][2], juce::String ("riff"));
            const auto& tp = r.engine->trackParams (1);
            expectWithinAbsoluteError (tp.volume.load(), 0.7f, 1.0e-6f);
            expectWithinAbsoluteError (tp.pan.load(), -0.3f, 1.0e-6f);
            expect (tp.stereoInput.load());
            expect (! tp.printFx.load());
            expect (! tp.monitor.load());
            expectEquals (tp.inputTrim.load(), 1.5f);
            expectEquals (tp.outputBus.load(), 2);
            expectEquals (tp.sendBus.load(), 3);
            expectEquals (tp.sendLevel.load(), 0.25f);
            expectEquals (loaded.busNames[2], juce::String ("Guitar group"));
            expectEquals (r.engine->getBusOutputBus (2), 3);
            expectWithinAbsoluteError (r.engine->busParams (2).volume.load(), 0.8f, 1.0e-6f);
            expectEquals (r.engine->busParams (3).outputChannel.load(), 2);
            expect (r.engine->outputParams (1).mute.load());
            expectWithinAbsoluteError (r.engine->getMasterVolume(), 0.9f, 1.0e-6f);
            expectEquals ((int) loaded.trackFx[1].size(), 2);
            if (loaded.trackFx[1].size() == 2)
            {
                expect (loaded.trackFx[1][0].type == FxType::Drive);
                expect (loaded.trackFx[1][0].bypassed);
                expect (loaded.trackFx[1][1].type == FxType::Delay);
                expectWithinAbsoluteError (loaded.trackFx[1][1].mix, 0.33f, 1.0e-6f);
            }
            expect (dynamic_cast<MixerFxStack*> (r.engine->getTrackChain (1)) != nullptr);
            expect (dynamic_cast<MixerFxStack*> (r.engine->getBusChain (2)) != nullptr);
            expect (dynamic_cast<MixerFxStack*> (r.engine->getOutputChain (1)) != nullptr);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("legacy projects identify one layer and use direct hardware routes by default");
        {
            const auto manifest = folder.getChildFile (ProjectIO::kProjectFileName);
            const auto root = juce::JSON::parse (manifest.loadFileAsString());
            auto clips = root.getProperty ("clips", {});
            auto* array = clips.getArray();
            expect (array != nullptr && array->size() == 1);
            if (array != nullptr && array->size() == 1)
            {
                array->getReference (0).getDynamicObject()->removeProperty ("layers");
                root.getDynamicObject()->removeProperty ("mixer");
                auto tracks = root.getProperty ("tracks", {});
                auto* track = tracks.getArray()->getReference (1).getDynamicObject();
                for (const auto* field : { "inputTrim", "outputBus", "sendBus", "sendLevel", "fx" })
                    track->removeProperty (field);
                expect (manifest.replaceWithText (juce::JSON::toString (root)));

                Rig r;
                ProjectInfo loaded;
                juce::String error;
                expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
                r.run (64);
                expectEquals (r.slot (1, 2).layerCount.load(), 1);
                expectEquals (r.engine->trackParams (1).inputTrim.load(), 1.0f);
                expectEquals (r.engine->trackParams (1).outputBus.load(), kMixerHardware);
                expect (loaded.trackFx[1].empty());
            }
        }

        beginTest ("app settings round trip incl. MIDI mappings");
        {
            MidiMapping m;
            m.bind (Target::action (Action::CycleTrack2), { MidiBinding::Type::CC, 1, 81, TriggerMode::AnyChange }, BoardSlot::B);
            AppSettings s;
            s.calibrationMs = -3.5;
            s.wantedMidiInputs.add ("usb-fbv-id");
            s.midiMappings = m.toVar();
            s.hasMetronomeRoutes = true;
            s.metronomeRouteDevice = "Scarlett 18i20";
            s.metronomeRoutes = defaultMetronomeRoutes (6);
            s.metronomeRoutes[2] = { 2, 1, -9.0f, true };
            const auto file = folder.getChildFile ("settings.json");
            expect (s.save (file));

            AppSettings s2;
            expect (s2.load (file));
            expectWithinAbsoluteError (s2.calibrationMs, -3.5, 1.0e-9);
            expect (s2.wantedMidiInputs.contains ("usb-fbv-id"));
            expect (s2.hasMetronomeRoutes);
            expectEquals (s2.metronomeRouteDevice, juce::String ("Scarlett 18i20"));
            expectEquals (s2.metronomeRoutes[0].channel, 6);
            expectEquals (s2.metronomeRoutes[0].channels, 2);
            expectEquals (s2.metronomeRoutes[2].channel, 2);
            expectEquals (s2.metronomeRoutes[2].channels, 1);
            expectEquals (s2.metronomeRoutes[2].levelDb, -9.0f);
            expect (s2.metronomeRoutes[2].enabled);
            expect (! s2.metronomeRoutes[1].enabled);
            MidiMapping m2;
            m2.fromVar (s2.midiMappings);
            const auto e = m2.getEntry (m2.findBoardEntry (BoardSlot::B));
            expect (e.valid);
            expect (e.target == Target::action (Action::CycleTrack2));
            expect (e.binding.mode == TriggerMode::AnyChange);
            expectEquals ((int) e.binding.number, 81);
        }

        beginTest ("each interface keeps its click destinations after switching and restarting");
        {
            AppSettings devices;
            expect (devices.selectMetronomeRoutes ("First interface", defaultMetronomeRoutes (6)));
            devices.setMetronomeRoute (0, { 4, 2, -5.0f, true });
            expect (devices.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (devices.metronomeRoutes[0].channel, 2);
            devices.setMetronomeRoute (0, { 5, 1, -13.0f, true });
            const auto file = folder.getChildFile ("devices.json");
            expect (devices.save (file));

            AppSettings reloaded;
            expect (reloaded.load (file));
            expect (! reloaded.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 5);
            expect (reloaded.selectMetronomeRoutes ("First interface", defaultMetronomeRoutes (6)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 4);
            expectEquals (reloaded.metronomeRoutes[0].levelDb, -5.0f);
            expect (reloaded.selectMetronomeRoutes ("Second interface", defaultMetronomeRoutes (2)));
            expectEquals (reloaded.metronomeRoutes[0].channel, 5);
            expectEquals (reloaded.metronomeRoutes[0].channels, 1);
            expectEquals (reloaded.metronomeRoutes[0].levelDb, -13.0f);
        }

        beginTest ("v0 settings retain the selected stereo output for migration");
        {
            const auto file = folder.getChildFile ("legacySettings.json");
            expect (file.replaceWithText (R"({"metronomeOutput":4})"));
            AppSettings legacy;
            expect (legacy.load (file));
            expect (! legacy.hasMetronomeRoutes);
            expectEquals (legacy.metronomeOutput, 4);
        }

        folder.deleteRecursively();
    }
};

static ProjectRoundTripTest projectRoundTripTest;
