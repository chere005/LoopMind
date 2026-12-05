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
            const float* ptrs[2] = { l.data(), rch.data() };
            expect (r.engine->installClip (1, 2, ptrs, 2, len));
            auto& tp = r.engine->trackParams (1);
            tp.volume.store (0.7f);
            tp.pan.store (-0.3f);
            tp.stereoInput.store (true);
            tp.printFx.store (false);
            tp.monitor.store (false);
            r.run (64);
            expect (r.state (1, 2) == ClipState::Stopped);

            info.trackNames[1] = "Guitar";
            info.sceneNames[2] = "Chorus";
            info.clipNames[1][2] = "riff";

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
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("app settings round trip incl. MIDI mappings");
        {
            MidiMapping m;
            m.bind (Target::action (Action::CycleTrack2), { MidiBinding::Type::CC, 1, 81, TriggerMode::AnyChange }, BoardSlot::B);
            AppSettings s;
            s.calibrationMs = -3.5;
            s.wantedMidiInputs.add ("usb-fbv-id");
            s.midiMappings = m.toVar();
            const auto file = folder.getChildFile ("settings.json");
            expect (s.save (file));

            AppSettings s2;
            expect (s2.load (file));
            expectWithinAbsoluteError (s2.calibrationMs, -3.5, 1.0e-9);
            expect (s2.wantedMidiInputs.contains ("usb-fbv-id"));
            MidiMapping m2;
            m2.fromVar (s2.midiMappings);
            const auto e = m2.getEntry (m2.findBoardEntry (BoardSlot::B));
            expect (e.valid);
            expect (e.target == Target::action (Action::CycleTrack2));
            expect (e.binding.mode == TriggerMode::AnyChange);
            expectEquals ((int) e.binding.number, 81);
        }

        folder.deleteRecursively();
    }
};

static ProjectRoundTripTest projectRoundTripTest;
