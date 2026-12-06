#pragma once

// Long-run (soak) checks of the FX chains at the device's real block size: a repeating DI
// programme (normal, very hot and quiet playing, long sustains, silent gaps with a hum and
// hiss floor) through a live MixerFxStack and optional replayed MixerFxPlayback racks, with
// pedal automation (wah sweeps and toe toggles, whammy pedal, tapped delay times, the
// volume pedal). Reports non-finite samples, peaks, per-second level growth between cycles
// of the identical programme (state that builds up over time) and per-block CPU time.
// Shared by the SoakFx test (short) and LoopMindRender --soak (minutes).

#include "ToneRig.h"
#include "engine/AmpCab.h"

#include <chrono>
#include <functional>
#include <string>

namespace soak
{
using namespace lm;

/** A long sustained chord (8 s strings), peaking at `peakDb`. */
inline std::vector<float> sustainedChord (double rate, double seconds, float peakDb)
{
    std::vector<float> out ((size_t) (rate * seconds), 0.0f);
    uint32_t seed = 77;
    for (const auto note : { 40, 47, 52, 56, 59, 64 })
        tonerig::pluck (out, rate, 0.05 + 0.01 * (note % 7), note, 0.9f, 8.0, 0.8, seed++);
    tonerig::pickupFilter (out, rate);
    float peak = 1.0e-6f;
    for (const auto v : out)
        peak = std::max (peak, std::abs (v));
    const auto gain = std::pow (10.0f, peakDb / 20.0f) / peak;
    for (auto& v : out)
        v *= gain;
    return out;
}

/** One cycle of the input programme (the same samples every cycle, so cycles compare). */
struct Programme
{
    std::vector<float> audio;
    double rate = 48000.0;
    double seconds() const noexcept { return (double) audio.size() / rate; }
};

/** About 60 s: playing at -8 dBFS, a gap, playing at -0.5 dBFS with a few clipped picks,
    an 8 s sustain, a gap, quiet playing at -20 dBFS, a 9 s gap (past the leveller's re-acquire
    time). `compact`: 6 s of the hot playing and a 6 s gap (12 s, for the regression test; the gap is
    measured in its last second, once delay and reverb tails have rung out). Mains hum (50 Hz and harmonics) at `humDb` and white hiss 16 dB under it throughout. */
inline Programme programme (double rate, float humDb = -62.0f, bool compact = false)
{
    Programme p;
    p.rate = rate;
    auto& out = p.audio;
    const auto silence = [&] (double seconds) { out.insert (out.end(), (size_t) (rate * seconds), 0.0f); };
    const auto append = [&] (const std::vector<float>& v) { out.insert (out.end(), v.begin(), v.end()); };
    if (! compact)
    {
        append (tonerig::diGuitar (rate, -8.0f));
        silence (4.0);
    }
    {
        auto hot = tonerig::diGuitar (rate, -0.5f);
        for (size_t i = 0; i < hot.size(); i += (size_t) (rate * 0.9))
            for (size_t k = i; k < std::min (hot.size(), i + 40); ++k)
                hot[k] = std::clamp (hot[k] * 3.0f, -1.0f, 1.0f);   // interface clipping on a hard pick
        if (compact)
            hot.resize ((size_t) (rate * 6.0));   // the single-note line and the chugs
        append (hot);
    }
    if (compact)
    {
        silence (6.0);   // the ambience tails ring out before the gap is measured
    }
    else
    {
        append (sustainedChord (rate, 8.0, -6.0f));
        silence (3.0);
        append (tonerig::diGuitar (rate, -20.0f));
        silence (9.0);
    }

    const auto hum = std::pow (10.0f, humDb / 20.0f);
    tonerig::Noise noise;
    for (size_t i = 0; i < out.size(); ++i)
    {
        const auto t = (double) i / rate;
        const auto h = 0.7 * std::sin (2.0 * tonerig::pi * 50.0 * t) + 0.4 * std::sin (2.0 * tonerig::pi * 150.0 * t + 0.3)
                       + 0.25 * std::sin (2.0 * tonerig::pi * 250.0 * t + 1.1);
        out[i] += hum * (float) h + 0.16f * hum * noise.next();
    }
    return p;
}

/** When sustainedNote() picks its note (seconds): the noise floor plays alone before it, as in a pause. */
constexpr double kNoteStart = 2.0;

/** One long, slowly decaying note (A2 and its partials, the fundamental's T60 `t60` seconds, the
    upper partials faster, through the pickup), peaking at `peakDb`: a ringing note whose tail
    should fade out on its own. Silence before kNoteStart. */
inline std::vector<float> sustainedNote (double rate, double seconds, float peakDb, double t60 = 12.0)
{
    std::vector<float> out ((size_t) (rate * seconds), 0.0f);
    const auto start = (size_t) (kNoteStart * rate);
    const auto hz = 110.0;
    for (int n = 1; n <= 14; ++n)
    {
        const auto partial = hz * n * (1.0 + 0.0004 * n * n);   // slight string stiffness
        if (partial > rate * 0.45)
            break;
        // plucked near 1/8 of the string: harmonics fall about 1/n, the 8th is weak
        const auto amplitude = std::abs (std::sin (tonerig::pi * n / 8.0)) / n;
        const auto decay = std::log (1000.0) / (t60 / (1.0 + 0.3 * (n - 1)));
        const auto omega = 2.0 * tonerig::pi * partial / rate;
        for (size_t i = start; i < out.size(); ++i)
        {
            const auto t = (double) (i - start) / rate;
            const auto attack = std::min (1.0, t / 0.001);
            out[i] += (float) (attack * amplitude * std::exp (-decay * t) * std::sin (omega * (double) (i - start) + 0.3 * n));
        }
    }
    tonerig::pickupFilter (out, rate);
    float peak = 1.0e-9f;
    for (const auto v : out)
        peak = std::max (peak, std::abs (v));
    const auto gain = std::pow (10.0f, peakDb / 20.0f) / peak;
    for (auto& v : out)
        v *= gain;
    return out;
}

/** Adds an input noise floor: below -80 dB white hiss at `levelDb` RMS, otherwise the soak
    programme's mains hum at `levelDb` (and its hiss). */
inline void addNoiseFloor (std::vector<float>& signal, double rate, float levelDb)
{
    const auto level = std::pow (10.0f, levelDb / 20.0f);
    tonerig::Noise noise;
    for (size_t i = 0; i < signal.size(); ++i)
    {
        if (levelDb < -80.0f)
        {
            signal[i] += level * 1.7320508f * noise.next();   // uniform: RMS = amplitude / sqrt 3
            continue;
        }
        const auto t = (double) i / rate;
        const auto h = 0.7 * std::sin (2.0 * tonerig::pi * 50.0 * t) + 0.4 * std::sin (2.0 * tonerig::pi * 150.0 * t + 0.3)
                       + 0.25 * std::sin (2.0 * tonerig::pi * 250.0 * t + 1.1);
        signal[i] += level * (float) h + 0.16f * level * noise.next();
    }
}

/** Runs `config` over the mono `input` (fed to both channels) at `block` samples with the
    volume pedal's gain `pedalGain` applied before the chain, as the engine does; the chain
    is told the input's level before the pedal. Returns the left output. */
inline std::vector<float> renderWithPedal (const FxStackConfig& config, const std::vector<float>& input, double rate,
                                           int block, float pedalGain)
{
    MixerFxStack stack (config);
    stack.prepare (rate, block);
    std::vector<float> left ((size_t) block), right ((size_t) block), key ((size_t) block), out;
    out.reserve (input.size());
    for (size_t offset = 0; offset < input.size(); offset += (size_t) block)
    {
        const auto n = (int) std::min<size_t> ((size_t) block, input.size() - offset);
        for (int i = 0; i < n; ++i)
        {
            const auto x = input[offset + (size_t) i];
            key[(size_t) i] = std::abs (x);
            left[(size_t) i] = right[(size_t) i] = x * pedalGain;
        }
        float* channels[] { left.data(), right.data() };
        stack.setGateKey (key.data());
        stack.process (channels, 2, n);
        out.insert (out.end(), left.begin(), left.begin() + n);
    }
    return out;
}

struct Options
{
    double seconds = 180.0;
    int block = 32;
    bool automate = true;
    bool timing = true;
};

struct Report
{
    long long nonFinite = 0;
    double firstNonFiniteSeconds = -1.0;
    float peak = 0.0f;
    double peakSeconds = 0.0;
    /** Output samples past -1 dBFS (where the engine's output limiter bends) in each cycle. */
    std::vector<long long> hotPerCycle;
    /** Largest rise (dB) of a one-second output RMS over the same second of the first cycle. */
    double growthDb = 0.0;
    double growthSeconds = 0.0;
    /** The quietest-input seconds of the programme: output RMS (dBFS) in the first and last cycle. */
    double gapFirstDb = -200.0, gapLastDb = -200.0;
    /** Output RMS (dBFS) of every second of the first cycle. */
    std::vector<double> firstCycleDb;
    double meanBlockUs = 0.0, medianBlockUs = 0.0, maxBlockUs = 0.0, p999BlockUs = 0.0;
    long long overruns = 0, blocks = 0;
    std::vector<double> minuteMeanUs;
    /** Mean block time while the input carries playing (> -40 dBFS) and while it is quiet. */
    double playingMeanUs = 0.0, quietMeanUs = 0.0;
    long long playingOverruns = 0, quietOverruns = 0;
};

/** Automation of the pedals a guitarist moves while playing, applied before each block. */
inline void automate (MixerFxStack& stack, int64_t sample, double rate)
{
    const auto t = (double) sample / rate;
    // Expression pedal on the wah: sweeps (2 Hz, then fast 6 Hz rocks), the toe switch every 7 s.
    const auto sweepHz = std::fmod (t, 20.0) < 14.0 ? 2.0 : 6.0;
    stack.setWahPosition ((float) (0.5 - 0.5 * std::cos (2.0 * tonerig::pi * sweepHz * t)));
    const auto toe = (int64_t) (t / 7.0);
    stack.setEffectBypassed (FxType::Wah, toe % 3 == 2);
    // Whammy: pedal rocked heel to toe and back over 1.5 s, mode stepping every 11 s.
    stack.setEffectParameter (FxType::Whammy, WhammyParam::Pedal, (float) (0.5 - 0.5 * std::cos (2.0 * tonerig::pi * t / 1.5)));
    stack.setEffectParameter (FxType::Whammy, WhammyParam::Mode, (float) ((int64_t) (t / 11.0) % 9));
    // Tapped delay times every 5 s (10 ms .. 2 s, including the extremes).
    static constexpr float taps[] { 380.0f, 10.0f, 2000.0f, 125.0f, 750.0f, 11.0f, 1999.0f, 333.0f };
    stack.setEffectParameter (FxType::Delay, DelayParam::Time, taps[(size_t) ((int64_t) (t / 5.0) % 8)]);
}

/** The volume pedal (input gain, 0..1) as the engine applies it before the chain. */
inline float volumePedal (double t) noexcept
{
    const auto phase = std::fmod (t, 30.0);
    if (phase < 20.0)
        return 1.0f;
    return (float) std::clamp (0.5 + 0.5 * std::cos (2.0 * tonerig::pi * (phase - 20.0) / 5.0), 0.0, 1.0);   // swells
}

/** Runs `live` (and `replay` racks fed by the same programme at other offsets, like loops
    replaying through their tracks' FX) for opt.seconds. The live chain's output is analysed;
    timing covers every chain of the block. */
inline Report run (const FxStackConfig& live, const std::vector<FxStackConfig>& replay, const Programme& prog,
                   const Options& opt = {})
{
    const auto rate = prog.rate;
    const auto block = opt.block;
    MixerFxStack stack (live);
    stack.prepare (rate, block);
    std::vector<std::unique_ptr<MixerFxPlayback>> racks;
    for (const auto& config : replay)
    {
        MixerFxStack source (config);
        auto rack = std::make_unique<MixerFxPlayback>();
        rack->prepare (rate, block);
        rack->setState (source.snapshot());
        racks.push_back (std::move (rack));
    }

    Report report;
    const auto cycle = (int64_t) prog.audio.size();
    const auto total = (int64_t) (opt.seconds * rate);
    const auto secondLength = (int64_t) rate;
    const auto secondsPerCycle = (size_t) (cycle / secondLength);
    std::vector<double> firstCycle (secondsPerCycle, -1.0);
    // The programme's quietest second (no playing, only hum): the end of the last gap.
    const auto gapSecond = secondsPerCycle - 1;
    double secondPower = 0.0;
    int64_t secondCount = 0;

    std::vector<float> left ((size_t) block), right ((size_t) block);
    std::vector<std::array<std::vector<float>, 2>> loopAudio (racks.size(), { std::vector<float> ((size_t) block), std::vector<float> ((size_t) block) });
    std::vector<double> blockUs;
    blockUs.reserve ((size_t) (total / block + 1));
    double minuteSum = 0.0;
    long long minuteBlocks = 0;
    double playingSum = 0.0, quietSum = 0.0;
    long long playingBlocks = 0, quietBlocks = 0;
    const auto budgetUs = 1.0e6 * block / rate;

    for (int64_t pos = 0; pos < total; pos += block)
    {
        const auto n = (int) std::min<int64_t> (block, total - pos);
        // Automation follows the programme cycle, so every cycle is the same performance.
        const auto t = (double) (pos % cycle) / rate;
        const auto pedal = opt.automate ? volumePedal (t) : 1.0f;
        float inputPeak = 0.0f;
        for (int i = 0; i < n; ++i)
        {
            const auto x = prog.audio[(size_t) ((pos + i) % cycle)] * pedal;
            left[(size_t) i] = x;
            right[(size_t) i] = x;
            inputPeak = std::max (inputPeak, std::abs (x));
        }
        const bool playing = inputPeak > 0.01f;
        for (size_t r = 0; r < racks.size(); ++r)
            for (int i = 0; i < n; ++i)
            {
                const auto x = prog.audio[(size_t) ((pos + i + (int64_t) (r + 1) * 7 * secondLength) % cycle)];
                loopAudio[r][0][(size_t) i] = x;
                loopAudio[r][1][(size_t) i] = x;
            }
        if (opt.automate)
            automate (stack, pos % cycle, rate);

        const auto begin = std::chrono::steady_clock::now();
        float* channels[] { left.data(), right.data() };
        stack.process (channels, 2, n);
        for (size_t r = 0; r < racks.size(); ++r)
        {
            float* loop[] { loopAudio[r][0].data(), loopAudio[r][1].data() };
            racks[r]->process (loop, 2, n);
        }
        const auto us = std::chrono::duration<double, std::micro> (std::chrono::steady_clock::now() - begin).count();
        if (opt.timing)
        {
            blockUs.push_back (us);
            report.overruns += us > budgetUs;
            (playing ? playingSum : quietSum) += us;
            ++(playing ? playingBlocks : quietBlocks);
            (playing ? report.playingOverruns : report.quietOverruns) += us > budgetUs;
            minuteSum += us;
            if (++minuteBlocks * block >= (long long) (60.0 * rate))
            {
                report.minuteMeanUs.push_back (minuteSum / (double) minuteBlocks);
                minuteSum = 0.0;
                minuteBlocks = 0;
            }
        }

        for (int i = 0; i < n; ++i)
        {
            const auto p = pos + i;
            for (const auto v : { left[(size_t) i], right[(size_t) i] })
            {
                if (! std::isfinite (v))
                {
                    if (report.nonFinite++ == 0)
                        report.firstNonFiniteSeconds = (double) p / rate;
                    continue;
                }
                if (std::abs (v) > report.peak)
                {
                    report.peak = std::abs (v);
                    report.peakSeconds = (double) p / rate;
                }
                secondPower += 0.5 * (double) v * v;
                if (std::abs (v) > 0.891f)
                {
                    const auto c = (size_t) (p / cycle);
                    if (report.hotPerCycle.size() <= c)
                        report.hotPerCycle.resize (c + 1, 0);
                    ++report.hotPerCycle[c];
                }
            }
            if (++secondCount == secondLength)
            {
                const auto index = (size_t) (p / secondLength);
                const auto inCycle = (size_t) ((p % cycle) / secondLength);
                const auto db = 10.0 * std::log10 (std::max (1.0e-14, secondPower / (double) secondLength));
                if (inCycle < secondsPerCycle)
                {
                    if (index < secondsPerCycle)
                        firstCycle[inCycle] = db;
                    else if (inCycle > 0 && firstCycle[inCycle] > -1.0e9)
                    {
                        // Floor the reference at -100 dBFS: below that nothing is audible.
                        const auto rise = db - std::max (-100.0, firstCycle[inCycle]);
                        if (rise > report.growthDb)
                        {
                            report.growthDb = rise;
                            report.growthSeconds = (double) index;
                        }
                    }
                    if (inCycle == gapSecond)
                    {
                        if (index < secondsPerCycle)
                            report.gapFirstDb = db;
                        report.gapLastDb = db;
                    }
                }
                secondPower = 0.0;
                secondCount = 0;
            }
        }
    }

    if (! blockUs.empty())
    {
        double sum = 0.0;
        for (const auto us : blockUs)
            sum += us;
        report.blocks = (long long) blockUs.size();
        report.meanBlockUs = sum / (double) blockUs.size();
        report.maxBlockUs = *std::max_element (blockUs.begin(), blockUs.end());
        const auto k = (size_t) ((double) (blockUs.size() - 1) * 0.999);
        std::nth_element (blockUs.begin(), blockUs.begin() + (std::ptrdiff_t) k, blockUs.end());
        report.p999BlockUs = blockUs[k];
        const auto middle = blockUs.size() / 2;
        std::nth_element (blockUs.begin(), blockUs.begin() + (std::ptrdiff_t) middle, blockUs.end());
        report.medianBlockUs = blockUs[middle];
    }
    report.playingMeanUs = playingSum / (double) std::max (1LL, playingBlocks);
    report.quietMeanUs = quietSum / (double) std::max (1LL, quietBlocks);
    report.firstCycleDb = firstCycle;
    if (minuteBlocks > 0)
        report.minuteMeanUs.push_back (minuteSum / (double) minuteBlocks);
    return report;
}

/** Every FX type alone at extreme but legal settings (every parameter at its maximum, its
    minimum, and alternating), wet only; each amp voicing flat out; each cabinet. `namModel`
    and `userIr` are the library ids the NAM voicing / User IR cabinet use. */
inline std::vector<std::pair<std::string, FxStackConfig>> extremeStacks (uint32_t namModel, uint32_t userIr)
{
    std::vector<std::pair<std::string, FxStackConfig>> out;
    for (int type = 0; type < (int) FxType::Count; ++type)
    {
        const auto& info = fxTypeInfo ((FxType) type);
        if ((FxType) type == FxType::Amp)
        {
            for (int voicing = 0; voicing < kNumAmpVoicings; ++voicing)
                for (const auto knobs : { 10.0f, 0.0f })
                {
                    auto slot = defaultFxSlot (FxType::Amp);
                    slot.values = { (float) voicing, knobs, knobs, knobs, knobs, knobs > 0.0f ? 12.0f : -30.0f, (float) namModel, knobs };
                    out.push_back ({ std::string ("Amp ") + kAmpVoicingNames[voicing] + (knobs > 0.0f ? " max" : " min"), { slot } });
                }
            continue;
        }
        if ((FxType) type == FxType::Cab)
        {
            for (int cabinet = 0; cabinet < kNumCabinetChoices; ++cabinet)
            {
                auto slot = defaultFxSlot (FxType::Cab);
                slot.values = { (float) cabinet, 400.0f, 2000.0f, (float) userIr, (float) ((cabinet + 1) % kNumCabinetChoices), 1.0f };
                out.push_back ({ std::string ("Cab ") + kCabinetNames[cabinet], { slot } });
            }
            continue;
        }
        for (int variant = 0; variant < 4; ++variant)
        {
            auto slot = defaultFxSlot ((FxType) type);
            slot.mix = 1.0f;
            for (int i = 0; i < info.numParameters; ++i)
            {
                const auto& spec = info.parameters[(size_t) i];
                if (spec.hidden)
                    continue;
                const bool high = variant == 0 || (variant == 2 && i % 2 == 0) || (variant == 3 && i % 2 == 1);
                slot.values[(size_t) i] = high ? spec.maximum : spec.minimum;
            }
            static constexpr const char* names[] { " max", " min", " alt", " alt2" };
            out.push_back ({ std::string (info.name) + names[variant], { slot } });
        }
    }

    // Everything at once, pushed hard: what a long jam with the whole board on looks like.
    auto set = [] (FxType type, std::initializer_list<float> values, float mix)
    {
        auto slot = defaultFxSlot (type);
        std::copy (values.begin(), values.end(), slot.values.begin());
        slot.mix = mix;
        return slot;
    };
    out.push_back ({ "Whole board", {
        set (FxType::Whammy, { 0.0f, 0.0f, 1.0f }, 1.0f), set (FxType::Wah, { 0.5f, 4.0f }, 1.0f),
        set (FxType::AutoFunk, { 0.0f, 40.0f, 0.5f, 20.0f, 100.0f, 6000.0f, 12.0f }, 1.0f),
        set (FxType::Compressor, { -50.0f, 20.0f, 0.1f, 10.0f, 24.0f }, 1.0f), set (FxType::Drive, { 36.0f, 16000.0f, 12.0f }, 1.0f),
        set (FxType::Amp, { 3.0f, 10.0f, 10.0f, 10.0f, 10.0f, 12.0f }, 1.0f), set (FxType::Cab, { 2.0f, 20.0f, 20000.0f }, 1.0f),
        set (FxType::Eq, { 15.0f, 6000.0f, 15.0f, 15.0f, 20.0f, 20000.0f }, 1.0f),
        set (FxType::Phaser, { 5.0f, 1.0f, 0.85f, 1.0f, 1.0f }, 1.0f), set (FxType::Chorus, { 5.0f, 12.0f, 0.65f }, 1.0f),
        set (FxType::Tremolo, { 15.0f, 1.0f, 1.0f, 0.0f, 1.0f }, 1.0f), set (FxType::Delay, { 380.0f, 0.92f, 18000.0f }, 0.5f),
        set (FxType::Reverb, { 1.0f, 0.0f, 1.0f }, 0.5f), set (FxType::Room, { 1.0f, 1.0f, 12000.0f }, 0.5f) } });
    return out;
}
} // namespace soak
