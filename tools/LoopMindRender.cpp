// Offline tone render: runs a synthetic DI guitar through every factory FX preset, writes
// WAVs and prints loudness and spectral balance per preset.
//
// Usage: LoopMindRender [outputFolder] [--mono]
//   --grand  render a short Concert Grand dynamics and sustain study
//   --mono  runs the stacks on one channel (how the engine monitored a mono input before
//           the live chain went stereo).
// Also: --levels (every preset at DI peaks of -6/-12/-18 dBFS), --amps, --cabs (cabinet responses), --bench, --chain N (metrics after each slot of
// preset N), --cabsweep N (preset N with every cabinet), --dump N (preset N as JSON) and
// --try a.json b.json ... (renders preset JSON files into the output folder).

#include "ToneRig.h"
#include "SoakRig.h"
#include "model/FxPresets.h"

#include "model/Project.h"
#include "engine/AmpCab.h"
#include "engine/CabIrLibrary.h"
#include "engine/NamModel.h"
#include "engine/VolumeLaw.h"
#include "instruments/Instrument.h"
#include "instruments/ConcertGrand.h"

#include <complex>
#include <cstdio>
#include <iostream>

namespace
{
using namespace tonerig;
void setGate (lm::FxStackConfig& stack, bool on)
{
    for (auto& slot : stack)
        if (slot.type == lm::FxType::Amp)
            slot.values[lm::AmpParam::Gate] = on ? 5.0f : 0.0f;
}

bool writeWav (const juce::File& file, const Stereo& audio, double rate)
{
    const float* channels[] { audio.left.data(), audio.right.data() };
    juce::String error;
    return lm::ProjectIO::writeWav (file, channels, 2, (int64_t) audio.size(), rate, error);
}

void printRow (const juce::String& name, const Metrics& m, double realtime)
{
    std::printf ("%-18s %6.1f %6.1f %7.0f %6.1f | %5.1f %5.1f %5.1f %5.1f %5.1f %6.1f | %5.0fx | S90 %5.1f perc %5.1f TP %5.1f mono %5.2f\n",
                 name.toRawUTF8(), m.lufs, m.peakDb, m.centroidHz, m.sideDb, m.sub, m.low, m.lowMid, m.mid,
                 m.presence, m.fizz, realtime, m.shortTerm, perceivedLoudness (m), m.truePeakDb, m.monoLossDb);
}

Stereo grandStudy (double rate)
{
    auto piano = lm::createInstrument (lm::InstrumentPresets::defaultIndex());
    piano->prepare (rate, 512);
    Stereo audio;
    const auto play = [&] (int ms)
    {
        const auto frames = (int) std::lround (ms * rate / 1000.0);
        const auto start = audio.size();
        audio.left.resize (start + (size_t) frames);
        audio.right.resize (audio.left.size());
        for (int i = 0; i < frames; i += 512)
        {
            float* channels[] { audio.left.data() + start + i, audio.right.data() + start + i };
            piano->process (channels, 2, std::min (512, frames - i));
        }
    };
    const auto midi = [&] (int status, int key, int value)
    {
        const uint8_t data[] { (uint8_t) status, (uint8_t) key, (uint8_t) value };
        piano->handleMidi (data, 3);
    };
    const auto note = [&] (int key, int velocity, int ms)
    {
        midi (0x90, key, velocity);
        if (! lm::ConcertGrand::waitForTails())
            throw std::runtime_error ("Could not load Concert Grand samples");
        play (ms);
        midi (0x80, key, 0);
    };
    for (int strength : { 38, 67, 93, 114 })
    {
        note (60, strength, 320);
        play (180);
    }
    for (int root : { 45, 41, 48, 43 })
    {
        midi (0xb0, 64, 127);
        note (root - 12, 75, 236);
        note (root + 7, 62, 198);
        note (root + (root == 45 ? 15 : 16), 70, 224);
        note (root + 19, 78, 216);
        note (root + 26, 87, 424);
        midi (0xb0, 64, 0);
        play (36);
    }
    midi (0xb0, 64, 127);
    for (int key : { 36, 43, 52, 59, 62, 67, 76 })
        note (key, key == 76 ? 86 : 64, 37);
    play (2500);
    midi (0xb0, 64, 0);
    play (1200);
    return audio;
}
} // namespace

int main (int argc, char* argv[])
{
    auto folder = juce::File::getCurrentWorkingDirectory().getChildFile ("renders");
    bool stereo = true;
    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg (argv[i]);
        if (arg == "--try" || arg == "--dump" || arg == "--irtrim" || arg == "--soak" || arg == "--cpu" || arg == "--gaps" || arg == "--gate")
            break;
        if (arg == "--nouser" || arg == "--grand")
            continue;
        else if (arg == "--mono")
            stereo = false;
        else if (arg == "--amps" || arg == "--cabs" || arg == "--bench" || arg == "--levels" || arg == "--chain" || arg == "--cabsweep"
                 || (i > 1 && (juce::String (argv[i - 1]) == "--chain" || juce::String (argv[i - 1]) == "--cabsweep")))
            continue;
        else
            folder = juce::File::getCurrentWorkingDirectory().getChildFile (arg);
    }
    folder.createDirectory();
    const bool amps = std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--amps"; });

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--nouser"; }))
    {
        // Hide Documents/LoopMind (NAM models and IRs): the presets' fallback sound.
        const auto empty = juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LoopMindRenderNoUser");
        empty.createDirectory();
        lm::NamLibrary::instance().setFolder (empty);
        lm::CabIrLibrary::instance().setFolder (empty);
    }

    constexpr double rate = 48000.0;
    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--grand"; }))
    {
        const auto audio = grandStudy (rate);
        printRow ("Concert Grand", analyse (audio, rate), 0.0);
        return writeWav (folder.getChildFile ("Concert Grand.wav"), audio, rate) ? 0 : 1;
    }
    const auto di = diGuitar (rate);
    const auto seconds = (double) di.size() / rate;

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--gaps"; }))
    {
        // Gain staging: each factory preset over one 60 s soak cycle (no pedal moves), with
        // the slots after each active one switched off: the hum-only gap level and the peak
        // after every stage, so a stage that lifts the noise floor shows up.
        lm::NamLibrary::instance().scan();
        const auto prog = soak::programme (rate);
        {
            // Reference: the Clean preset before the fixed chain (compressor after the amp).
            const auto slot = [] (lm::FxType type, std::initializer_list<float> values, float mix)
            {
                auto s = lm::defaultFxSlot (type);
                std::copy (values.begin(), values.end(), s.values.begin());
                s.mix = mix;
                return s;
            };
            const auto twin = (float) lm::NamLibrary::idForName ("73 Twin Reverb V 555 DI 2.nam");
            const auto mesa = (float) lm::CabIrLibrary::idForName ("TF MESA ST 4X12A V30 57 3 - Enhanced.wav");
            const lm::FxStackConfig oldClean {
                slot (lm::FxType::Amp, { (float) lm::kNamVoicing, 5.0f, 3.0f, 6.0f, 7.0f, 0.0f, twin }, 1.0f),
                slot (lm::FxType::Cab, { (float) lm::kUserIrCabinet, 90.0f, 10000.0f, mesa, (float) (lm::kFirstAkCabinet + 1), 0.5f }, 1.0f),
                slot (lm::FxType::Eq, { 0.0f, 200.0f, -4.0f, 1.0f, 20.0f, 20000.0f }, 0.5f),
                slot (lm::FxType::Eq, { 0.0f, 2800.0f, 4.5f, 0.0f, 20.0f, 20000.0f }, 0.5f),
                slot (lm::FxType::Compressor, { -28.0f, 4.0f, 0.1f, 150.0f, 17.5f }, 0.5f),
                slot (lm::FxType::Room, { 0.35f, 0.9f, 6500.0f }, 0.25f), slot (lm::FxType::Reverb, { 0.5f, 0.45f, 1.0f }, 0.18f) };
            const auto r = soak::run (oldClean, {}, prog, { prog.seconds(), 32, false, false });
            const auto& d = r.firstCycleDb;
            std::printf ("Clean before the fixed chain: gaps s15 %6.1f s38 %6.1f s53 %6.1f s59 %6.1f  peak %6.1f dBFS\n",
                         d[15], d[38], d[53], d[59], 20.0 * std::log10 (std::max (1.0e-9f, r.peak)));
        }
        for (const auto& preset : lm::FxPresets::factory())
        {
            std::printf ("%s\n", preset.name.toRawUTF8());
            for (size_t last = 0; last < preset.stack.size(); ++last)
            {
                if (preset.stack[last].bypassed)
                    continue;
                auto stack = preset.stack;
                for (size_t k = last + 1; k < stack.size(); ++k)
                    stack[k].bypassed = true;
                const auto r = soak::run (stack, {}, prog, { prog.seconds(), 32, false, false });
                const auto& d = r.firstCycleDb;
                std::printf ("  after %-12s gaps s15 %6.1f s38 %6.1f s53 %6.1f s57 %6.1f s59 %6.1f  peak %6.1f dBFS\n",
                             lm::fxTypeInfo (stack[last].type).name, d[15], d[38], d[53], d[57], d[59],
                             20.0 * std::log10 (std::max (1.0e-9f, r.peak)));
            }
        }
        return 0;
    }

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--gate"; }))
    {
        // Amp input gate on sustained notes: a long decaying note (DI peaks -6/-12/-18/-24 dBFS,
        // volume pedal at toe and at 60 % travel) through every factory preset with the gate on
        // and off, 32-sample blocks. "cut": the first 50 ms window where the gated output is 3 dB
        // under the ungated one, with the note's DI level (RMS dBFS, before the pedal) there; "dev":
        // the largest difference (dB) of the two while the note is 6 dB over the floor. "drop":
        // with the gate off, the largest fall of the chain's gain (output against input) while
        // the note rings, i.e. anything else that pulls the tone down over a note.
        lm::NamLibrary::instance().scan();
        const auto window = (size_t) (rate * 0.05);
        const auto db = [] (double power) { return 10.0 * std::log10 (std::max (1.0e-20, power)); };
        const auto windows = [&] (const std::vector<float>& x)
        {
            std::vector<double> out;
            for (size_t w = 0; w + window <= x.size(); w += window)
            {
                double sum = 0.0;
                for (size_t i = w; i < w + window; ++i)
                    sum += (double) x[i] * x[i];
                out.push_back (db (sum / (double) window));
            }
            return out;
        };
        for (const auto floorDb : { -90.0f, -62.0f })
        {
            std::printf ("input noise floor: %s\n", floorDb < -80.0f ? "hiss -90 dBFS RMS" : "the soak hum (-62 dBFS) and hiss");
            for (const auto pedal : { 1.0f, 0.6f })
                for (const auto peakDb : { -6.0f, -12.0f, -18.0f, -24.0f })
                {
                    const auto note = soak::sustainedNote (rate, 22.0, peakDb);
                    auto input = note;
                    soak::addNoiseFloor (input, rate, floorDb);
                    const auto gain = lm::VolumeLaw::pedalToGain (pedal);
                    const auto inDb = windows (input);
                    std::vector<float> floorOnly (input.size());
                    for (size_t i = 0; i < input.size(); ++i)
                        floorOnly[i] = input[i] - note[i];
                    double floorPower = 0.0;
                    for (const auto v : floorOnly)
                        floorPower += (double) v * v;
                    const auto floorRmsDb = db (floorPower / (double) floorOnly.size());
                    const auto noteDb = windows (note);
                    std::printf ("  DI peak %5.1f dBFS, pedal %3.0f%%:", peakDb, pedal * 100.0f);
                    for (const auto& preset : lm::FxPresets::factory())
                    {
                        std::vector<float> on, off;
                        for (const bool gate : { true, false })
                        {
                            auto stack = preset.stack;
                            setGate (stack, gate);
                            auto out = soak::renderWithPedal (stack, input, rate, 32, gain);
                            (gate ? on : off) = std::move (out);
                        }
                        const auto onDb = windows (on), offDb = windows (off);
                        // the note rings until it is within 6 dB of the floor
                        double cutAt = -1.0, cutDi = 0.0, drop = 0.0, best = -1.0e9, deviation = 0.0;
                        bool ringing = true;
                        for (size_t w = (size_t) ((soak::kNoteStart + 0.3) / 0.05); w < onDb.size(); ++w)
                        {
                            ringing = ringing && noteDb[w] >= floorRmsDb + 6.0;
                            if (cutAt < 0.0 && onDb[w] < offDb[w] - 3.0)
                            {
                                cutAt = (double) (w * window) / rate - soak::kNoteStart;
                                cutDi = noteDb[w];
                            }
                            if (! ringing)
                                continue;
                            deviation = std::max (deviation, std::abs (onDb[w] - offDb[w]));
                            const auto g = offDb[w] - inDb[w];
                            best = std::max (best, g);
                            drop = std::max (drop, best - g);
                        }
                        std::printf ("  %s: ", preset.name.toRawUTF8());
                        if (cutAt < 0.0)
                            std::printf ("no cut");
                        else
                            std::printf ("cut %5.2f s @%6.1f", cutAt, cutDi);
                        std::printf (", dev %3.1f, drop %3.1f", deviation, drop);
                    }
                    std::printf ("\n");
                }
        }
        return 0;
    }

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--cpu"; }))
    {
        // CPU per block (best of 9 passes over 5 s of DI, so a busy machine does not skew
        // it): the NAM model alone and every factory preset, at 32 / 64 / 128-sample blocks.
        lm::NamLibrary::instance().scan();
        const std::vector<float> input (di.begin(), di.begin() + (std::ptrdiff_t) (rate * 5.0));
        const auto best = [&] (int block, const std::function<void (float*, float*, int)>& process)
        {
            double fastest = 1.0e30;
            std::vector<float> l (input), r (input);
            for (int pass = 0; pass < 9; ++pass)
            {
                l = input;
                r = input;
                const auto begin = std::chrono::steady_clock::now();
                for (size_t offset = 0; offset + (size_t) block <= input.size(); offset += (size_t) block)
                    process (l.data() + offset, r.data() + offset, block);
                fastest = std::min (fastest, std::chrono::duration<double, std::micro> (std::chrono::steady_clock::now() - begin).count());
            }
            return fastest / (double) (input.size() / (size_t) block);
        };
        for (const auto block : { 32, 64, 128 })
        {
            const auto budget = 1.0e6 * block / rate;
            std::printf ("block %d (budget %.0f us)\n", block, budget);
            if (const auto* weights = lm::NamLibrary::instance().find (lm::NamLibrary::idForName ("73 Twin Reverb V 555 DI 2.nam")))
            {
                lm::NamRunner runner;
                runner.prepare (lm::namStateFloats (*weights));
                runner.bind (weights);
                const auto us = best (block, [&] (float* l, float*, int n) { runner.process (l, l, n); });
                std::printf ("  %-24s %7.1f us  %5.1f%%\n", "NAM model alone", us, 100.0 * us / budget);
            }
            for (const auto& preset : lm::FxPresets::factory())
            {
                lm::MixerFxStack stack (preset.stack);
                stack.prepare (rate, block);
                const auto us = best (block, [&] (float* l, float* r, int n) { float* c[] { l, r }; stack.process (c, 2, n); });
                std::printf ("  %-24s %7.1f us  %5.1f%%\n", preset.name.toRawUTF8(), us, 100.0 * us / budget);
            }
        }
        return 0;
    }

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--soak"; }))
    {
        // Soak: every factory preset, then every effect at extreme settings, for N seconds of
        // simulated time each at 32-sample blocks with pedal automation; then the CPU cost of a
        // live chain plus 1-4 replayed chains. Usage: --soak [seconds] [--only text] [--nouser]
        double soakSeconds = 180.0;
        juce::String only;
        for (int i = 1; i + 1 < argc; ++i)
        {
            if (juce::String (argv[i]) == "--soak" && juce::String (argv[i + 1]).containsOnly ("0123456789."))
                soakSeconds = juce::String (argv[i + 1]).getDoubleValue();
            if (juce::String (argv[i]) == "--only")
                only = argv[i + 1];
        }
        lm::NamLibrary::instance().scan();
        const auto prog = soak::programme (rate);
        const auto row = [] (const juce::String& name, const soak::Report& r)
        {
            juce::String hot;
            for (const auto h : r.hotPerCycle)
                hot << (long long) h << " ";
            std::printf ("%-26s nan %6lld @%6.1fs | peak %6.1f dB @%6.1fs | growth %5.1f dB @%4.0fs | gap %6.1f -> %6.1f dB | "
                         "us med %5.1f mean %5.1f play %5.1f quiet %5.1f p99.9 %6.1f max %7.1f over %lld/%lld | min:",
                         name.substring (0, 26).toRawUTF8(), r.nonFinite, r.firstNonFiniteSeconds,
                         20.0 * std::log10 (std::max (1.0e-9f, r.peak)), r.peakSeconds, r.growthDb, r.growthSeconds,
                         r.gapFirstDb, r.gapLastDb, r.medianBlockUs, r.meanBlockUs, r.playingMeanUs, r.quietMeanUs, r.p999BlockUs, r.maxBlockUs,
                         r.overruns, r.blocks);
            for (const auto m : r.minuteMeanUs)
                std::printf (" %5.1f", m);
            std::printf (" | hot/cycle %s\n", hot.toRawUTF8());
            std::fflush (stdout);
        };
        const soak::Options options { soakSeconds, 32, true, true };
        for (const auto& preset : lm::FxPresets::factory())
            if (only.isEmpty() || preset.name.containsIgnoreCase (only))
                row (preset.name, soak::run (preset.stack, {}, prog, options));
        for (const auto& [name, stack] : soak::extremeStacks (lm::NamLibrary::idForName ("73 Twin Reverb V 555 DI 2.nam"),
                                                             lm::CabIrLibrary::idForName ("TF MESA ST 4X12A V30 57 3 - Enhanced.wav")))
            if (only.isEmpty() || juce::String (name).containsIgnoreCase (only))
                row (name, soak::run (stack, {}, prog, options));
        // CPU: live chain + N replayed chains (loops replaying through their tracks' FX).
        const auto& presets = lm::FxPresets::factory();
        for (int live = 0; live < 2; ++live)
            for (int replays = 0; replays <= 4; ++replays)
            {
                std::vector<lm::FxStackConfig> replay;
                for (int r = 0; r < replays; ++r)
                    replay.push_back (presets[(size_t) (live == 0 ? 0 : (2 + r) % (int) presets.size())].stack);
                const auto name = juce::String (live == 0 ? "Clean(NAM)" : "Lead") + " + " + juce::String (replays) + " replay";
                row (name, soak::run (presets[(size_t) (live == 0 ? 0 : 2)].stack, replay, prog,
                                      { std::min (soakSeconds, 120.0), 32, true, true }));
            }
        return 0;
    }

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--levels"; }))
    {
        // Every factory preset at DI peaks of -6, -12 and -18 dBFS (a hot humbucker to a
        // low single coil into a Scarlett Hi-Z): short-term loudness (S90), integrated
        // LUFS, true peak, crest factor, perceived level, band shares, width, mono loss.
        std::printf ("%-18s %4s %6s %6s %6s %5s %6s | %5s %5s %5s %5s %5s %6s | %6s %5s\n", "preset", "in", "S90",
                     "LUFS", "dBTP", "crest", "perc", "<80", "80-", "250-", "800-", "2.5-5k", ">6k", "side", "mono");
        for (const auto inputDb : { -6.0f, -12.0f, -18.0f })
        {
            const auto input = diGuitar (rate, inputDb);
            const auto row = [&] (const juce::String& name, const Metrics& m)
            {
                std::printf ("%-18s %4.0f %6.1f %6.1f %6.1f %5.1f %6.1f | %5.1f %5.1f %5.1f %5.1f %5.1f %6.1f | %6.1f %5.2f\n",
                             name.substring (0, 18).toRawUTF8(), inputDb, m.shortTerm, m.lufs, m.truePeakDb, m.crestDb,
                             perceivedLoudness (m), m.sub, m.low, m.lowMid, m.mid, m.presence, m.fizz, m.sideDb, m.monoLossDb);
            };
            row ("(dry DI)", analyse ({ input, input }, rate));
            for (const auto& preset : lm::FxPresets::factory())
                row (preset.name, analyse (render (preset.stack, input, rate, 128, stereo).audio, rate));
        }
        std::printf ("S90: 90th percentile short-term (3 s) loudness. perc: S90 less 0.25 dB per dB of crest over 12 dB.\n"
                     "side: side/mid power dB. mono: (L+R)/2 power against the mean channel power, dB.\n");
        return 0;
    }

    std::printf ("%-18s %6s %6s %7s %6s | %5s %5s %5s %5s %5s %6s | %6s\n", "preset", "LUFS", "peak",
                 "centr", "side", "<80", "80-", "250-", "800-", "2.5-5k", ">6k", "speed");
    std::printf ("%-18s %6s %6s %7s %6s | %5s %5s %5s %5s %5s %6s |\n", "", "", "dBFS", "Hz", "dB",
                 "dB", "250", "800", "2.5k", "dB", "dB");

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--cabs"; }))
    {
        const double freqs[] { 40, 60, 80, 100, 130, 200, 300, 500, 800, 1000, 1500, 2000, 2500, 3000, 4000, 5000, 6000, 8000, 10000 };
        std::printf ("%-22s", "cab (dB re 1 kHz)");
        for (const auto f : freqs)
            std::printf ("%6.0f", f);
        std::printf ("\n");
        lm::CabIrLibrary::instance().prepareBuiltIns (rate);
        for (int model = 0; model < lm::kNumCabinetChoices; ++model)
        {
            const auto* prepared = lm::CabIrLibrary::instance().builtIn (model, rate);
            if (model == lm::kUserIrCabinet || prepared == nullptr)
                continue;
            const auto& ir = prepared->taps;
            const auto mag = [&ir] (double hz)
            {
                std::complex<double> h {};
                for (size_t n = 0; n < ir.size(); ++n)
                    h += (double) ir[n] * std::polar (1.0, -2.0 * pi * hz * (double) n / rate);
                return 20.0 * std::log10 (std::abs (h));
            };
            const auto ref = mag (1000.0);
            std::printf ("%-22s", lm::kCabinetNames[model]);
            for (const auto f : freqs)
                std::printf ("%6.1f", mag (f) - ref);
            double total = 0.0, early = 0.0;
            for (size_t n = 0; n < ir.size(); ++n)
            {
                total += (double) ir[n] * ir[n];
                early += (double) n < rate * 0.005 ? (double) ir[n] * ir[n] : 0.0;
            }
            std::printf ("  %4d taps, %3.0f%% in 5 ms\n", (int) ir.size(), 100.0 * early / total);
        }
        return 0;
    }

    if (std::any_of (argv + 1, argv + argc, [] (const char* a) { return juce::String (a) == "--bench"; }))
    {
        for (int type = 0; type < (int) lm::FxType::Count; ++type)
        {
            const auto slot = lm::defaultFxSlot ((lm::FxType) type);
            double best = 1.0e9;
            for (int run = 0; run < 3; ++run)
                best = std::min (best, render ({ slot }, di, rate, 128, true).secondsTaken);
            std::printf ("%-12s %7.0fx realtime (stereo, 128-sample blocks)\n", lm::fxTypeInfo ((lm::FxType) type).name, seconds / best);
        }
        for (int voicing = 0; voicing < lm::kNumAmpVoicings; ++voicing)
        {
            auto slot = lm::defaultFxSlot (lm::FxType::Amp);
            slot.values[lm::AmpParam::Voicing] = (float) voicing;
            double best = 1.0e9;
            for (int run = 0; run < 3; ++run)
                best = std::min (best, render ({ slot }, di, rate, 128, true).secondsTaken);
            std::printf ("Amp %-16s %7.0fx realtime\n", lm::kAmpVoicingNames[voicing], seconds / best);
        }
        // A track stack: Amp + Cab alone, against the full 16-slot chain with only Amp + Cab
        // on (what every track carries now) and with every slot on.
        using T = lm::FxType;
        const T order[] { T::Whammy, T::Wah, T::AutoFunk, T::Compressor, T::Drive, T::Drive, T::Amp, T::Cab,
                          T::Eq, T::Eq, T::Phaser, T::Chorus, T::Tremolo, T::Delay, T::Room, T::Reverb };
        lm::FxStackConfig ampCab { lm::defaultFxSlot (T::Amp), lm::defaultFxSlot (T::Cab) };
        lm::FxStackConfig fullOff, fullOn;
        for (const auto type : order)
        {
            auto slot = lm::defaultFxSlot (type);
            fullOn.push_back (slot);
            slot.bypassed = type != T::Amp && type != T::Cab;
            fullOff.push_back (slot);
        }
        const auto bench = [&] (const char* name, const lm::FxStackConfig& stack)
        {
            double best = 1.0e9;
            for (int run = 0; run < 5; ++run)
                best = std::min (best, render (stack, di, rate, 128, true).secondsTaken);
            std::printf ("%-34s %7.1f ms for %.1f s (%6.0fx realtime)\n", name, best * 1000.0, seconds, seconds / best);
        };
        bench ("Track: Amp + Cab only", ampCab);
        bench ("Track: full chain, Amp + Cab on", fullOff);
        bench ("Track: full chain, every slot on", fullOn);
        return 0;
    }

    for (int i = 1; i + 1 < argc; ++i)
        if (juce::String (argv[i]) == "--irtrim")
        {
            // What the 2048-tap cap does to a long IR: full file vs the prepared taps (dB).
            const juce::File file (argv[i + 1]);
            juce::AudioFormatManager formats;
            formats.registerBasicFormats();
            std::unique_ptr<juce::AudioFormatReader> reader (formats.createReaderFor (file));
            if (reader == nullptr)
                return 1;
            juce::AudioBuffer<float> buffer ((int) reader->numChannels, (int) reader->lengthInSamples);
            reader->read (&buffer, 0, buffer.getNumSamples(), 0, true, true);
            std::vector<float> full (buffer.getReadPointer (0), buffer.getReadPointer (0) + buffer.getNumSamples());
            lm::CabIrLibrary::instance().prepareRate (reader->sampleRate);
            const auto* ir = lm::CabIrLibrary::instance().find (lm::CabIrLibrary::idForName (file.getFileName()), reader->sampleRate);
            if (ir == nullptr)
                return 2;
            const auto mag = [&] (const std::vector<float>& x, double hz)
            {
                std::complex<double> h {};
                for (size_t n = 0; n < x.size(); ++n)
                    h += (double) x[n] * std::polar (1.0, -2.0 * pi * hz * (double) n / reader->sampleRate);
                return 20.0 * std::log10 (std::abs (h) + 1.0e-12);
            };
            const auto fullRef = mag (full, 1000.0), trimRef = mag (ir->taps, 1000.0);
            std::printf ("%d samples -> %d taps\n  Hz   full  trimmed (dB re 1 kHz)\n", (int) full.size(), (int) ir->taps.size());
            for (const auto hz : { 40.0, 60.0, 80.0, 100.0, 125.0, 150.0, 200.0, 300.0, 500.0, 2000.0, 4000.0 })
                std::printf ("%5.0f %6.1f %6.1f\n", hz, mag (full, hz) - fullRef, mag (ir->taps, hz) - trimRef);
            return 0;
        }
        else if (juce::String (argv[i]) == "--dump")
        {
            // Writes factory preset N as a user-preset JSON (to edit and try with --try).
            const auto& preset = lm::FxPresets::factory()[(size_t) juce::String (argv[i + 1]).getIntValue()];
            std::cout << juce::JSON::toString (lm::FxPresets::toJson (preset.name, preset.stack)) << "\n";
            return 0;
        }
        else if (juce::String (argv[i]) == "--try")
        {
            // Renders preset JSON files (the user-preset format) given after --try.
            for (int j = i + 1; j < argc; ++j)
            {
                const juce::File file (juce::File::getCurrentWorkingDirectory().getChildFile (argv[j]));
                const auto preset = lm::FxPresets::fromJson (juce::JSON::parse (file));
                if (! preset)
                {
                    std::printf ("%s: not a preset\n", argv[j]);
                    continue;
                }
                const auto result = render (preset->stack, di, rate, 128, stereo);
                printRow (file.getFileNameWithoutExtension(), analyse (result.audio, rate), 0.0);
                if (argc - i - 1 <= 16)   // a parameter sweep prints only
                    writeWav (folder.getChildFile (file.getFileNameWithoutExtension() + ".wav"), result.audio, rate);
            }
            return 0;
        }
        else if (juce::String (argv[i]) == "--cabsweep")
        {
            // One factory preset (by index) with each cabinet in its Cab slot.
            const auto& preset = lm::FxPresets::factory()[(size_t) juce::String (argv[i + 1]).getIntValue()];
            for (int cabinet = 0; cabinet < lm::kNumCabinetChoices; ++cabinet)
            {
                if (cabinet == lm::kUserIrCabinet)
                    continue;
                auto stack = preset.stack;
                for (auto& slot : stack)
                    if (slot.type == lm::FxType::Cab)
                        slot.values[lm::CabParam::Cabinet] = (float) cabinet;
                const auto result = render (stack, di, rate, 128, stereo);
                printRow (juce::String (lm::kCabinetNames[cabinet]).substring (0, 18), analyse (result.audio, rate), 0.0);
            }
            return 0;
        }

    for (int i = 1; i + 1 < argc; ++i)
        if (juce::String (argv[i]) == "--chain")
        {
            // Metrics after each slot of one factory preset (by index).
            // (or of a preset JSON file)
            const juce::String which (argv[i + 1]);
            auto preset = which.containsOnly ("0123456789") ? lm::FxPresets::factory()[(size_t) which.getIntValue()]
                                                            : lm::FxPresets::fromJson (juce::JSON::parse (juce::File (which))).value_or (lm::FxPreset {});
            for (size_t n = 1; n <= preset.stack.size(); ++n)
            {
                const lm::FxStackConfig partial (preset.stack.begin(), preset.stack.begin() + (long) n);
                const auto audio = render (partial, di, rate, 128, stereo).audio;
                const auto peakAt = std::max_element (audio.left.begin(), audio.left.end(), [] (float a, float b) { return std::abs (a) < std::abs (b); });
                printRow (juce::String ("+") + lm::fxTypeInfo (partial.back().type).name, analyse (audio, rate),
                          (double) (peakAt - audio.left.begin()) / rate);
            }
            return 0;
        }

    if (amps)
    {
        // Input leveller: its trim after each DI level (Clean voicing, full levelling).
        for (const auto inputDb : { -6.0f, -8.0f, -12.0f, -18.0f })
        {
            lm::AmpSim sim;
            sim.prepare (rate, 128);
            sim.setParameters (0, 5.0f, 5.0f, 5.0f, 5.0f, 0.0f, true);
            auto input = diGuitar (rate, inputDb);
            std::printf ("leveller at DI peak %5.1f dBFS:", inputDb);
            for (size_t offset = 0; offset + 128 <= input.size(); offset += 128)
            {
                float* channels[] { input.data() + offset };
                sim.process (channels, 1, 128);
                if (offset % (size_t) (rate * 1.5) < 128)
                    std::printf (" %5.1f", sim.levellerDb());
            }
            std::printf (" dB\n");
        }
        // Amp voicing calibration: each voicing over a 2x12 at several gains, knobs at noon.
        for (int voicing = 0; voicing < lm::kNumAmpVoicings; ++voicing)
            for (const auto gain : { 0.0f, 2.5f, 5.0f, 7.5f, 10.0f })
            {
                auto amp = lm::defaultFxSlot (lm::FxType::Amp);
                amp.values = { (float) voicing, gain, 5.0f, 5.0f, 5.0f, 0.0f };
                auto cab = lm::defaultFxSlot (lm::FxType::Cab);
                cab.values = { voicing == 4 ? 5.0f : 1.0f, 20.0f, 20000.0f, 0.0f };
                const auto result = render ({ amp, cab }, di, rate, 128, stereo);
                const auto m = analyse (result.audio, rate);
                double sum = 0.0;
                for (const auto v : result.audio.left)
                    sum += (double) v * v;
                const auto crest = m.peakDb - 10.0 * std::log10 (sum / (double) result.audio.size());
                printRow (juce::String (lm::kAmpVoicingNames[voicing]).substring (0, 10) + " g" + juce::String (gain, 1), m,
                          crest);
                // THD of the amp alone for a 220 Hz sine at sustain (0.1) and pick-attack (0.3) level.
                for (const auto level : { 0.1f, 0.3f })
                {
                    // A 0.3 s burst at the leveller's reference (a DI peaking at -8 dBFS) first sets the
                    // input leveller, which then holds while the sine is measured.
                    std::vector<float> sine ((size_t) rate);
                    for (size_t i = 0; i < sine.size(); ++i)
                        sine[i] = ((double) i < rate * 0.3 ? 0.24f : level) * (float) std::sin (2.0 * pi * 220.0 * (double) i / rate);
                    const auto out = render ({ amp }, sine, rate, 128, false).audio.left;
                    double harmonics = 0.0, fundamental = 0.0;
                    for (int h = 1; h <= 12; ++h)
                    {
                        std::complex<double> bin {};
                        for (size_t i = out.size() / 2; i < out.size(); ++i)
                            bin += (double) out[i] * std::polar (1.0, -2.0 * pi * 220.0 * h * (double) i / rate);
                        (h == 1 ? fundamental : harmonics) += std::norm (bin);
                    }
                    std::printf ("      THD @%.1f: %5.1f %%\n", level, 100.0 * std::sqrt (harmonics / fundamental));
                }
            }
        std::cout << "(last column: crest factor dB)\n";
        return 0;
    }

    Stereo dry { di, di };
    printRow ("(dry DI)", analyse (dry, rate), 0.0);
    writeWav (folder.getChildFile ("00 dry DI.wav"), dry, rate);

    int index = 1;
    for (const auto& preset : lm::FxPresets::factory())
    {
        const auto result = render (preset.stack, di, rate, 128, stereo);
        printRow (preset.name, analyse (result.audio, rate), seconds / std::max (1.0e-9, result.secondsTaken));
        const auto name = juce::String (index++).paddedLeft ('0', 2) + " " + juce::File::createLegalFileName (preset.name) + ".wav";
        writeWav (folder.getChildFile (name), result.audio, rate);
    }
    std::cout << "\nWAVs: " << folder.getFullPathName() << "\n"
              << "Bands are each band's share of the total power (dB); side is side/mid power (dB).\n";
    return 0;
}
