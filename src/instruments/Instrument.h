#pragma once

#include "../engine/InputProcessor.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>

namespace lm
{
/** The synthesis engine behind a preset. */
enum class InstrumentEngine : uint8_t { Piano, FmKeys, Organ, Synth, Pads };

constexpr int kInstrumentMacros = 5;
/** Notes that can sound at once (per instrument track). A voice stolen at the limit fades
    out over a few milliseconds on one of the spare voices, so stealing never clicks. */
constexpr int kInstrumentVoiceLimit = 16;
constexpr int kInstrumentVoiceSlots = kInstrumentVoiceLimit + 4;

struct InstrumentPresetInfo
{
    const char* id;          // stored in projects / settings (never renamed)
    const char* name;        // shown in the UI
    const char* category;    // "Pianos" / "Synths"
    InstrumentEngine engine;
    int variant;             // the engine's patch index
    std::array<const char*, kInstrumentMacros> macroNames;
    std::array<float, kInstrumentMacros> macroDefaults;
    /** Output trim in dB, measured so that every preset's velocity-100 triad is about as loud as a
        monitored guitar (tests/MonitorTests.cpp, "MonitorLevels"): the pianos were 20 dB under it.
        Applied before the output's soft knee. Pads banks keep 0. */
    float trimDb;
};

namespace InstrumentPresets
{
    int count() noexcept;
    const InstrumentPresetInfo& get (int index) noexcept;
    /** -1 if unknown. */
    int indexOf (const char* id) noexcept;
    int defaultIndex() noexcept;   // the Concert Grand
    int defaultPadsIndex() noexcept;   // "Drums + Heavy Bass": what a new pads track plays
}

/** A built-in instrument: a MIDI-played sound source that renders into a track's input.

    It is an InputProcessor so the engine swaps it in and retires it exactly like an FX
    chain (prepare on the message thread, pointer swap, release once the audio thread can
    no longer be using it). process() overwrites channels 0 and 1 with the instrument's
    output (mono callers get the left channel). MIDI arrives through handleMidi() on the
    audio thread at the start of a block. Macros are atomics: any thread may set them. */
class Instrument : public InputProcessor
{
public:
    explicit Instrument (int presetIndex);
    ~Instrument() override = default;

    int latencySamples() const noexcept override { return 0; }
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;

    /** Audio thread. Note on/off, CC1 (mod wheel), CC64 (sustain), CC120/123 (all off),
        pitch bend (+-2 semitones). Omni: the channel is ignored. */
    virtual void handleMidi (const uint8_t* data, int size) noexcept;

    /** A hosted plugin instrument (src/plugins/PluginInstrument): it takes the raw MIDI, has
        its own name and maps the five macros onto its first parameters. */
    virtual bool isPlugin() const noexcept { return false; }
    /** What the UI calls it: the preset name, or the plugin's ("Missing: ..." when absent). */
    virtual const char* displayName() const noexcept { return preset().name; }
    virtual const char* macroName (int index) const noexcept
    {
        return index >= 0 && index < kInstrumentMacros ? preset().macroNames[(size_t) index] : "";
    }

    /** The preset this instrument plays now (a pads bank switch changes it in place). */
    int getPresetIndex() const noexcept { return activePresetIndex(); }
    const InstrumentPresetInfo& preset() const noexcept { return InstrumentPresets::get (activePresetIndex()); }
    InstrumentEngine engineKind() const noexcept { return InstrumentPresets::get (presetIndex).engine; }
    bool isPads() const noexcept { return engineKind() == InstrumentEngine::Pads; }
    /** Switch to another preset of the same engine without a swap (pads banks). Any thread.
        False if this instrument cannot (the caller creates a new one). */
    virtual bool selectVariant (int /*presetIndex*/) noexcept { return false; }
    void setMacro (int index, float value01) noexcept;
    float getMacro (int index) const noexcept;

    /** Voices that are sounding and not being faded out by a steal (audio thread / tests). */
    virtual int activeVoices() const noexcept = 0;
    /** Silences everything at once (audio thread). */
    virtual void panic() noexcept = 0;

    bool isSustainDown() const noexcept { return sustainDown; }

protected:
    virtual int activePresetIndex() const noexcept { return presetIndex; }
    virtual void noteOn (int note, float velocity01) noexcept = 0;
    virtual void noteOff (int note) noexcept = 0;
    virtual void sustainChanged (bool down) noexcept = 0;
    /** Overwrite left / right with n samples (n <= the prepare() block size). */
    virtual void renderBlock (float* left, float* right, int n) noexcept = 0;

    float macro (int index) const noexcept { return macros[(size_t) index].load (std::memory_order_relaxed); }

    const int presetIndex;
    float pitchBend = 0.0f;     // semitones
    float modWheel = 0.0f;      // 0..1
    bool sustainDown = false;

private:
    std::array<std::atomic<float>, kInstrumentMacros> macros;
};

/** The sound pad `pad` (0-based) plays in a pads preset ("Kick", "Cm"...), else "". */
const char* padSoundName (int presetIndex, int pad) noexcept;

/** What hardware pad bank `bank` (0 = A, 1 = B) holds in a pads preset ("Drums" / "Bass"),
    else "" (a preset whose banks are not different sounds). */
const char* padBankName (int presetIndex, int bank) noexcept;

/** Creates the instrument for a preset (message thread; prepare() before use). */
std::unique_ptr<Instrument> createInstrument (int presetIndex);
} // namespace lm
