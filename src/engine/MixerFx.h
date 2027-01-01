#pragma once

#include "InputProcessor.h"

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace lm
{
/** Effect types. Projects and presets store the type's id string, never this value, but
    keep new types appended before Count so the effect changes older projects recorded stay readable. */
enum class FxType : uint8_t { Gain, HighPass, Drive, Chorus, Delay, Reverb, Wah, Amp, Cab, Compressor, Eq, Room,
                              Phaser, Tremolo, AutoFunk, Whammy, Vocoder, Count };

constexpr int kMaxFxParameters = 8;

struct FxParameterSpec
{
    const char* name = "";
    const char* unit = "";
    float minimum = 0.0f, maximum = 0.0f, initial = 0.0f, step = 0.0f;
    /** A discrete choice: value i selects choices[i] (the UI shows a menu). */
    const char* const* choices = nullptr;
    int numChoices = 0;
    /** Stored and saved, but edited by a dedicated control (e.g. the Cab's user IR id). */
    bool hidden = false;
    /** The minimum means off (the UI shows "Off" there). */
    bool offAtMinimum = false;
};

struct FxTypeInfo
{
    const char* id;
    const char* name;
    std::array<FxParameterSpec, kMaxFxParameters> parameters;
    int numParameters;
    float initialMix;
};

const FxTypeInfo& fxTypeInfo (FxType type) noexcept;
std::optional<FxType> fxTypeFromId (std::string_view id) noexcept;

struct FxSlotConfig
{
    FxType type = FxType::Gain;
    bool bypassed = false;
    float mix = 1.0f;
    std::array<float, kMaxFxParameters> values {};

    bool operator== (const FxSlotConfig&) const noexcept = default;
};

FxSlotConfig defaultFxSlot (FxType type) noexcept;

/** Parameter indices of the Amp, Cab, Compressor, EQ and Room effects. */
/** Amp Model: hidden 24-bit id (NamLibrary::idForName of the .nam file name) used when
    the voicing is kNamVoicing. Amp Gate: the input gate's amount, 0 = off .. 10 (AmpSim::setGate;
    appended, so a project or preset saved without it gets kAmpGateDefault). Cab RightCabinet / Stereo: the right channel blends from
    the main cabinet to RightCabinet by Stereo (0 = mono, the cabinet on both sides). */
namespace AmpParam { enum { Voicing, Gain, Bass, Mid, Treble, Master, Model, Gate }; }
namespace CabParam { enum { Cabinet, LowCut, HighCut, UserIr, RightCabinet, Stereo }; }
namespace CompParam { enum { Threshold, Ratio, Attack, Release, Makeup }; }
namespace EqParam { enum { Low, MidFreq, Mid, High, LowCut, HighCut }; }
namespace RoomParam { enum { Size, Width, Tone }; }
namespace DriveParam { enum { Drive, Tone, Level }; }
namespace DelayParam { enum { Time, Feedback, Damping }; }
namespace PhaserParam { enum { Rate, Depth, Feedback, Stages, Stereo }; }
namespace TremoloParam { enum { Rate, Depth, Shape, Sync, Stereo }; }
namespace AutoFunkParam { enum { Filter, Sensitivity, Attack, Release, Low, High, Resonance }; }
namespace WhammyParam { enum { Mode, Pedal, Smoothing, Mix }; }   // Mix: appended (older saves get 100 %)

namespace VocoderParam { enum { Key, Chord, Octave, Sound, Formant, Consonants, Release, Keys }; }
/** What an instrument's five knobs are on a Vocoder the keys play (MixerFxStack::getVocoderKnob). */
namespace VocoderKnob { enum { Formant, Consonants, Release, Mix, Reverb, Count }; }
const char* vocoderKnobName (int knob) noexcept;
/** The value as its effect shows it: "+2.0 st", "160 ms", "40 %". */
std::string vocoderKnobText (int knob, float value01);

/** Whammy intervals in semitones at full pedal, by Mode choice. */
float whammySemitones (int mode) noexcept;
/** Nominal latency of the Whammy's shifted path (the dry path has none; not compensated). */
double whammyNominalLatencyMs() noexcept;

/** The two Tube-Screamer-style drives of the board's second bank. Drive 1 has a little less
    gain than Drive 2; each alone sits about at unity against bypass and the two are level
    matched, so both on together is only a slight lift (FxLevelTests measures it). */
FxSlotConfig driveInstance (int which) noexcept;

/** Which instance of its type the slot at `index` is (0 = first Drive, 1 = second...). */
int fxInstanceIndex (const std::vector<FxSlotConfig>& stack, size_t index) noexcept;
/** Display name of the slot at `index`: the type name, numbered ("Drive 1", "Drive 2")
    when the stack holds more than one of that type. */
std::string fxSlotLabel (const std::vector<FxSlotConfig>& stack, size_t index);
/** Delay, Reverb and Room are ambience effects: their mix keeps the dry signal at unity up
    to 50 % and adds the wet signal (dry = min(1, 2 - 2 mix), wet = min(1, 2 mix)), so a
    tasteful mix no longer thins the guitar. Every other effect crossfades dry to wet.
    Switching an ambience effect off mutes what feeds it: its tail rings out (spillover). */
bool fxIsAmbience (FxType type) noexcept;

constexpr int kMaxFxSlots = 16;
using FxStackConfig = std::vector<FxSlotConfig>;

/** The guitar track chain (docs/FX_DESIGN.md "Track chain"): every track carries all of it,
    in this fixed order; presets, the board and the mixer only switch slots on and off and
    set their parameters. Whammy, Wah, Auto-Funk, Compressor, Drive 1, Drive 2, Amp, Cab,
    EQ 1, EQ 2, Phaser, Chorus, Tremolo, Delay, Room, Reverb. */
constexpr int kTrackChainSize = 16;
/** Slot positions in the track chain. */
namespace TrackSlot { enum { Whammy, Wah, AutoFunk, Compressor, Drive1, Drive2, Amp, Cab, Eq1, Eq2,
                             Phaser, Chorus, Tremolo, Delay, Room, Reverb }; }
static_assert (kTrackChainSize <= kMaxFxSlots);
const std::array<FxType, kTrackChainSize>& trackChainOrder() noexcept;
/** First track-chain slot after user plugin insert point `point` (InsertPoint): Drive 1 after
    the Compressor (pre-amp), EQ 1 after the Cab (post-cab), the chain end after the Reverb. */
constexpr int insertPointBoundary (int point) noexcept
{
    return point == 0 ? TrackSlot::Drive1 : point == 1 ? TrackSlot::Eq1 : kTrackChainSize;
}
/** The chain with every slot off at its default settings (Drive 1 / Drive 2 tuned). */
FxStackConfig trackChain();
/** Has exactly the track chain's slots in its order. */
bool isTrackChain (const FxStackConfig&) noexcept;
/** Every slot off (or no slots at all): the track plays dry. */
bool fxStackIsDry (const FxStackConfig&) noexcept;
/** How many slots are on. */
int fxActiveCount (const FxStackConfig&) noexcept;

/** A stack of any older layout (a preset or project from before the fixed chain) mapped onto
    the track chain: the n-th effect of a type takes the n-th chain slot of that type with its
    on/off, mix and parameters; slots it does not use stay off at their defaults. Effects with
    no free slot (a third Drive, a High-pass or Gain stage) are left out and named in `dropped`. */
struct TrackChainMapping
{
    FxStackConfig chain;
    std::vector<std::string> dropped;
};
TrackChainMapping toTrackChain (const FxStackConfig& stack);

/** The vocal chain of a track with VOX on (docs/INPUT-FX.md "Vocal FX"), in this fixed order:
    High-pass, Compressor, EQ, Whammy (pitch), Vocoder, Drive, Chorus (doubler), Delay, Reverb. */
constexpr int kVocalChainSize = 9;
namespace VocalSlot { enum { LowCut, Compressor, Eq, Pitch, Vocoder, Drive, Doubler, Delay, Reverb }; }
/** The chain as VOX starts it: low cut, compressor, a little EQ and reverb on, the rest off. */
FxStackConfig vocalChain();
bool isVocalChain (const FxStackConfig&) noexcept;
/** `stack` on the vocal chain: each slot takes the first effect of its type; one `stack` lacks is off. */
FxStackConfig toVocalChain (const FxStackConfig& stack);

struct FxState
{
    std::array<FxSlotConfig, kMaxFxSlots> slots {};
    int count = 0;

    bool operator== (const FxState&) const noexcept;
};

/** A prepared serial insert stack with immutable slot order. Rebuild the stack for
    add/remove/reorder operations, then hand it to the engine's chain swap. Live
    parameter, mix and bypass updates are atomic and ramped in process(). */
class MixerFxStack final : public InputProcessor
{
public:
    explicit MixerFxStack (const FxStackConfig& config);
    ~MixerFxStack() override;

    void prepare (double sampleRate, int maxBlock) override;
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;
    /** The track chain runs user plugins after the Compressor, after the Cab and at the end
        (insertPointBoundary); any other stack runs them all after itself. */
    void processWithInserts (float* const* channels, int numChannels, int numSamples,
                             FxInsertTap* inserts) noexcept override;
    /** The Amp's 2x IIR oversampler adds a small group delay (reported, rounded). Every
        other built-in effect, the Cab included, adds none. */
    int latencySamples() const noexcept override { return latency; }
    /** That delay only while the Amp is on: a slot that is off passes the signal undelayed. */
    int signalLatencySamples() const noexcept override;
    /** The same with the settings of `state`, which this stack is about to take. */
    int signalLatencyWith (const FxState& state) const noexcept;
    /** Audio thread: a delay or reverb is on, or off and still ringing out. */
    bool mayRing() const noexcept;

    /** Audio thread. Drop delay lines and filter history between unrelated clips. */
    void resetHistory() noexcept;
    bool updateSlot (int index, const FxSlotConfig& slot) noexcept;
    bool updateConfig (const FxStackConfig& config) noexcept;
    std::optional<FxSlotConfig> readSlot (int index) const noexcept;
    FxState snapshot() const noexcept;
    /** The live settings of every slot (bypass and wah moves included). */
    FxStackConfig currentConfig() const;
    bool toggleEffect (FxType type) noexcept override;
    void setGateKey (const float* key) noexcept override { gateKey = key; }
    void setPlayedChord (const PlayedChord&) noexcept override;
    /** Any thread: a Vocoder that a keyboard plays is on. */
    bool wantsKeys() const noexcept;
    /** Instance `instance` of `type` (0 = first): toggles its bypass. False if absent. */
    bool toggleEffect (FxType type, int instance) noexcept;
    /** -1 = the stack has no such instance, 0 = bypassed, 1 = on. */
    int effectState (FxType type, int instance = 0) const noexcept;
    bool setEffectBypassed (FxType type, bool bypassed, int instance = 0) noexcept;
    bool setEffectParameter (FxType type, int parameter, float value, int instance = 0) noexcept;
    /** Any thread: the knobs of the stack's first Vocoder as 0..1 (VocoderKnob), for a keyboard's five knobs
        and the Keys view. Reverb is the amount of the Reverb after it, off at 0. -1 / false: no Vocoder. */
    float getVocoderKnob (int knob) const noexcept;
    bool setVocoderKnob (int knob, float value01) noexcept;
    bool setWahPosition (float position) noexcept;
    void setHostTempo (double bpm) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    int latency = 0;
    const float* gateKey = nullptr;   // for the next process call only
};

/** Playback insert backed by a prepared bank with independent DSP history. */
class MixerFxPlayback final : public InputProcessor
{
public:
    MixerFxPlayback();
    ~MixerFxPlayback() override;

    void prepare (double sampleRate, int maxBlock) override;
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;
    void processWithInserts (float* const* channels, int numChannels, int numSamples,
                             FxInsertTap* inserts) noexcept override;
    int latencySamples() const noexcept override { return 0; }
    void setState (const FxState&) noexcept;
    void setHostTempo (double bpm) noexcept override;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
    FxState state;
};
} // namespace lm
