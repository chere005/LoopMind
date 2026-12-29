#pragma once

#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include <atomic>
#include <memory>
#include <vector>

namespace lm
{
/** State one user plugin slot shares between its instances (a track slot has a live and a
    replay instance): the user's bypass, the guard's auto-bypass and the FBV switch. Atomics:
    the audio thread reads and the FBV press flips them, the message thread shows them. */
struct PluginSlotControl
{
    std::atomic<bool> bypassed { false };
    /** Set by the audio thread when the plugin produced NaN / inf / absurd levels: the slot
        then passes audio through (dry) until the user switches it on again. */
    std::atomic<bool> faulted { false };
    /** FBV effects-bank switch: (bank - Engine::kFirstEffectsBank) * 4 + bankSlot, -1 = none. */
    std::atomic<int> boardSwitch { -1 };
    juce::String name;   // message thread (FBV switch label)

    bool isOn() const noexcept { return ! bypassed.load (std::memory_order_relaxed) && ! faulted.load (std::memory_order_relaxed); }
};

/** One hosted plugin instance, made real-time safe for the engine.

    Message thread: prepare() (idempotent for the same rate and block size, so the same
    instance can sit in the old and the new insert set while the engine swaps them), the
    editor, state. Audio thread: process(), which never allocates or locks on LoopMind's
    side: the channel buffer and the MIDI buffer are allocated in prepare(); any block
    size up to the prepared one; mono or stereo in, the plugin's main buses mapped onto
    channels 0 / 1.

    Bypass keeps the plugin's latency (the dry signal goes through a delay of the same
    length) and crossfades over ~10 ms, so switching never clicks or shifts a loop. The
    output guard catches NaN / inf / samples above +60 dBFS: that block is replaced with the
    dry signal (silence for an instrument) and the slot is auto-bypassed. The time the
    plugin takes per block is measured against the block's real-time length (load). */
class HostedPlugin
{
public:
    /** `instance` may be null: a placeholder for a plugin that is not installed (audio
        passes through, an instrument is silent). */
    HostedPlugin (std::unique_ptr<juce::AudioPluginInstance> instance, std::shared_ptr<PluginSlotControl> control,
                  bool instrument);
    ~HostedPlugin();

    void prepare (double sampleRate, int maxBlock);
    /** Message thread, never while process() can run: starts it again from silence and from the state it
        had at the first restart, so that one instance renders the same notes the same way each time.
        `offline`: it need not keep up with real time (setNonRealtime). */
    void restart (double sampleRate, int maxBlock, bool offline);
    bool isPrepared() const noexcept { return preparedRate > 0.0; }

    /** Audio thread. Processes `channels` in place. `midi` (instrument) is consumed. */
    void process (float* const* channels, int numChannels, int numSamples, juce::MidiBuffer* midi, int place = 0) noexcept;
    void setHostTempo (double bpm) noexcept { tempo.store (bpm, std::memory_order_relaxed); }

    int latencySamples() const noexcept { return latency; }
    juce::AudioPluginInstance* instance() const noexcept { return plugin.get(); }
    PluginSlotControl& control() noexcept { return *shared; }
    const std::shared_ptr<PluginSlotControl>& sharedControl() const noexcept { return shared; }

    /** Peak load since the last call (fraction of real time; >1 = too slow). Any thread. */
    float takePeakLoad() noexcept { return peakLoad.exchange (0.0f); }
    /** Blocks that took longer than 80 % of their real-time length (any thread). */
    uint32_t overloadCount() const noexcept { return overloads.load (std::memory_order_relaxed); }

    /** The prepare() error ("needs more than 32 channels"...) or empty. */
    const juce::String& problem() const noexcept { return error; }

private:
    void start (double sampleRate, int maxBlock);
    struct PlayHead final : juce::AudioPlayHead
    {
        explicit PlayHead (const std::atomic<double>& t) : bpm (t) {}
        juce::Optional<PositionInfo> getPosition() const override;
        const std::atomic<double>& bpm;
    };

    void processPlugin (float* const* channels, int numChannels, int n, juce::MidiBuffer* midi) noexcept;
    bool outputIsSane (int numChannels, int n) const noexcept;

    std::unique_ptr<juce::AudioPluginInstance> plugin;
    std::shared_ptr<PluginSlotControl> shared;
    const bool isInstrument;

    double preparedRate = 0.0;
    int preparedBlock = 0;
    bool nonRealtime = false;
    juce::MemoryBlock firstState;   // restart: the state every render starts from
    bool hasFirstState = false;
    int latency = 0;
    int pluginChannels = 0;     // max (plugin ins, plugin outs)
    int pluginIns = 0, pluginOuts = 0;
    juce::String error;

    static constexpr int kMaxChannels = 32;   // AudioBuffer's preallocated channel table
    juce::AudioBuffer<float> work;            // pluginChannels x maxBlock
    std::array<float*, kMaxChannels> workPtrs {};
    juce::MidiBuffer emptyMidi;

    // dry path: a delay of `latency` samples (bypass and the guard keep the timing)
    std::vector<std::vector<float>> dryLine;   // 2 x (latency + maxBlock)
    int dryWrite = 0;
    std::vector<std::vector<float>> dryBlock;  // 2 x maxBlock: the delayed dry signal

    float mix = 1.0f;          // 1 = plugin, 0 = dry (audio thread)
    float mixStep = 0.01f;
    float send = 1.0f;         // the plugin's input: fades out and in with the bypass
    bool running = false;      // processed in the last block
    int preroll = 0;           // samples it runs unheard after it is switched on
    int lastPlace = -1;        // the insert point it was last processed at

    std::atomic<double> tempo { 120.0 };
    PlayHead playHead { tempo };

    double ticksToSeconds = 0.0;
    double pendingSeconds = 0.0;    // measured time not yet compared
    int pendingSamples = 0;
    std::atomic<float> peakLoad { 0.0f };
    std::atomic<uint32_t> overloads { 0 };
};
} // namespace lm
