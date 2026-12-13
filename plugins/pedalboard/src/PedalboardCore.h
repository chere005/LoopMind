#pragma once

#include "PedalboardChain.h"
#include "PedalboardLive.h"
#include "midi/MidiMapping.h"

#include <juce_audio_basics/juce_audio_basics.h>
#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <optional>

namespace lm
{
/** The Pedalboard's sound and what the FBV does to it, without the engine: the chain (a
    MixerFxStack, the same DSP the app plays), the 13 switches and the expression pedal as the
    PEDALBOARD drives them (the logic of Engine::toggleStomp / aimPedal / LivePedal).

    Threads. Message thread: prepare, install, assignments, mapping, edits of one effect
    (setSlot), collectGarbage. Audio thread: process, handleMidi, the posted commands. A chain is
    built and prepared on the message thread, published through one atomic pointer and swapped in
    at the top of the next block; the one it replaces goes back through a lock-free queue and is
    freed by collectGarbage(). Nothing on the audio thread allocates, locks or waits. Everything the
    editor shows is read from atomics or from the active chain's own atomics. */
class PedalboardCore
{
public:
    PedalboardCore();
    ~PedalboardCore();

    // ---- message thread
    /** The rate and block size the chain is prepared for (and rebuilt at). */
    void prepare (double sampleRate, int maxBlock);
    /** Builds `chain` (stack + effect ids), prepares it and hands it to the audio thread. */
    void install (const PedalboardChain& chain);
    /** The switch table (PEDALBOARD row read by the audio thread; the LOOPER row is only kept). */
    void setAssignments (const BoardStomps::Table&);
    const BoardStomps::Table& assignments() const noexcept { return table; }
    /** The FBV mapping in the app's format (MidiMapping::toVar), or void for the built-in LoopMind profile. */
    void setMapping (const juce::var&);
    juce::var mappingVar() const { return mapping.toVar(); }
    /** The chain with its live settings (switch and wah moves included), effect ids intact. */
    PedalboardChain currentChain() const;
    /** What the chain adds in samples (the Amp's oversampler), for the host. */
    int latencySamples() const noexcept { return latency.load(); }
    /** Frees chains the audio thread swapped out. Call from a timer. */
    void collectGarbage();
    /** One effect, by its id: its live settings (nullopt when the chain has none). */
    std::optional<FxSlotConfig> readEffect (int code) const;
    /** Sets one effect's settings, by id. */
    bool setEffect (int code, const FxSlotConfig&);
    /** -1 not in the chain, 0 off, 1 on. */
    int effectState (int code) const;
    /** What the switch is doing: -1 nothing assigned (or no such effect), 0 off, 1 on; a pedal
        target is on while the pedal is aimed at it. */
    int stompState (BoardSlot) const;

    /** A request the audio thread leaves for the message thread (preset switches, HOLD BANK steps,
        HOLD STOMP-REVERB: preset 1-4 of the current page). */
    struct PresetRequest { int slot = -1; int step = 0; };
    PresetRequest takePresetRequest();

    // ---- commands from the editor (any thread), run on the audio thread
    void pressSlot (BoardSlot);                        // as a footswitch tap
    void pressEffect (int effectCode);                 // an effect on no switch (the rack), by id
    void movePedal (float position, bool wahPosition);  // as the pedal in its WAH / VOL position

    // ---- audio thread
    void process (float* const* channels, int numChannels, int numSamples) noexcept;
    /** One short MIDI message (CC / note / program; the app's own mapping decides). */
    void handleMidi (const uint8_t* data, int size) noexcept;
    /** One block's MIDI, the way the processor routes it: the host's messages (the app's mapping decides
        which are board controls; one that is makes `handle` the live instance) and then what the FBV's
        direct port left in the instance's inbox. */
    void routeMidi (const juce::MidiBuffer& host, PedalboardLive& live, PedalboardLive::Handle& handle) noexcept;
    /** The control step without audio, for while the host sends no blocks (a stopped transport, or a host
        such as Audacity that runs effects only on playback): adopts a new chain, runs the editor's commands,
        handles what the FBV's direct port left in `handle`'s inbox and advances the hold clock by
        `elapsedSamples`. The caller makes sure it never runs at the same time as process(). */
    void idle (PedalboardLive::Handle& handle, int64_t elapsedSamples) noexcept;
    /** Is it from a control this board maps (so it may make the instance live)? */
    bool isMapped (const uint8_t* data, int size) const noexcept { return mapping.isMapped (data, size); }

    // ---- readouts (any thread)
    float pedalPosition() const noexcept { return pedal.load(); }
    bool pedalIsWah() const noexcept { return pedalWah.load(); }
    PedalAim pedalAim() const noexcept { return aim.load(); }
    bool wahLatched() const noexcept { return latch.load(); }
    /** Presses per switch since start (tests, the editor's flash). */
    uint32_t presses (BoardSlot slot) const noexcept { return pressCount[(size_t) slot].load(); }

private:
    struct Installed
    {
        std::unique_ptr<MixerFxStack> stack;
        PedalboardChain chain;                     // structure; the settings live in `stack`
        std::array<int, kTrackChainSize> indexOfCode {};
        int latency = 0;
    };
    struct Command { enum Kind : int { Press, Pedal, Toggle } kind = Press; int slot = 0; float value = 0.0f; bool wah = false; };

    void adoptPending() noexcept;
    void runCommands() noexcept;
    const Installed* current() const noexcept { return active.load (std::memory_order_acquire); }

    void toggleStomp (BoardSlot) noexcept;
    void toggleEffect (int code) noexcept;
    void aimPedal (PedalAim) noexcept;
    void engageWah (bool on) noexcept;
    void setPedalWah (bool wah) noexcept;
    void applyPedal (float v) noexcept;
    void toeSwitch() noexcept;
    void release (BoardSlot) noexcept;
    void fireHolds() noexcept;
    bool flip (int code) noexcept;
    bool setParameter (int code, int parameter, float value) noexcept;
    int stateOfIndex (const Installed&, int index) const noexcept;

    double sampleRate = 48000.0;
    int maxBlock = 512;
    BoardStomps::Table table = BoardStomps::defaults();
    MidiMapping mapping;
    PedalboardChain installedChain = PedalboardChain::standard();   // message thread: the last install

    // the published chain: message thread -> audio thread (pending), audio thread -> message thread (retired)
    std::atomic<Installed*> pending { nullptr };
    std::atomic<Installed*> active { nullptr };
    static constexpr int kRetired = 8;
    std::array<Installed*, kRetired> retired {};
    juce::AbstractFifo retiredFifo { kRetired };
    std::atomic<int> latency { 0 };

    // switches
    std::array<std::atomic<int>, kNumBoardSlots> stomp {};
    std::array<std::atomic<uint32_t>, kNumBoardSlots> pressCount {};
    std::array<bool, kNumBoardSlots> down {};
    std::array<int64_t, kNumBoardSlots> pressedAt {};
    std::array<bool, kNumBoardSlots> holdArmed {};     // held, its 600 ms hold not fired yet
    std::array<bool, kNumBoardSlots> tapOnRelease {};  // its effect switches on the release (if the hold did not fire)
    std::atomic<int> presetSlotRequest { -1 };
    std::atomic<int> presetStepRequest { 0 };

    // the pedal
    std::atomic<float> pedal { 1.0f };
    std::atomic<bool> pedalWah { false };   // false = VOL (the board's power-up position)
    std::atomic<PedalAim> aim { PedalAim::Wah };
    std::atomic<bool> latch { false };
    std::atomic<float> volumeTarget { 1.0f };
    float volumeNow = 1.0f;
    bool wahEngaged = false;
    int64_t pedalModeClock = -1;
    int64_t clock = 0;

    // commands
    std::mutex commandLock;                  // producers only
    juce::AbstractFifo commandFifo { 64 };
    std::array<Command, 64> commands {};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PedalboardCore)
};
} // namespace lm
