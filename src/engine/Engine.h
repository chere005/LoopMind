#pragma once

#include "ClipBuffer.h"
#include "Command.h"
#include "Fifo.h"
#include "InputProcessor.h"
#include "LatencyCompensation.h"
#include "Metronome.h"
#include "Mixer.h"
#include "Transport.h"
#include "Types.h"
#include "../midi/MidiAction.h"
#include "../midi/MidiMapping.h"
#include "../midi/FbvPerformance.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <atomic>
#include <limits>
#include <memory>
#include <vector>

namespace lm
{
struct EngineConfig
{
    double maxClipSeconds = 120.0;   // per-slot preallocated record length
    /** Ready-to-record buffers (two per recording: audio + undo). 0 = automatic: two per
        track plus two spare, so every track can start a recording at the same moment. */
    int recordPoolBuffers = 0;
    /** Refill the record pool on a background thread (the app). Tests turn this off so
        service() refills synchronously and timing stays deterministic. */
    bool asyncPoolRefill = true;
};

/** Per-track settings. Written by the UI (and by continuous MIDI on the audio thread),
    read by the audio thread. Gains are smoothed on the audio thread. */
struct TrackParams
{
    std::atomic<float> volume { 1.0f };
    std::atomic<float> pan { 0.0f };
    std::atomic<bool> mute { false };
    std::atomic<bool> solo { false };
    std::atomic<bool> monitor { true };      // software monitoring through the FX hook (default on)
    std::atomic<bool> liveFx { true };       // apply the rack to live monitoring
    std::atomic<bool> replayFx { true };     // apply an independent rack to loop playback
    std::atomic<bool> replayFxChanges { true };
    std::atomic<bool> captureFxChanges { false };
    std::atomic<int> inputChannel { 0 };     // first device input channel
    std::atomic<bool> stereoInput { false }; // pair (inputChannel, inputChannel + 1)
    std::atomic<int> outputChannel { 0 };    // first device output channel of the pair
    std::atomic<float> inputTrim { 1.0f };   // pre-insert, pre-record
    std::atomic<int> outputBus { kMixerHardware };
    std::atomic<int> sendBus { kMixerHardware }; // off when no bus is selected
    std::atomic<float> sendLevel { 0.5f };
    MixerMeter inputMeter, outputMeter;
};

/** Audio thread -> UI: one per slot, published at the end of every block. */
struct SlotStatus
{
    static constexpr size_t waveformBins = 40;
    std::array<std::atomic<float>, waveformBins> waveform {};
    std::atomic<uint32_t> waveformSequence { 0 };
    std::atomic<uint32_t> waveformVersion { UINT32_MAX };
    std::atomic<uint8_t> state { 0 };
    std::atomic<uint8_t> pending { 0 };
    std::atomic<int64_t> length { 0 };
    std::atomic<int64_t> anchor { 0 };
    std::atomic<int> channels { 1 };
    std::atomic<int> layerCount { 0 };
    std::atomic<bool> hasFxAutomation { false };
    std::atomic<bool> canUndo { false };
    std::atomic<bool> canRedo { false };
    std::atomic<bool> capturing { false };
    std::atomic<bool> waitingForBuffers { false };   // armed, but the record pool ran dry
    std::atomic<bool> undoPending { false };         // partial-layer undo/redo being prepared
    std::atomic<double> exactLength { 0.0 };         // loop period in (fractional) samples
    std::atomic<uint32_t> contentVersion { 0 };
    std::atomic<uint64_t> gen { 0 };
    std::atomic<ClipBuffer*> audio { nullptr };
    std::atomic<ClipBuffer*> undo { nullptr };

    ClipState getState() const noexcept { return (ClipState) state.load(); }
    Pending getPending() const noexcept { return (Pending) pending.load(); }
};

struct MetronomeRouteStatus
{
    std::atomic<int> channel { 0 };
    std::atomic<int> channels { 2 };
    std::atomic<float> levelDb { 0.0f };
    std::atomic<bool> enabled { false };

    MetronomeRoute get() const noexcept
    {
        return { channel.load(), channels.load(), levelDb.load(), enabled.load() };
    }
};

struct TransportStatus
{
    TransportStatus()
    {
        metronomeRoutes[0].enabled.store (true);
        const auto beats = defaultMetronomeBeats();
        for (size_t i = 0; i < beats.size(); ++i)
            metronomeBeats[i].store (beats[i]);
    }

    std::atomic<bool> running { false };
    std::atomic<int64_t> position { 0 };
    std::atomic<double> bpm { 120.0 };
    std::atomic<int> numerator { 4 };
    std::atomic<int> denominator { 4 };
    std::atomic<int64_t> origin { 0 };
    std::atomic<int64_t> masterLength { 0 };
    std::atomic<int> selectedTrack { 0 };
    std::atomic<int> selectedScene { 0 };
    std::atomic<int> numTracks { kDefaultTrackCount };
    std::atomic<int> numScenes { kDefaultSceneCount };
    std::atomic<bool> metronomeOn { false };
    std::atomic<float> metronomeLevel { 0.5f };
    std::array<MetronomeRouteStatus, kMetronomeRouteCount> metronomeRoutes;
    std::array<std::atomic<MetronomeBeat>, kMetronomeBeatCount> metronomeBeats;
    std::atomic<MetronomeSubdivision> metronomeSubdivision { MetronomeSubdivision::None };
    std::atomic<MetronomeSound> metronomeSound { MetronomeSound::Classic };
    std::atomic<MetronomeTiming> metronomeTiming { MetronomeTiming::Always };
    std::atomic<float> metronomeAccentDb { 0.0f };
    std::atomic<float> metronomeSubdivisionDb { -12.0f };
    std::atomic<int> quantize { (int) Quantize::Bar };
    std::atomic<int> mode { (int) LoopMode::Free };
    std::atomic<int> countInBars { 0 };
    std::atomic<int> freeBars { 0 };
    std::atomic<bool> countingIn { false };
    std::atomic<int64_t> latencySamples { 0 };      // device in + out + calibration
    std::atomic<int> deviceInputLatency { 0 };
    std::atomic<int> deviceOutputLatency { 0 };
    std::atomic<float> feedback { 1.0f };
    std::atomic<float> masterVolume { 1.0f };
    std::atomic<float> inputMonitorLevel { 1.0f };  // live input monitoring level (own control)
    std::atomic<bool> stopping { false };           // Stop All: capturing the last latency tails
    std::atomic<int> expressionTarget { (int) ExpressionTarget::TrackVolume };
    std::atomic<double> calibrationMs { 0.0 };
    std::atomic<bool> poolStarved { false };
    std::atomic<uint32_t> blocksProcessed { 0 };
    std::atomic<int> lastMidiEntry { -1 };          // mapping entry that fired last
    std::atomic<uint32_t> midiHits { 0 };           // increments on every mapped message
};

/** A consistent copy of one slot's published clip fields (see Engine::readClip). */
struct ClipSnapshot
{
    ClipBuffer* audio = nullptr;
    int64_t length = 0;
    double exactLength = 0.0;
    int channels = 1;
    int layerCount = 0;
    ClipState state = ClipState::Empty;
    uint64_t gen = 0;
};

/** The real-time loop engine. No GUI dependencies; fully drivable offline.

    Threading:
      - process(): audio thread only. Never allocates, locks, logs or does I/O, and its
        work is bounded by the block size (no O(clip length) passes).
      - post()/service()/clip helpers/setTrackChain(): message thread only.
      - pushMidi(): any MIDI thread.
      - status getters: any thread. ClipBuffers reachable through SlotStatus stay valid on
        the message thread until the next service() call: a retired buffer is only freed
        after the block that retired it has published the slot change. */
class Engine
{
public:
    explicit Engine (EngineConfig config = {});
    ~Engine();

    // ---- setup (message thread, audio stopped) -----------------------------------
    void prepare (double sampleRate, int maxBlockSize, int numActiveInputs, int numActiveOutputs);
    /** Map device channel indices to the packed channel arrays passed to process(). */
    void setChannelMaps (const std::vector<int>& activeInputDeviceChannels,
                         const std::vector<int>& activeOutputDeviceChannels);
    /** Tell the engine the device stopped (no process() calls in flight). */
    void audioStopped() noexcept
    {
        fbvPerformance.setTunerActive (false);
        audioRunning.store (false);
    }
    double getSampleRate() const noexcept { return sampleRateAtomic.load(); }

    // ---- message thread ----------------------------------------------------------
    bool post (const Command& c);
    bool postMetronomeRoute (int index, MetronomeRoute route);
    bool postAction (Action a);
    /** Housekeeping, ~30-60 Hz: frees retired buffers/chains, prepares partial-layer
        undo/redo, refills the record pool (or wakes its thread), compacts finished clips. */
    void service();

    void setMaxClipSeconds (double seconds);
    double getMaxClipSeconds() const { return maxClipSecondsAtomic.load(); }
    /** Longest clip a recording or an import can produce at the current rate. */
    int64_t getMaxClipSamples() const noexcept;

    /** Swap a track's input FX chain (nullptr = none). The chain is prepared here, swapped
        in with an atomic exchange, and the previous one is released on the message thread
        once the audio thread can no longer be using it. */
    void setTrackChain (int track, std::unique_ptr<InputProcessor> chain);
    /** Install a scene override. Null uses the shared rack. An empty rack is explicitly dry. */
    void setSceneTrackChain (int track, int scene, std::unique_ptr<InputProcessor> chain);
    void setBusChain (int bus, std::unique_ptr<InputProcessor> chain);
    void setOutputChain (int pair, std::unique_ptr<InputProcessor> chain);
    InputProcessor* getTrackChain (int track) const noexcept;
    InputProcessor* getSceneTrackChain (int track, int scene) const noexcept;
    InputProcessor* getBusChain (int bus) const noexcept;
    InputProcessor* getOutputChain (int pair) const noexcept;

    /** Copy `numChannels` x `length` samples into a new clip on (track, scene).
        `exactLength` is the loop period when it is not a whole number of samples (tempo
        mode); 0 = length. The engine refuses to replace a slot that is capturing. */
    bool installClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                      double exactLength = 0.0, int layerCount = 1, const FxAutomation* automation = nullptr,
                      bool legacyPrintedFx = false);
    bool copyClip (int srcTrack, int srcScene, int dstTrack, int dstScene);
    bool moveClip (int srcTrack, int srcScene, int dstTrack, int dstScene);
    /** Copies the clip to the next empty scene on the same track. Returns the scene or -1. */
    int duplicateClip (int track, int scene);
    bool doubleClipLength (int track, int scene);
    /** Read the published clip fields of a slot without tearing (retries across a publish). */
    bool readClip (int track, int scene, ClipSnapshot& out) const noexcept;

    // ---- any thread -------------------------------------------------------------
    TrackParams& trackParams (int track) noexcept           { return tracks[(size_t) track]; }
    const TrackParams& trackParams (int track) const noexcept { return tracks[(size_t) track]; }
    MixerBusParams& busParams (int bus) noexcept { return buses[(size_t) bus]; }
    const MixerBusParams& busParams (int bus) const noexcept { return buses[(size_t) bus]; }
    MixerOutputParams& outputParams (int pair) noexcept { return outputPairs[(size_t) pair]; }
    const MixerOutputParams& outputParams (int pair) const noexcept { return outputPairs[(size_t) pair]; }
    int getBusOutputBus (int bus) const noexcept;
    /** Select hardware or a downstream bus. Rejects any route that would form a cycle. */
    bool setBusOutputBus (int bus, int destination) noexcept;
    const SlotStatus& slotStatus (int track, int scene) const noexcept { return status[(size_t) track][(size_t) scene]; }
    const TransportStatus& transport() const noexcept        { return transportStatus; }
    void setMasterVolume (float v) noexcept                  { masterVolumeTarget.store (v); }
    float getMasterVolume() const noexcept                   { return masterVolumeTarget.load(); }
    /** Live input monitoring level (independent of every track's mute/solo/volume). */
    void setInputMonitorLevel (float v) noexcept             { inputMonitorTarget.store (std::clamp (v, 0.0f, 1.0f)); }
    float getInputMonitorLevel() const noexcept              { return inputMonitorTarget.load(); }
    /** Message thread: refill the record pool now (also done by service()). */
    void refillPool();
    int getPoolTarget() const noexcept;
    bool didPoolAllocationFail() const noexcept              { return poolAllocFailed.load(); }
    int countReadyPoolBuffers() const noexcept;

    // ---- MIDI ----------------------------------------------------------------------
    void pushMidi (const uint8_t* data, int size) noexcept   { midiQueue.push (data, size); }
    MidiMapping& mapping() noexcept                          { return midiMapping; }
    const MidiMapping& mapping() const noexcept              { return midiMapping; }
    const FbvPerformance& fbv() const noexcept              { return fbvPerformance; }
    PitchTap& tunerTap() noexcept                           { return pitchTap; }

    /** Learn into a mapping entry (see MidiMapping::prepareEntry). CC switches are watched
        for kToggleDetectSeconds to tell momentary (release follows) from toggle (no
        release) switches. With excludeUsedControls (the wizard), controls already bound to
        other board slots are ignored, and a control bound to a generic (non-board) entry
        is taken over: that entry loses its binding and Learned::stolen names it. */
    void beginLearn (int entry, bool excludeUsedControls = false) noexcept;
    void cancelLearn() noexcept                              { learnEntry.store (-1); }
    bool isLearning() const noexcept                         { return learnEntry.load() != -1; }
    int getLearnEntry() const noexcept                       { return learnEntry.load(); }
    struct Learned { int entry; uint64_t packed; int stolen = -1; uint64_t stolenPacked = 0; };
    bool popLearned (Learned& out) noexcept                  { return learnedFifo.pop (out); }

    static constexpr double kToggleDetectSeconds = 1.5;
    /** After a held switch was learned as a toggle, its trailing release (<= 63) is ignored
        if it arrives within this time, so it cannot fire the action. */
    static constexpr double kHeldReleaseGraceSeconds = 1.5;
    static constexpr double kMonitorFadeSeconds = 0.008;

    // ---- audio thread ------------------------------------------------------------
    /** Process one block. `timedMidi` (optional) carries sample-stamped MIDI inside this
        block; queued MIDI from pushMidi() is applied at the start of the block. MIDI that
        was queued while the audio device was stopped is discarded. */
    void process (const float* const* inputs, int numInputs,
                  float* const* outputs, int numOutputs,
                  int numSamples, const juce::MidiBuffer* timedMidi = nullptr) noexcept;

private:
    static constexpr int64_t kForever = std::numeric_limits<int64_t>::max() / 4;
    static constexpr int kChunk = 512;

    struct Smoothed
    {
        float current = 1.0f;
        float next (float target, float coeff) noexcept
        {
            const auto d = target - current;
            const auto next = current + coeff * d;
            // Float precision can stall a small step before the residual reaches the threshold.
            current = std::abs (d) < 1.0e-6f || next == current ? target : next;
            return current;
        }
    };

    struct Slot
    {
        ClipState state = ClipState::Empty;
        Pending pending = Pending::None;
        int64_t fireAt = 0;
        bool pendingAuto = false;     // EndRecord scheduled by the capacity limit
        bool stopAfterEnd = false;
        bool needsBuffers = false;    // armed while the record pool was empty
        int64_t pendingLen = 0;       // EndRecord: snapped length ...
        double pendingExact = 0.0;    // ... and exact loop period

        ClipBuffer* audio = nullptr;
        ClipBuffer* undo = nullptr;
        int channels = 1;
        int64_t length = 0;           // buffer samples in the loop; 0 while recording
        double exactLen = 0.0;        // loop period (== length unless tempo mode made it fractional)
        int64_t anchor = 0;           // transport position of loop phase 0
        double phase = 0.0;           // exact (grid) position of loop phase 0

        // capture windows in input-arrival positions
        int64_t recStart = 0, recEnd = 0, recLatency = 0;
        int64_t dubStart = 0, dubEnd = 0, dubLatency = 0;
        int64_t fxPointSpacing = 1;
        bool capturingFx = false;

        // overdub layer (copy-on-write undo)
        int64_t layerStartIdx = 0;
        int64_t layerWritten = 0;
        int layerCount = 0;
        int undoLayerCount = 0;
        Smoothed playbackGain;
        float averageLevel() const noexcept { return 1.0f / (float) std::max (1, layerCount); }
        bool canUndo = false, canRedo = false;
        uint8_t undoPending = 0;      // 1 = undo, 2 = redo being built on the message thread

        uint64_t gen = 0;
        uint32_t contentVersion = 0;

        bool fractional() const noexcept { return exactLen != (double) length || phase != (double) anchor; }
    };

    /** Position inside a (possibly fractional-period) loop, advanced sample by sample. */
    struct LoopCursor
    {
        double k = 0.0;
        int64_t start = 0, next = 0;
    };
    static void initCursor (const Slot& c, int64_t p, LoopCursor& cur) noexcept;
    static int64_t cursorIndex (const Slot& c, LoopCursor& cur, int64_t p) noexcept;

    struct Ramp
    {
        float current = 0.0f;
        float next (float target, float step) noexcept
        {
            current = current < target ? std::min (target, current + step) : std::max (target, current - step);
            return current;
        }
    };

    struct Retired { ClipBuffer* buffer = nullptr; uint32_t block = 0; };

    struct UndoRequest
    {
        int track = 0, scene = 0;
        ClipBuffer* audio = nullptr;
        ClipBuffer* undo = nullptr;
        int64_t length = 0, start = 0, written = 0;
        int channels = 1;
    };

    // command / action handling (audio thread)
    void handleCommand (const Command& c) noexcept;
    void handleMidi (const uint8_t* data, int size) noexcept;
    void fireFbvHolds() noexcept;
    int monitoredTrack() const noexcept;
    const float* trackInput (int track) const noexcept;
    void finishLearn (TriggerMode mode) noexcept;
    void applyContinuous (Continuous c, float value01) noexcept;
    void doAction (Action a) noexcept;

    void cycle (int t, int s) noexcept;
    void requestRecord (int t, int s) noexcept;
    void startRecord (int t, int s) noexcept;
    void requestEndRecord (int t, int s, bool stopAfter) noexcept;
    void endRecord (int t, int s, int64_t length, double exactLength) noexcept;
    void forceEndRecord (int t, int s) noexcept;
    void requestPlay (int t, int s) noexcept;
    void startPlay (int t, int s) noexcept;
    void startOverdub (Slot& c) noexcept;
    void endOverdub (Slot& c) noexcept;
    void stopClip (Slot& c) noexcept;
    void stopOthersOnTrack (int t, int exceptScene) noexcept;
    void stopTrack (int t) noexcept;
    void stopAll() noexcept;
    void finishStop() noexcept;
    void closeCaptureWindows() noexcept;
    void launchScene (int s) noexcept;
    void undoLayer (int t, int s, bool redo) noexcept;
    void installUndo (const Command& c) noexcept;
    void clearSlot (int t, int s) noexcept;
    void halve (Slot& c) noexcept;
    void install (const Command& c) noexcept;
    void swapBuffers (const Command& c) noexcept;
    void resetAll() noexcept;
    void tapTempo() noexcept;
    void setTempo (double requestedBpm) noexcept;
    void setMasterFromClip (const Slot& c) noexcept;
    void retire (ClipBuffer* b) noexcept;
    bool takeFromPool (ClipBuffer*& a, ClipBuffer*& b) noexcept;
    int64_t retryRecordAt() const noexcept;
    double gridPhase (int64_t p) const noexcept;

    int64_t ensureRunning (bool forRecord) noexcept;
    int64_t quantizedStart (int64_t earliest) const noexcept;
    double snapUnit() const noexcept;
    TempoGrid grid() const noexcept;
    bool anyClips() const noexcept;

    void firePending() noexcept;
    int64_t earliestPending() const noexcept;
    void render (int offset, int numSamples) noexcept;
    void prepareLoopMix (bool anySolo) noexcept;
    void renderTrack (int t, int offset, int numSamples) noexcept;
    void renderReplayFx (int track, int scene, const FxAutomation*, float* left, float* right, int numSamples) noexcept;
    void selectReplayScene (int track, int scene) noexcept;
    InputProcessor* activeTrackChain (int track, int scene) const noexcept;
    InputProcessor* liveTrackChain (int track) const noexcept;
    FxState trackFxState (int track, int scene) const noexcept;
    void captureTrackFx (Slot&, int64_t sample, const FxState&) noexcept;
    void syncBusRouting() noexcept;
    void mixToHardware (int channel, const float* left, const float* right, int offset, int numSamples) noexcept;
    void mixToBus (int bus, const float* left, const float* right, int numSamples) noexcept;
    void renderBuses (int offset, int numSamples) noexcept;
    void renderOutputEffects (int offset, int numSamples) noexcept;
    void renderOutputFaders (int offset, int numSamples) noexcept;
    void publishMixerMeters (int numSamples) noexcept;
    void computeMonitorOwners() noexcept;
    bool metronomeFollowsRecording() const noexcept;
    void publishWaveforms() noexcept;
    int waveformCursor = 0;
    void renderMetronome (int offset, int numSamples) noexcept;
    void publish() noexcept;

    // message thread helpers
    void serviceRetired();
    void serviceUndo();
    void serviceCompaction();

    const float* inPtr (int deviceChannel) const noexcept;
    float* outPtr (int deviceChannel) const noexcept;
    Slot& slot (int t, int s) noexcept { return slots[(size_t) t][(size_t) s]; }

    // ---- configuration
    EngineConfig config;
    std::atomic<double> sampleRateAtomic { 48000.0 };
    std::atomic<double> maxClipSecondsAtomic { 120.0 };
    std::atomic<bool> audioRunning { false };
    int maxBlock = 512;

    // ---- audio-thread state
    double sampleRate = 48000.0;
    float smoothCoeff = 0.001f;
    float monitorStep = 0.01f;
    bool running = false;
    bool stopping = false;     // Stop All waiting for the last latency tails
    int64_t stopAt = 0;
    int64_t pos = 0;           // transport position (advances only while running)
    int64_t clock = 0;         // free-running sample clock
    int64_t origin = 0;
    double bpm = 120.0;
    int numerator = 4, denominator = 4;
    Quantize quantize = Quantize::Bar;
    LoopMode mode = LoopMode::Free;
    int countInBars = 0;
    int freeBars = 0;          // 0 = auto
    int64_t countInEnd = 0;
    int64_t masterLength = 0;
    bool metronomeOn = false;
    std::array<MetronomeRoute, kMetronomeRouteCount> metronomeRoutes = defaultMetronomeRoutes();
    std::array<MetronomeBeat, kMetronomeBeatCount> metronomeBeats = defaultMetronomeBeats();
    MetronomeSubdivision metronomeSubdivision = MetronomeSubdivision::None;
    MetronomeSound metronomeSound = MetronomeSound::Classic;
    MetronomeTiming metronomeTiming = MetronomeTiming::Always;
    float metronomeAccentDb = 0.0f, metronomeSubdivisionDb = -12.0f;
    float metronomeAccentGain = 1.0f, metronomeSubdivisionGain = metronomeGainFromDb (-12.0f);
    std::array<float, kMetronomeRouteCount> metronomeRouteGains { 1.0f, 0.0f, 0.0f, 0.0f };
    LatencyCompensation latency;
    int64_t latencySamples = 0;
    int numTracks = kDefaultTrackCount, numScenes = kDefaultSceneCount;
    int selTrack = 0, selScene = 0;
    ExpressionTarget exprTarget = ExpressionTarget::TrackVolume;

    std::atomic<float> masterVolumeTarget { 1.0f };
    std::atomic<float> feedbackTarget { 1.0f };
    std::atomic<float> metronomeLevelTarget { 0.5f };
    std::atomic<float> inputMonitorTarget { 1.0f };
    Smoothed masterSm, feedbackSm, metroSm, inputMonitorSm;
    Smoothed metroAccentSm, metroDivisionSm;
    std::array<Smoothed, kMetronomeRouteCount> metroRouteSm;
    std::array<Smoothed, kMaxTracks> panLSm {}, panRSm {};
    std::array<Smoothed, kMaxTracks> inputTrimSm {}, sendSm {};
    std::array<Smoothed, kMixerBusCount> busGainSm {};
    std::array<Smoothed, kMixerOutputCount> outputGainSm {};
    std::array<Ramp, kMaxTracks> monLSm {}, monRSm {};   // monitor owner crossfade per bus side
    std::array<uint8_t, kMaxTracks> monitorMask {};      // bit 0 = left bus side, bit 1 = right

    int64_t lastTapClock = -1;
    std::array<int64_t, 4> tapIntervals {};
    int numTapIntervals = 0;

    // learn (audio thread side)
    std::atomic<int> learnEntry { -1 };
    std::atomic<bool> learnExclude { false };
    int learnObserving = -1;
    MidiBinding learnCandidate;
    int64_t learnDeadline = 0;
    MidiBinding suppressControl;
    int64_t suppressUntil = -1;  // clock until which a held switch's release is swallowed

    Metronome metronome;
    std::array<std::array<Slot, kMaxScenes>, kMaxTracks> slots {};
    std::array<TrackParams, kMaxTracks> tracks {};
    std::array<MixerBusParams, kMixerBusCount> buses {};
    std::array<MixerOutputParams, kMixerOutputCount> outputPairs {};
    struct TrackMix
    {
        int bus = kMixerHardware;
        int channel = 0;
        bool audible = true;
        bool playing = false;
        int replayScene = -1;
        float level = 1.0f;
        Smoothed gain;
    };
    std::array<TrackMix, kMaxTracks> trackMix {};
    std::array<int, kMixerBusCount> busOutputChannels {};
    // Four bits per bus store destination + 1. The entire graph changes atomically.
    std::atomic<uint32_t> busRoutes { 0 };
    uint32_t activeBusRoutes = UINT32_MAX;
    std::array<int, kMixerBusCount> busOrder {};

    // FX chain hook
    struct ChainSlot
    {
        std::atomic<InputProcessor*> current { nullptr };
        InputProcessor* active = nullptr;
        std::unique_ptr<InputProcessor> owned;
    };
    void setChain (ChainSlot&, std::unique_ptr<InputProcessor>);
    void ensureReplayChain (int track);
    std::array<ChainSlot, kMaxTracks> trackChains {};
    std::array<std::array<ChainSlot, kMaxScenes>, kMaxTracks> sceneTrackChains {};
    std::array<ChainSlot, kMaxTracks> replayChains {};
    std::array<ChainSlot, kMixerBusCount> busChains {};
    std::array<ChainSlot, kMixerOutputCount> outputChains {};
    struct RetiredChain { std::unique_ptr<InputProcessor> chain; uint32_t afterBlock; };
    std::vector<RetiredChain> retiredChains;

    // per-block pointers and scratch (fixed size: no allocation)
    juce::MidiBuffer emptyMidi;
    const float* const* curIn = nullptr;
    float* const* curOut = nullptr;
    int curNumIn = 0, curNumOut = 0;
    std::array<int, kMaxDeviceChannels> inMap {};
    std::array<int, kMaxDeviceChannels> outMap {};
    using StereoBuffer = std::array<std::array<float, kChunk>, 2>;
    StereoBuffer scratchIn {}, scratchLive {}, scratchBus {};
    std::array<int64_t, kChunk> scratchReplayPhase {};
    std::array<StereoBuffer, kMixerBusCount> groupBuffers {};
    std::array<bool, kMixerBusCount> groupHasSignal {};
    std::array<float, kChunk> scratchSendLeft {}, scratchSendRight {}, scratchMissingOutput {};
    std::array<float, kChunk> scratchFeedback {}, scratchMaster {}, scratchMonitor {};
    struct StereoPeaks
    {
        float left = 0.0f, right = 0.0f;
        void observe (float l, float r) noexcept
        {
            left = std::max (left, std::abs (l));
            right = std::max (right, std::abs (r));
        }
        void publish (MixerMeter&, float decay) const noexcept;
    };
    std::array<StereoPeaks, kMaxTracks> inputPeaks {}, trackPeaks {};
    std::array<StereoPeaks, kMixerBusCount> groupPeaks {};
    std::array<StereoPeaks, kMixerOutputCount> outputPeaks {};

    // ---- status
    std::array<std::array<SlotStatus, kMaxScenes>, kMaxTracks> status {};
    TransportStatus transportStatus;

    // ---- queues
    SpscFifo<Command, 1024> commands;
    SpscFifo<Retired, 1024> garbage;            // audio -> message: retired buffers, block-stamped
    SpscFifo<UndoRequest, 256> undoRequests;    // audio -> message: partial-layer undo/redo
    SpscFifo<Learned, 64> learnedFifo;
    MidiInputQueue midiQueue;
    MidiMapping midiMapping;
    FbvPerformance fbvPerformance;
    PitchTap pitchTap;

    // message-thread side of the queues
    std::vector<Retired> pendingFree;
    std::vector<UndoRequest> pendingUndo;

    // record pool: filled by the message thread or the pool thread (null entries only),
    // the audio thread takes via exchange
    static constexpr int kPoolMax = 2 * kMaxTracks + 4;
    std::array<std::atomic<ClipBuffer*>, kPoolMax> pool {};
    std::atomic<bool> poolAllocFailed { false };
    class PoolThread;
    std::unique_ptr<PoolThread> poolThread;

    // message-thread bookkeeping for compaction
    std::array<std::array<ClipBuffer*, kMaxScenes>, kMaxTracks> compactRequested {};
    uint32_t lastCompactBlock = 0;

    JUCE_DECLARE_NON_COPYABLE (Engine)
};
} // namespace lm
