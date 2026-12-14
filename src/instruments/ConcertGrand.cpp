// Stereo Salamander Grand Piano v3 by Alexander Holm (CC BY 3.0).
// See assets/piano/NOTICE.txt and tools/piano/pack-grand.py.
#include "ConcertGrand.h"
#include "VoicePool.h"
#include "DspKit.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <chrono>
#include <thread>

namespace lm
{
namespace
{
constexpr int kRate = 48000;
constexpr int kFirst = 21, kLast = 108, kUndamped = 89;
constexpr int kRoots = 30, kLayers = 16;
constexpr int kHead = kRate;    // the first second of every strike is always resident

struct Frame { int16_t l, r; };
using Wave = std::vector<Frame>;

// The worker owns the tail buffer. The low bit publishes its contents. Each
// sounding voice holds two units until its final read, including during fades.
// Eviction can only succeed when there are no readers.
struct Strike
{
    Wave attack, tail;
    float bodyRms = 0.0f;
    std::atomic<unsigned> state { 0 };
    int entry = -1;
    static constexpr unsigned ready = 1, reader = 2;
    bool wanted() const noexcept { return state.load() >= reader; }
    bool available() const noexcept { return (state.load() & ready) != 0; }
};

struct Bank
{
    std::array<Strike, kRoots * kLayers> strikes;
    std::array<Wave, kLast - kFirst + 1> keys;
    std::array<Wave, 23 * 3> rings;
    juce::ZipFile archive;
    std::atomic<bool> stopping { false };
    std::thread worker;
    bool valid = false;

    static juce::File findBank()
    {
        const auto dir = juce::File::getSpecialLocation (juce::File::currentExecutableFile).getParentDirectory();
       #if JUCE_MAC
        const auto bundle = dir.getSiblingFile ("Resources").getChildFile ("ConcertGrand.zip");
        if (bundle.existsAsFile()) return bundle;
       #endif
        return dir.getChildFile ("ConcertGrand.zip");
    }

    // All disk access and decompression happen outside the audio callback.
    bool decode (int entry, Wave& dest, int start, int limit)
    {
        if (entry < 0) return false;
        std::unique_ptr<juce::InputStream> stream (archive.createStreamForEntry (entry));
        if (! stream) return false;
        juce::OggVorbisAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> file (format.createReaderFor (stream.release(), true));
        if (! file || file->sampleRate != kRate || file->numChannels != 2
            || file->lengthInSamples <= start || file->lengthInSamples > 18 * kRate)
            return false;
        const int length = std::min (limit, (int) file->lengthInSamples - start);
        dest.resize ((size_t) length);
        juce::AudioBuffer<float> buffer (2, 8192);
        const auto pcm = [] (float x) { return (int16_t) (std::clamp (x, -1.0f, 1.0f) * 32767.0f); };
        for (int i = 0; i < length; i += buffer.getNumSamples())
        {
            const int n = std::min (length - i, buffer.getNumSamples());
            if (! file->read (&buffer, 0, n, start + i, true, true)) return false;
            for (int j = 0; j < n; ++j)
                dest[(size_t) (i + j)] = { pcm (buffer.getSample (0, j)), pcm (buffer.getSample (1, j)) };
        }
        return true;
    }

    bool loadRoot (int root)
    {
        const int midi = kFirst + 3 * root;
        const auto name = juce::String (midi) + "-";
        for (int layer = 0; layer < kLayers; ++layer)
        {
            auto& s = strikes[(size_t) (kLayers * root + layer)];
            s.entry = archive.getIndexOfFileName ("note-" + name + juce::String (layer + 1) + ".ogg");
            if (! decode (s.entry, s.attack, 0, kHead + 2) || s.attack.size() != kHead + 2) return false;
            constexpr int body = kRate * 4 / 10;
            double energy = 0.0;
            for (int i = 0; i < body; ++i)
            {
                const auto frame = s.attack[(size_t) i];
                energy += (double) frame.l * frame.l + (double) frame.r * frame.r;
            }
            s.bodyRms = (float) (std::sqrt (energy / (2 * body)) / 32768.0);
            if (s.bodyRms < 0.0001f) return false;
        }
        for (int i = 0; i < 3; ++i)
        {
            if (midi + i <= kLast)
                if (! decode (archive.getIndexOfFileName ("key-" + juce::String (midi + i) + ".ogg"),
                              keys[(size_t) (root * 3 + i)], 0, kRate)) return false;
            if (midi < kUndamped)
                if (! decode (archive.getIndexOfFileName ("ring-" + name + juce::String (i) + ".ogg"),
                              rings[(size_t) (root * 3 + i)], 0, 3 * kRate)) return false;
        }
        return true;
    }

    Bank() : archive (findBank())
    {
        if (archive.getNumEntries() != (int) (strikes.size() + keys.size() + rings.size())) return;
        std::atomic<int> roots { 0 };
        std::atomic<bool> ok { true };
        {
            std::array<std::thread, 4> loaders;
            for (auto& loader : loaders)
                loader = std::thread ([&]
                {
                    for (int root; (root = roots.fetch_add (1)) < kRoots && ok.load();)
                        if (! loadRoot (root)) ok.store (false);
                });
            for (auto& loader : loaders) loader.join();
        }
        if (! ok.load()) return;
        valid = true;
        worker = std::thread ([this]
        {
            while (! stopping.load())
            {
                for (auto& s : strikes)
                {
                    if (stopping.load()) return;
                    if (s.wanted() && ! s.available())
                    {
                        // Include one overlap frame for the cubic interpolator.
                        if (! decode (s.entry, s.tail, kHead - 1, kRate * 17)) s.tail.clear();
                        s.state.fetch_or (Strike::ready);
                    }
                    else if (! s.wanted() && s.available())
                    {
                        unsigned unused = Strike::ready;
                        if (s.state.compare_exchange_strong (unused, 0))
                            Wave().swap (s.tail);
                    }
                }
                std::this_thread::sleep_for (std::chrono::milliseconds (10));
            }
        });
    }

    ~Bank()
    {
        stopping.store (true);
        if (worker.joinable()) worker.join();
    }
};

Bank& samples()
{
    static Bank bank;   // shared by every track, loaded on first Concert Grand selection
    return bank;
}

// Four-point cubic interpolation. Pitches inside the keyboard are never
// transposed more than one semitone from a recorded root before pitch bend.
float cubic (float a, float b, float c, float d, float t) noexcept
{
    const float p = c - a;
    return (b + 0.5f * t * (p + t * (2.0f * a - 5.0f * b + 4.0f * c - d
                                      + t * (3.0f * (b - c) + d - a)))) / 32768.0f;
}

void addFrame (const Wave& wave, double pos, float gain, float& left, float& right) noexcept
{
    const auto i = (size_t) pos;
    const auto t = (float) (pos - (double) i);
    const auto a = wave[i > 0 ? i - 1 : 0], b = wave[i], c = wave[i + 1], d = wave[i + 2];
    left += gain * cubic (a.l, b.l, c.l, d.l, t);
    right += gain * cubic (a.r, b.r, c.r, d.r, t);
}

struct Noise
{
    const Wave* sound = nullptr;
    double pos = 0.0;
    float level = 0.0f;

    void tick (double step, float gain, float& l, float& r) noexcept
    {
        if (sound == nullptr) return;
        const auto end = std::min (1.5 * kRate, (double) sound->size() - 2);
        if (pos >= end) { sound = nullptr; return; }
        const float fade = (float) std::min (1.0, (end - pos) / (0.15 * kRate));
        addFrame (*sound, pos, level * gain * fade, l, r);
        pos += step;
    }
};

struct GrandVoice : VoiceBase
{
    Strike* strike = nullptr;
    const Wave* key = nullptr;
    const Wave* ring = nullptr;
    double pos = 0.0, step = 1.0, keyStep = 1.0;
    float level = 0.0f, releaseK = 0.0f, damper = 1.0f, hammerLevel = 0.0f;
    Noise keyNoise, resonance;

    void stop() noexcept
    {
        if (strike != nullptr) strike->state.fetch_sub (Strike::reader);
        strike = nullptr;
        active = false;
    }

    void start (Bank& bank, float velocity, float hammer, float releaseTime, double rate) noexcept
    {
        if (strike != nullptr) strike->state.fetch_sub (Strike::reader);  // recycled fade slot
        const int root = std::clamp ((note - kFirst + 1) / 3, 0, kRoots - 1);
        const int midi = kFirst + root * 3;
        // Measured corrections in cents. Keep a gradual octave stretch and
        // centre the middle register on A440 for playing with other tracks.
        constexpr int cents[kRoots] { 5, 21, 2, 0, -2, 3, 5, 0, 1, 10, 0, 6, -1, 3, 0,
                                      3, -1, -2, -1, -2, -3, 0, 0, -5, 0, -9, -3, -10, -15, -10 };
        keyStep = kRate / rate;
        step = keyStep * std::exp2 (((double) (note - midi) + cents[root] * 0.01) / 12.0);
        const float touch = std::clamp (velocity + (hammer - 0.5f) * 0.36f, 0.0f, 1.0f);
        const int layer = std::min (15, (int) (touch * 16.0f));
        strike = &bank.strikes[(size_t) (root * kLayers + layer)];
        strike->state.fetch_add (Strike::reader);
        pos = 0.0;
        damper = 1.0f;
        // Even out mic level changes at layer boundaries without blending
        // unrelated attacks (which would cause phase cancellation). Keep the
        // short treble strings quieter and leave some of each key's character.
        const float target = 0.094f * std::pow (velocity * 1.27f, 1.5f)
                             * std::exp2 (-std::max (0, note - 69) / 19.0f);
        const float natural = 0.78f * std::pow (velocity, 0.58f);
        level = natural * std::clamp (std::pow (target / (strike->bodyRms * natural), 0.85f), 0.2f, 2.0f);
        releaseK = dsp::decayCoeff ((0.20 + releaseTime * 0.78) * std::exp2 ((60.0 - note) / 43.0), rate);
        key = &bank.keys[(size_t) (std::clamp (note, kFirst, kLast) - kFirst)];
        const int ringLayer = touch > 0.7f ? 1 : touch > 0.35f ? 0 : 2;
        ring = note < kUndamped ? &bank.rings[(size_t) (root * 3 + ringLayer)] : nullptr;
        hammerLevel = hammer * velocity * 0.021f;
        keyNoise = resonance = {};
    }

    void liftKey() noexcept
    {
        keyNoise = { key, 0.0, hammerLevel * (float) std::exp (-pos / (kRate * 2.5)) };
    }

    void release() noexcept
    {
        if (ring != nullptr)
            resonance = { ring, 0.0, level * (float) std::exp (-pos / kRate) };
    }

    float loudness() const noexcept { return level * damper / (1.0f + (float) pos / kRate); }

    void render (float* left, float* right, int n, double bend, float res) noexcept
    {
        const bool damped = ! keyDown && ! sustained && note < kUndamped;
        const auto speed = step * bend;
        const bool tailReady = strike->available() && ! strike->tail.empty();
        for (int i = 0; i < n; ++i)
        {
            const float steal = nextFade();
            if (steal <= 0.0f) { stop(); break; }
            if (damped) damper *= releaseK;
            if (damper > 0.0001f)
            {
                const auto& wave = pos < kHead ? strike->attack : strike->tail;
                const auto p = pos < kHead ? pos : pos - (kHead - 1);
                // On a stalled disk let the resident audio fade out, never
                // block a callback or restart a tail halfway through a note.
                if (! tailReady && pos > kHead - 2400)
                    damper = std::min (damper, (float) std::max (0.0, (kHead - pos) / 2400.0));
                // The resident tail ends at 17 s: a string still sounding there fades out
                // over its last 0.1 s instead of stopping on a non-zero sample.
                const auto remain = (double) wave.size() - 2.0 - p;
                if (damper > 0.0f && remain > 0.0)
                {
                    const auto end = pos < kHead ? 1.0f : (float) std::min (1.0, remain / (0.1 * kRate));
                    addFrame (wave, p, level * damper * steal * end, left[i], right[i]);
                }
                else
                    damper = 0.0f;
            }
            keyNoise.tick (keyStep, steal, left[i], right[i]);
            resonance.tick (speed, res * steal, left[i], right[i]);
            pos += speed;
            if (damper <= 0.0001f && ! keyNoise.sound && ! resonance.sound) { stop(); break; }
        }
    }
};

class SampledPiano final : public ConcertGrand
{
public:
    explicit SampledPiano (Bank& b) : bank (b) {}
    ~SampledPiano() override { reset(); }

    void start (int note, float velocity, float hammer, float release, double rate) noexcept override
    {
        voices.sampleRate = rate;
        // Let released strings ring under the pedal without stealing the
        // bass as soon as a player rolls several chords together.
        int ringing = 0;
        for (const auto& v : voices.voices)
            if (v.active && ! v.dying && ! v.keyDown) ++ringing;
        voices.limit = kInstrumentVoiceLimit + std::min (ringing, kExtraStrings);
        voices.allocate (note).start (bank, velocity, hammer, release, rate);
    }
    void noteOff (int note, bool pedal) noexcept override
    {
        for (auto& v : voices.voices)
            if (v.active && v.keyDown && v.note == note && ! v.dying) v.liftKey();
        voices.noteOff (note, pedal);
    }
    void sustain (bool down) noexcept override
    {
        // Catch a string that is still moving when the pedal goes back down.
        if (down)
            for (auto& v : voices.voices)
                if (v.active && ! v.dying && ! v.keyDown && v.damper > 0.05f && v.note < kUndamped)
                    v.sustained = true;
        voices.sustain (down);
    }
    int count() const noexcept override { return voices.countSounding(); }
    void reset() noexcept override { for (auto& v : voices.voices) v.stop(); }
    void fadeAll() noexcept override { voices.fadeAll(); }
    void mix (float* left, float* right, int n, float bend, float res) noexcept override
    {
        const double ratio = std::exp2 (bend / 12.0);
        for (auto& v : voices.voices)
            if (v.active) v.render (left, right, n, ratio, res);
    }

private:
    Bank& bank;
    static constexpr int kExtraStrings = 48;
    VoicePool<GrandVoice, kInstrumentVoiceSlots + kExtraStrings> voices;
};
} // namespace

std::unique_ptr<ConcertGrand> ConcertGrand::create()
{
    auto& bank = samples();
    if (! bank.valid) return {};
    return std::make_unique<SampledPiano> (bank);
}

bool ConcertGrand::waitForTails()
{
    auto& bank = samples();
    if (! bank.valid) return false;
    for (int retry = 0; retry < 2000; ++retry)
    {
        if (std::none_of (bank.strikes.begin(), bank.strikes.end(),
                          [] (const Strike& s) { return s.wanted() && ! s.available(); }))
            return true;
        std::this_thread::sleep_for (std::chrono::milliseconds (2));
    }
    return false;
}
} // namespace lm
