// VOX: a Loops track's vocal chain and the Vocoder (docs/INPUT-FX.md "Vocal FX").

#include "TestRig.h"
#include "engine/Vocoder.h"
#include "instruments/KeyboardLayouts.h"
#include "model/BoardController.h"
#include "model/InstrumentTracks.h"
#include "model/Project.h"
#include "model/VocalStyles.h"

#include <cmath>
#include <numbers>

namespace
{
using namespace lmtest;

constexpr double kTau = 2.0 * std::numbers::pi;

/** Something like a sung vowel: the harmonics of `pitch` under two formants. */
float vowel (int64_t i, double pitch, double rate, double f1 = 700.0, double f2 = 1200.0)
{
    double sum = 0.0;
    for (int h = 1; h * pitch < 5000.0; ++h)
    {
        const auto f = h * pitch;
        const auto near = [f] (double centre) { const auto d = (f - centre) / 160.0; return 1.0 / (1.0 + d * d); };
        sum += (near (f1) + 0.6 * near (f2) + 0.02) * std::sin (kTau * f * (double) i / rate);
    }
    return (float) (0.12 * sum);
}

/** Level of `x` at `hz` (Goertzel, Hann window). */
double levelAt (const std::vector<float>& x, double hz, double rate)
{
    double re = 0.0, im = 0.0;
    for (size_t i = 0; i < x.size(); ++i)
    {
        const auto window = 0.5 - 0.5 * std::cos (kTau * (double) i / (double) x.size());
        re += window * x[i] * std::cos (kTau * hz * (double) i / rate);
        im += window * x[i] * std::sin (kTau * hz * (double) i / rate);
    }
    return 4.0 * std::sqrt (re * re + im * im) / (double) x.size();
}

double rms (const std::vector<float>& x)
{
    double sum = 0.0;
    for (const auto v : x) sum += (double) v * v;
    return std::sqrt (sum / (double) std::max<size_t> (1, x.size()));
}

/** A second of `input` through `stack`, after half a second to settle. */
std::vector<float> through (InputProcessor& stack, double rate, const std::function<float (int64_t)>& input)
{
    std::vector<float> result;
    std::vector<float> l (64), r (64);
    const auto settle = (int64_t) (0.5 * rate), end = (int64_t) (1.5 * rate);
    for (int64_t at = 0; at < end; at += 64)
    {
        for (int i = 0; i < 64; ++i)
            l[(size_t) i] = r[(size_t) i] = input (at + i);
        float* data[] { l.data(), r.data() };
        stack.process (data, 2, 64);
        if (at >= settle)
            result.insert (result.end(), l.begin(), l.end());
    }
    return result;
}

FxSlotConfig vocoderSlot (int key, int chord, int octave)
{
    auto slot = defaultFxSlot (FxType::Vocoder);
    slot.values[VocoderParam::Key] = (float) key;
    slot.values[VocoderParam::Chord] = (float) chord;
    slot.values[VocoderParam::Octave] = (float) octave;
    slot.values[VocoderParam::Consonants] = 0.0f;
    return slot;
}

double hz (int note) { return 440.0 * std::exp2 ((note - 69) / 12.0); }

struct VocalFxTest final : juce::UnitTest
{
    VocalFxTest() : juce::UnitTest ("VocalFx", "LoopMind") {}

    void runTest() override
    {
        beginTest ("the Vocoder speaks on its own note, at about the voice's level, at every rate");
        for (const double rate : { 44100.0, 48000.0, 96000.0 })
        {
            MixerFxStack stack ({ vocoderSlot (9, 0, 2) });   // A2, 110 Hz
            stack.prepare (rate, 64);
            const auto voice = [rate] (int64_t i) { return vowel (i, 147.0, rate); };
            const auto out = through (stack, rate, voice);
            std::vector<float> dry;
            for (int64_t i = 0; i < (int64_t) rate; ++i) dry.push_back (voice (i));
            double synth = 0.0, sung = 0.0;
            for (int h = 4; h <= 9; ++h)
            {
                // the two oscillators sit 4 cents either side of the note
                synth = std::max (synth, levelAt (out, 110.0 * h * 0.9977, rate));
                sung = std::max (sung, levelAt (out, 147.0 * h, rate));
            }
            expect (synth > 4.0 * sung, "the synth's pitch, not the voice's: " + juce::String (synth) + " / " + juce::String (sung));
            const auto db = 20.0 * std::log10 (rms (out) / rms (dry));
            logMessage ("vocoder level at " + juce::String (rate) + ": " + juce::String (db, 1) + " dB");
            expect (std::abs (db) < 5.0, "level against the voice: " + juce::String (db, 1) + " dB");
        }

        beginTest ("the vowel comes through: two vowels give two spectra");
        {
            const auto balance = [this] (double f1, double f2)
            {
                MixerFxStack stack ({ vocoderSlot (0, 3, 3) });
                stack.prepare (48000.0, 64);
                const auto out = through (stack, 48000.0, [=] (int64_t i) { return vowel (i, 140.0, 48000.0, f1, f2); });
                double low = 0.0, high = 0.0;
                for (int note : { 48, 52, 55, 60 })
                    for (int h = 1; h < 24; ++h)
                    {
                        const auto f = hz (note) * h * 0.9977;
                        if (f < 600.0) low += levelAt (out, f, 48000.0);
                        else if (f > 1500.0 && f < 3000.0) high += levelAt (out, f, 48000.0);
                    }
                expect (low > 0.0);
                return high / low;
            };
            expect (balance (300.0, 2300.0) > 3.0 * balance (400.0, 800.0), "ee is brighter than oh");
        }

        beginTest ("silence in, silence out, and a chord change or a loud voice never clicks or blows up");
        {
            MixerFxStack stack ({ vocoderSlot (0, 4, 3) });
            stack.prepare (48000.0, 64);
            expect (rms (through (stack, 48000.0, [] (int64_t) { return 0.0f; })) < 1.0e-6);
            auto last = 0.0f, jump = 0.0f, steady = 0.0f;
            std::vector<float> l (64), r (64);
            const auto before = allocguard::count();
            for (int block = 0; block < 1500; ++block)
            {
                for (int i = 0; i < 64; ++i)
                    l[(size_t) i] = r[(size_t) i] = 2.0f * vowel (block * 64 + i, 150.0, 48000.0);
                float* data[] { l.data(), r.data() };
                {
                    allocguard::Scope guard;
                    if (block >= 750 && block % 25 == 0)
                        stack.setEffectParameter (FxType::Vocoder, VocoderParam::Chord, (float) (block / 25 % kNumVocoderChords));
                    stack.process (data, 2, 64);
                }
                for (const auto v : l)
                {
                    expect (std::isfinite (v));
                    auto& most = block < 750 ? steady : jump;
                    if (block > 200) most = std::max (most, std::abs (v - last));
                    last = v;
                }
            }
            expectEquals (allocguard::count() - before, 0LL);
            expect (jump < 2.5f * steady, "largest step " + juce::String (jump) + ", without changes " + juce::String (steady));
        }

        beginTest ("every style is the whole vocal chain with settings in range, and its names are its own");
        {
            juce::StringArray names;
            for (const auto& style : VocalStyles::all())
            {
                expect (isVocalChain (style.stack), style.name);
                MixerFxStack stack (style.stack);
                expect (stack.currentConfig() == style.stack, juce::String (style.name) + " has a value out of range");
                expect (names.addIfNotAlreadyThere (style.name));
                stack.prepare (48000.0, 64);
                const auto out = through (stack, 48000.0, [] (int64_t i) { return vowel (i, 180.0, 48000.0); });
                std::vector<float> dry;
                for (int64_t i = 0; i < 48000; ++i) dry.push_back (vowel (i, 180.0, 48000.0));
                const auto db = 20.0 * std::log10 (rms (out) / rms (dry));
                logMessage (juce::String (style.name) + ": " + juce::String (db, 1) + " dB");
                expect (std::abs (db) < 5.0, juce::String (style.name) + ": " + juce::String (db, 1) + " dB against the voice");
            }
            expect (! isVocalChain (trackChain()) && ! isTrackChain (vocalChain()));
        }

        beginTest ("VOX takes a track off the Input FX and records its input through its own chain");
        {
            Rig rig (48000.0, 20.0, 0, 3);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.source = [] (int64_t clock, int) { return vowel (clock, 147.0, 48000.0); };
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            rig.block (64);
            expect (engine.recordsBoardInput (1));

            // a chain with every slot off changes nothing: the same samples at the same place as a dry take
            auto off = vocalChain();
            for (auto& slot : off) slot.bypassed = true;
            info.setVocalStack (engine, 1, off);
            rig.run (4800);
            expect (engine.recordsVocals (1) && ! engine.recordsBoardInput (1) && engine.recordsBoardInput (0));
            rig.cycle (0, 0);
            rig.cycle (1, 0);
            rig.block (64);
            rig.run (24000 - 64);
            rig.cycle (0, 0);
            rig.cycle (1, 0);
            rig.block (64);
            rig.run (4800);
            const auto dry = rig.copyClip (0, 0), same = rig.copyClip (1, 0);
            expectEquals (same.size(), dry.size());
            expect (Rig::same (same, dry), "a vocal chain that is all off is the input, in time");

            info.setVocalStack (engine, 2, FxStackConfig { vocoderSlot (9, 0, 2) });
            rig.run (24000);
            rig.cycleNow (2, 1);
            rig.run (48000);
            rig.cycleNow (2, 1);
            rig.run (4800);
            const auto wet = rig.copyClip (2, 1);
            expectEquals (rig.slot (2, 1).channels.load(), 2, "a vocal take is stereo");
            expect (levelAt (wet, 110.0 * 6 * 0.9977, 48000.0) > 4.0 * levelAt (wet, 147.0 * 5, 48000.0), "the loop holds the vocoder");
            expect (wet != rig.copyClip (2, 1, 1), "wide");
            info.setVocalFx (engine, 2, false);
            rig.run (9600);
            expect (rig.copyClip (2, 1) == wet, "a recorded loop never changes");
            expect (engine.recordsBoardInput (2));
            expect (rig.callbackAllocations == 0);
        }

        beginTest ("an overdub through VOX onto a mono loop keeps both sides of the effects");
        {
            // the same voice through the same chain: into an empty stereo loop, and over a silent mono one
            Rig rig (48000.0, 20.0, 0, 2);
            ProjectInfo info;
            auto& engine = *rig.engine;
            const std::vector<float> silence (48000, 0.0f);
            const float* data[] { silence.data() };
            expect (engine.installClip (1, 0, data, 1, 48000));
            rig.source = [] (int64_t clock, int) { return vowel (clock, 147.0, 48000.0); };
            info.setVocalStack (engine, 1, FxStackConfig { vocoderSlot (9, 0, 2) });
            rig.cycleNow (1, 0);   // plays
            rig.run (24000);
            rig.cycleNow (1, 0);   // overdubs
            rig.run (48000);
            rig.cycleNow (1, 0);
            rig.run (4800);
            expectEquals (rig.slot (1, 0).channels.load(), 1);
            const auto loop = rig.copyClip (1, 0);
            // the left and the right oscillator, 4 cents below and above A2 (the 12th harmonic tells them apart)
            const auto left = levelAt (loop, 110.0 * 12 * 0.9977, 48000.0), right = levelAt (loop, 110.0 * 12 * 1.0023, 48000.0);
            expect (left > 1.0e-3 && right > 0.5 * left, "left " + juce::String (left, 5) + ", right " + juce::String (right, 5));
        }

        beginTest ("switching VOX, its effects and the input never clicks");
        {
            Rig rig (48000.0, 20.0, 0, 1);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.source = [] (int64_t clock, int) { return 0.25f * (float) std::sin (kTau * 220.0 * (double) clock / 48000.0); };
            rig.run (4800);
            float last = 0.0f, most = 0.0f;
            bool listen = false;
            rig.onBlock = [&] (int n)
            {
                for (int i = 0; i < n; ++i)
                {
                    const auto v = rig.out[0][(size_t) i];
                    if (listen) most = std::max (most, std::abs (v - last));
                    last = v;
                }
            };
            rig.block (64);
            listen = true;
            auto stack = vocalChain();
            stack[VocalSlot::Delay].bypassed = false;
            for (int k = 0; k < 12; ++k)
            {
                info.setVocalStack (engine, 0, stack);
                rig.run (3000 + 37 * k);
                info.setVocalFx (engine, 0, false);
                rig.run (2000 + 53 * k);
            }
            // the sine itself moves 0.0072 a sample, the compressor and EQ may double it
            expect (most < 0.03f, "largest step " + juce::String (most));
            expect (rig.callbackAllocations == 0);
        }

        beginTest ("the keys play the Vocoder of the selected track, the chord stays, and no instrument sounds");
        {
            Rig rig (48000.0, 20.0, 0, 3);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.source = [] (int64_t clock, int) { return vowel (clock, 147.0, 48000.0); };
            expect (InstrumentTracks::chooseSlot (engine, info, 1, InstrumentPresets::indexOf ("grand")));
            info.setVocalStack (engine, 0, FxStackConfig { vocoderSlot (9, 0, 2) });
            rig.post (Command::Type::Select, 0, 0);
            rig.run (9600);
            constexpr uint32_t kDevice = 77;
            engine.keyboardHub().attachDevice (kDevice, KeyboardLayouts::kGeneric);
            const auto key = [&] (int note, bool down)
            {
                const uint8_t data[3] { (uint8_t) (down ? 0x90 : 0x80), (uint8_t) note, (uint8_t) (down ? 100 : 0) };
                engine.keyboardHub().push (kDevice, data, 3);
                rig.run (2400);
            };
            const auto heard = [&] (int note)
            {
                std::vector<float> x;
                rig.onBlock = [&] (int n) { x.insert (x.end(), rig.out[0].begin(), rig.out[0].begin() + n); };
                rig.run (48000);
                rig.onBlock = nullptr;
                double most = 0.0;
                for (int h = 1; h <= 5; ++h)   // (below where the two notes share a harmonic)
                    most = std::max (most, levelAt (x, hz (note) * h * 0.9977, 48000.0));
                return most;
            };
            expect (heard (45) > 4.0 * heard (54), "the knobs' note first");
            key (54, true);
            expectEquals (engine.getTrackInstrument (1)->activeVoices(), 0, "the piano is not played");
            key (54, false);
            rig.run (4800);
            expect (heard (54) > 4.0 * heard (45), "F#3 stays after the key is let go");
            expect (info.vocalFx[0][VocalSlot::Vocoder].values[VocoderParam::Key] == 9.0f);

            // the next chord replaces it, also when played before the last key is up
            key (54, true);
            key (48, true);
            key (54, false);
            key (57, true);
            rig.run (4800);
            expect (heard (54) < 0.25 * heard (48), "the F# let go is not in the next chord");
            key (48, false);
            key (57, false);

            // the knobs take it back
            info.vocalFx[0][VocalSlot::Vocoder].values[VocoderParam::Octave] = 2.0f;
            info.vocalFx[0][VocalSlot::Vocoder].values[VocoderParam::Key] = 2.0f;
            info.applyFxStack (engine, MixerStripKind::Track, 0);
            rig.run (4800);
            expect (heard (38) > 4.0 * heard (48), "turning Key goes back to the knobs");

            // with the keyboard ignored, or VOX off, the keys are the instrument's again
            info.vocalFx[0][VocalSlot::Vocoder].values[VocoderParam::Keys] = 0.0f;
            info.applyFxStack (engine, MixerStripKind::Track, 0);
            rig.run (256);
            key (60, true);
            expect (engine.getTrackInstrument (1)->activeVoices() > 0, "the piano plays");
            key (60, false);
            expect (rig.callbackAllocations == 0);
        }

        beginTest ("a Vocoder takes an instrument's place, a keyboard's knobs turn it, and reset brings the style back");
        {
            Rig rig (48000.0, 20.0, 0, 2);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.source = [] (int64_t clock, int) { return vowel (clock, 147.0, 48000.0); };
            expect (InstrumentTracks::chooseSlot (engine, info, 0, InstrumentPresets::indexOf ("grand")));
            rig.post (Command::Type::Select, 0, 0);
            rig.run (4800);
            constexpr uint32_t kDevice = 77;
            auto& hub = engine.keyboardHub();
            hub.attachDevice (kDevice, KeyboardLayouts::kOxygen49);
            std::array<int, kInstrumentMacros> ccs {};
            ccs.fill (-1);
            const auto& layout = hub.layoutOf (hub.profileOf (kDevice));
            for (int c = 0; c < layout.numControls; ++c)
                if (const auto k = hub.getControl (c, hub.profileOf (kDevice)); k.target == KeyTarget::Macro && k.param < kInstrumentMacros && k.binding.type == KeyBinding::Cc)
                    ccs[(size_t) k.param] = k.binding.number;
            const auto turn = [&] (int knob, int value)
            {
                const uint8_t data[3] { 0xb0, (uint8_t) ccs[(size_t) knob], (uint8_t) value };
                hub.push (kDevice, data, 3);
                rig.run (256);
            };
            const auto sweep = [&] (int knob, int to) { turn (knob, 0); turn (knob, 127); turn (knob, to); };
            expect (*std::min_element (ccs.begin(), ccs.end()) > 0, "the keyboard has the five knobs");

            const auto choices = InstrumentTracks::vocoderChoices();
            expectEquals ((int) choices.size(), 3, "Vocoder, Robot, Vocoder choir");
            const auto choir = choices.back();
            expectEquals (juce::String (InstrumentTracks::soundName (choir)), juce::String ("Vocoder choir"));
            const auto original = VocalStyles::all()[(size_t) (choir - InstrumentTracks::kVocoderChoice)].stack;
            expect (InstrumentTracks::chooseVocoder (engine, info, 0, choir));
            rig.run (4800);
            expect (engine.getTrackInstrument (0) == nullptr && engine.recordsVocals (0) && engine.vocoderKeysTrack() == 0);
            expect (InstrumentTracks::keysTrack (engine) == 0 && InstrumentTracks::vocoderChoice (engine, info, 0) == choir);

            sweep (VocoderKnob::Formant, 127);
            sweep (VocoderKnob::Consonants, 0);
            sweep (VocoderKnob::Release, 127);
            sweep (VocoderKnob::Mix, 64);
            sweep (VocoderKnob::Reverb, 0);
            info.takeLiveVocals (engine);
            const auto& now = info.vocalFx[0];
            expectWithinAbsoluteError (now[VocalSlot::Vocoder].values[VocoderParam::Formant], 12.0f, 0.01f);
            expectWithinAbsoluteError (now[VocalSlot::Vocoder].values[VocoderParam::Consonants], 0.0f, 0.01f);
            expectWithinAbsoluteError (now[VocalSlot::Vocoder].values[VocoderParam::Release], 500.0f, 0.5f);
            expectWithinAbsoluteError (now[VocalSlot::Vocoder].mix, 64.0f / 127.0f, 0.01f);
            expect (now[VocalSlot::Reverb].bypassed && now[VocalSlot::Reverb].mix > 0.0f, "no reverb: off, its tail rings out");
            expectWithinAbsoluteError (engine.getKeyTargetValue (KeyTarget::Macro, VocoderKnob::Formant), 1.0f, 0.001f);
            expect (InstrumentTracks::vocoderChoice (engine, info, 0) == choir, "still the choir, changed");

            // what the knobs did is saved, with the style to go back to
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("LoopMindVocoder", "");
            juce::String error;
            sweep (VocoderKnob::Formant, 0);   // (not taken over yet)
            expect (ProjectIO::save (engine, info, folder, error), error);
            Rig other (48000.0, 20.0, 0, 1);
            ProjectInfo loaded;
            expect (ProjectIO::load (*other.engine, loaded, folder, error), error);
            expectWithinAbsoluteError (loaded.vocalFx[0][VocalSlot::Vocoder].values[VocoderParam::Formant], -12.0f, 0.01f);
            folder.deleteRecursively();
            loaded.resetVocals (*other.engine, 0);
            expect (loaded.vocalFx[0] == original, "reset after loading");

            // reset: the original sound and the style's own chord, not the last notes played
            const auto heard = [&] (int note)
            {
                std::vector<float> x;
                rig.onBlock = [&] (int n) { x.insert (x.end(), rig.out[0].begin(), rig.out[0].begin() + n); };
                rig.run (48000);
                rig.onBlock = nullptr;
                return levelAt (x, hz (note) * 0.9977, 48000.0) + levelAt (x, hz (note) * 1.9954, 48000.0);
            };
            info.setVocalStack (engine, 0, FxStackConfig { vocoderSlot (9, 0, 2) }, "Vocoder choir");
            rig.run (9600);
            const auto before = heard (54);
            for (const auto status : { 0x90, 0x80 })
            {
                const uint8_t data[3] { (uint8_t) status, 54, 100 };
                hub.push (kDevice, data, 3);
                rig.run (2400);
            }
            const auto played = heard (54);
            engine.clearVocoderKeys (0);
            rig.run (9600);
            expect (played > 4.0 * before && played > 4.0 * heard (54), "the played chord is let go");
            info.resetVocals (engine, 0);
            expect (info.vocalFx[0] == original && engine.getVocalChain (0)->currentConfig() == original);

            // stepping goes through the vocoders; an instrument takes the place and the knobs back
            expectEquals (InstrumentTracks::stepPreset (engine, info, 0, 1), choices.front());
            expectEquals (InstrumentTracks::stepPreset (engine, info, 0, -1), choir);
            expect (InstrumentTracks::chooseSlot (engine, info, 0, InstrumentPresets::indexOf ("ladder-lead")));
            rig.run (4800);
            expect (engine.vocoderKeysTrack() == -1);
            sweep (0, 127);
            expectWithinAbsoluteError (engine.getTrackInstrument (0)->getMacro (0), 1.0f, 0.001f);
            expect (engine.getVocalChain (0)->currentConfig() == original, "the Vocoder is left alone");
            expect (rig.callbackAllocations == 0);
        }

        beginTest ("Raw mic: the input as it is, heard and recorded");
        {
            Rig rig (48000.0, 20.0, 0, 1);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.source = [] (int64_t clock, int) { return 0.25f * (float) std::sin (kTau * 220.0 * (double) clock / 48000.0); };
            info.inputFx = trackChain();
            info.inputFx[(size_t) TrackSlot::Drive1].bypassed = false;
            info.applyFxStack (engine, MixerStripKind::Input, 0);
            const auto level = [&]
            {
                std::vector<float> x;
                rig.onBlock = [&] (int n) { x.insert (x.end(), rig.out[0].begin(), rig.out[0].begin() + n); };
                rig.run (24000);
                rig.onBlock = nullptr;
                return std::pair { levelAt (x, 220.0, 48000.0), levelAt (x, 660.0, 48000.0) };
            };
            rig.run (9600);
            const auto driven = level();
            const auto& raw = VocalStyles::original (VocalStyles::kRawMic, {});
            expect (std::all_of (raw.stack.begin(), raw.stack.end(), [] (const FxSlotConfig& slot) { return slot.bypassed; }));
            info.setVocalStack (engine, 0, raw.stack, raw.name);
            rig.run (9600);
            const auto dry = level();
            expect (driven.second > 0.02 * driven.first, "the Input FX distorts");
            expect (dry.second < 0.001 * dry.first, "nothing added to the voice");
            expect (rig.callbackAllocations == 0);
        }

        beginTest ("VOX is saved, copied with its track, and gone with it");
        {
            Rig rig (48000.0, 20.0, 0, 2);
            ProjectInfo info;
            auto& engine = *rig.engine;
            rig.block (64);
            auto stack = VocalStyles::all()[1].stack;
            stack[VocalSlot::Vocoder].values[VocoderParam::Formant] = 3.0f;
            info.setVocalStack (engine, 0, stack);
            info.setVocalStack (engine, 1, VocalStyles::all()[2].stack);
            info.setVocalFx (engine, 1, false);
            info.songTracks.push_back (ProjectIO::makeSongTrack (0, "Lead vocal"));
            info.songTracks[0].fx = stack;
            ProjectIO::installSongTracks (engine, info);
            int created = -1;
            juce::String error;
            expect (ProjectIO::duplicateTrack (engine, info, 0, created, error), error);
            rig.block (64);
            expect (info.vocalFx[(size_t) created] == stack && engine.recordsVocals (created));

            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory).getNonexistentChildFile ("LoopMindVocals", "");
            expect (ProjectIO::save (engine, info, folder, error), error);
            Rig other (48000.0, 20.0, 0, 1);
            ProjectInfo loaded;
            expect (ProjectIO::load (*other.engine, loaded, folder, error), error);
            other.block (64);
            expect (other.engine->recordsVocals (0) && loaded.vocalFx[0] == stack);
            expect (! other.engine->recordsVocals (1) && loaded.vocalFx[1] == VocalStyles::all()[2].stack, "off, its settings kept");
            expect (loaded.songTracks.size() == 1 && loaded.songTracks[0].fx == stack, "a Multitrack lane keeps its vocal chain");
            folder.deleteRecursively();

            BoardController controller (engine, info, juce::File());
            controller.removeTrack (created);
            expect (info.vocalFx[(size_t) created].empty() && ! engine.trackParams (created).vocalFx.load());
        }
    }
};

VocalFxTest vocalFxTest;
} // namespace
