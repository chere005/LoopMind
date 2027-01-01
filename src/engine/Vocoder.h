#pragma once

#include "InputProcessor.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>

namespace lm
{
constexpr const char* kVocoderKeyNames[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
constexpr const char* kVocoderChordNames[] { "One note", "Octaves", "Fifth", "Major", "Minor", "Major 7", "Minor 7", "Sus 4" };
constexpr const char* kVocoderSoundNames[] { "Saw", "Square", "Whisper" };
constexpr const char* kVocoderKeysNames[] { "Ignore keys", "Keys play it" };
constexpr int kNumVocoderChords = 8;

/** A channel vocoder: the voice's level in each of 20 bands shapes a built-in synth, so the synth
    speaks. The synth plays a chord set by the knobs, or the one last played on a keyboard
    (InputProcessor::setPlayedChord). No latency. process() is real-time safe and needs no memory
    beyond the object. */
class Vocoder
{
public:
    static constexpr int kBands = 20;
    static constexpr int kVoices = kMaxPlayedNotes;

    struct Settings
    {
        int key = 0, chord = 0, octave = 3, sound = 0;
        float formant = 0.0f;       // semitones the synth's bands sit above the voice's
        float consonants = 0.5f;    // how much of the voice's own s, t and k comes through
        float releaseMs = 40.0f;
        bool keys = true;
    };

    void prepare (double newRate) noexcept
    {
        rate = (float) newRate;
        for (int b = 0; b < kBands; ++b)
        {
            const auto place = (float) b / (float) (kBands - 1);
            centre[(size_t) b] = 110.0f * std::pow (7600.0f / 110.0f, place);
            // both the voice and a saw fall with frequency: lift the upper bands back
            level[(size_t) b] = kOutput * std::pow (centre[(size_t) b] / 110.0f, 0.42f);
        }
        tune (analysis, 0.0f);
        tunedFormant = 1.0e9f;   // the synth's bands are tuned by the next process()
        attack = coefficient (2.5f);
        glide = coefficient (8.0f);
        fade = coefficient (6.0f);
        reset();
    }

    void reset() noexcept
    {
        analysis.clear();
        synth[0].clear();
        synth[1].clear();
        envelope.fill (0.0f);
        hiss = {};
        for (auto& voice : voices)
            voice = {};
        started = false;
    }

    void setPlayedChord (const PlayedChord& chord) noexcept
    {
        if (chord.serial == played.serial)
            return;
        played = chord;
        usePlayed = chord.count > 0;
    }

    void process (float* const* data, int channels, int samples, const Settings& s) noexcept
    {
        const std::array<int, 3> knobs { s.key, s.chord, s.octave };
        if (knobs != lastKnobs)
        {
            if (knobsKnown)
                usePlayed = false;   // the player turned to the knobs' chord
            lastKnobs = knobs;
            knobsKnown = true;
        }
        chooseNotes (s);

        formant = started ? formant + 0.25f * (s.formant - formant) : s.formant;
        if (std::abs (s.formant - formant) < 0.01f)
            formant = s.formant;
        if (formant != tunedFormant)
        {
            tune (synth[0], formant);
            synth[1].copyTuning (synth[0]);
            tunedFormant = formant;
        }
        started = true;

        const auto release = coefficient (s.releaseMs);
        const auto sides = std::min (channels, 2);
        for (int i = 0; i < samples; ++i)
        {
            const auto voice = sides > 1 ? 0.5f * (data[0][i] + data[1][i]) : data[0][i];
            alignas (16) float band[kBands];
            analysis.run (voice, band);
            for (size_t b = 0; b < (size_t) kBands; ++b)
            {
                const auto now = std::abs (band[b]);
                envelope[b] += (now > envelope[b] ? attack : release) * (now - envelope[b]);
            }

            float carrier[2];
            nextCarrier (s.sound, carrier);
            // the voice above 5 kHz goes straight through: consonants have no pitch to borrow
            const auto sibilance = hiss.highPass (voice, hissCoefficient()) * s.consonants;
            for (int side = 0; side < sides; ++side)
            {
                alignas (16) float tone[kBands];
                synth[(size_t) side].run (carrier[side], tone);
                float sum = 0.0f;
                for (size_t b = 0; b < (size_t) kBands; ++b)
                    sum += tone[b] * envelope[b] * level[b];
                data[side][i] = sum + sibilance;
            }
        }
    }

    /** MIDI notes the synth is on now (the tests look). */
    int noteCount() const noexcept { return notes; }
    int note (int index) const noexcept { return noteNumbers[(size_t) index]; }

private:
    static constexpr float kOutput = 9.0f;   // about as loud as the voice going in (VocalFx test)
    static constexpr float kResonance = 4.2f;

    /** kBands band-passes, each two state-variable filters in a row, side by side for the compiler to vectorise. */
    struct Bank
    {
        std::array<float, kBands> a1 {}, a2 {}, a3 {}, gain {};
        std::array<std::array<float, kBands>, 2> ic1 {}, ic2 {};

        void clear() noexcept
        {
            for (auto* stage : { &ic1, &ic2 })
                for (auto& values : *stage)
                    values.fill (0.0f);
        }
        void copyTuning (const Bank& other) noexcept { a1 = other.a1; a2 = other.a2; a3 = other.a3; gain = other.gain; }

        void run (float input, float* out) noexcept
        {
            for (size_t b = 0; b < (size_t) kBands; ++b)
                out[b] = input;
            for (size_t stage = 0; stage < 2; ++stage)
            {
                auto& s1 = ic1[stage];
                auto& s2 = ic2[stage];
                for (size_t b = 0; b < (size_t) kBands; ++b)
                {
                    const auto v3 = out[b] - s2[b];
                    const auto v1 = a1[b] * s1[b] + a2[b] * v3;
                    const auto v2 = s2[b] + a2[b] * s1[b] + a3[b] * v3;
                    s1[b] = 2.0f * v1 - s1[b];
                    s2[b] = 2.0f * v2 - s2[b];
                    out[b] = v1 * gain[b];
                }
            }
        }
    };

    struct Hiss
    {
        float low1 = 0.0f, low2 = 0.0f;
        float highPass (float x, float c) noexcept
        {
            low1 += c * (x - low1);
            const auto once = x - low1;
            low2 += c * (once - low2);
            return once - low2;
        }
    };

    struct Voice
    {
        float frequency = 0.0f, target = 0.0f;
        float gain = 0.0f, wanted = 0.0f;
        std::array<float, 2> phase { 0.0f, 0.37f };
    };

    float coefficient (float ms) const noexcept { return 1.0f - std::exp (-1.0f / std::max (1.0f, ms * 0.001f * rate)); }
    float hissCoefficient() const noexcept { return hissLowPass; }

    void tune (Bank& bank, float semitones) noexcept
    {
        const auto shift = std::exp2 (semitones / 12.0f);
        const auto k = 1.0f / kResonance;
        for (size_t b = 0; b < (size_t) kBands; ++b)
        {
            const auto f = std::clamp (centre[b] * shift, 20.0f, 0.42f * rate);
            const auto g = std::tan (std::numbers::pi_v<float> * f / rate);
            bank.a1[b] = 1.0f / (1.0f + g * (g + k));
            bank.a2[b] = g * bank.a1[b];
            bank.a3[b] = g * bank.a2[b];
            bank.gain[b] = k;
        }
        hissLowPass = 1.0f - std::exp (-2.0f * std::numbers::pi_v<float> * std::min (0.4f, 5000.0f / rate));
    }

    void chooseNotes (const Settings& s) noexcept
    {
        struct Chord { int count; std::array<int, 4> steps; };
        static constexpr std::array<Chord, kNumVocoderChords> chords {{
            { 1, { 0 } }, { 3, { 0, 12, 24 } }, { 3, { 0, 7, 12 } }, { 4, { 0, 4, 7, 12 } }, { 4, { 0, 3, 7, 12 } },
            { 4, { 0, 4, 7, 11 } }, { 4, { 0, 3, 7, 10 } }, { 4, { 0, 5, 7, 12 } } }};
        if (s.keys && usePlayed)
        {
            notes = std::clamp (played.count, 0, kVoices);
            for (int n = 0; n < notes; ++n)
                noteNumbers[(size_t) n] = played.notes[(size_t) n];
        }
        else
        {
            const auto& chord = chords[(size_t) std::clamp (s.chord, 0, kNumVocoderChords - 1)];
            notes = chord.count;
            for (int n = 0; n < notes; ++n)
                noteNumbers[(size_t) n] = 12 * (s.octave + 1) + s.key + chord.steps[(size_t) n];
        }
        for (int v = 0; v < kVoices; ++v)
        {
            auto& voice = voices[(size_t) v];
            voice.wanted = v < notes ? 1.0f / std::sqrt ((float) notes) : 0.0f;
            if (v >= notes)
                continue;
            voice.target = std::min (440.0f * std::exp2 ((float) (noteNumbers[(size_t) v] - 69) / 12.0f), 0.2f * rate);
            if (voice.gain < 1.0e-4f || ! started)
                voice.frequency = voice.target;   // (a silent voice starts on its note, a sounding one glides)
            if (! started)
                voice.gain = voice.wanted;
        }
    }

    /** Band-limits a step at the phase wrap (PolyBLEP). */
    static float blep (float phase, float step) noexcept
    {
        if (phase < step)
        {
            const auto t = phase / step;
            return t + t - t * t - 1.0f;
        }
        if (phase > 1.0f - step)
        {
            const auto t = (phase - 1.0f) / step;
            return t * t + t + t + 1.0f;
        }
        return 0.0f;
    }

    float noise() noexcept
    {
        seed = seed * 1664525u + 1013904223u;
        return (float) (int32_t) seed * (1.0f / 2147483648.0f);
    }

    void nextCarrier (int sound, float (&out)[2]) noexcept
    {
        if (sound == 2)
        {
            out[0] = 0.8f * noise();
            out[1] = 0.8f * noise();
            return;
        }
        out[0] = out[1] = 0.0f;
        for (auto& voice : voices)
        {
            voice.gain += fade * (voice.wanted - voice.gain);
            if (voice.wanted == 0.0f && voice.gain < 1.0e-4f)
            {
                voice.gain = 0.0f;
                continue;
            }
            voice.frequency += glide * (voice.target - voice.frequency);
            for (size_t side = 0; side < 2; ++side)
            {
                // a few cents apart, left and right: wide in stereo, a slow beat in mono
                const auto step = voice.frequency * (side == 0 ? 0.9977f : 1.0023f) / rate;
                auto& phase = voice.phase[side];
                phase += step;
                if (phase >= 1.0f)
                    phase -= 1.0f;
                float wave;
                if (sound == 1)
                {
                    const auto half = phase < 0.5f ? phase + 0.5f : phase - 0.5f;
                    wave = (phase < 0.5f ? 0.7f : -0.7f) + 0.7f * (blep (phase, step) - blep (half, step));
                }
                else
                    wave = 2.0f * phase - 1.0f - blep (phase, step);
                out[side] += wave * voice.gain;
            }
        }
    }

    float rate = 48000.0f, attack = 0.0f, glide = 0.0f, fade = 0.0f, hissLowPass = 0.0f;
    float formant = 0.0f, tunedFormant = 1.0e9f;
    std::array<float, kBands> centre {}, level {}, envelope {};
    Bank analysis;
    std::array<Bank, 2> synth;
    Hiss hiss;
    std::array<Voice, kVoices> voices {};
    std::array<int, kVoices> noteNumbers {};
    int notes = 0;
    std::array<int, 3> lastKnobs {};
    bool knobsKnown = false, usePlayed = false, started = false;
    PlayedChord played;
    uint32_t seed = 0x2545f491u;
};
} // namespace lm
