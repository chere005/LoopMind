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
#include "VolumeLaw.h"
#include "../audio/ClipRateChange.h"
#include "../midi/MidiAction.h"
#include "../midi/MidiMapping.h"
#include "../midi/FbvPerformance.h"
#include "../midi/BoardStomps.h"
#include "MixerFx.h"
#include "Song.h"
#include "SongRecorder.h"
#include "FxInserts.h"
#include "../instruments/Instrument.h"
#include "../instruments/KeyboardHub.h"
#include "../midi/MidiControllerState.h"
#include "../midi/MidiGaps.h"

#include <juce_audio_basics/juce_audio_basics.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <atomic>
#include <functional>
#include <limits>
#include <memory>
#include <type_traits>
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
    /** Soft-limit the hardware outputs above -1 dBFS (the sum of unity loops can go over).
        Sample-exact tests that write counters through the outputs turn it off. */
    bool outputLimiter = true;
    /** Base trim, independent of the additional compensation for three or more loops. */
    float outputHeadroomDb = -4.5f;
    /** Restore live monitoring to unity. Loop compensation never affects live or recorded samples. */
    float liveMonitorLiftDb = 4.5f;
    /** Frozen replay: a playing loop whose track rack has effects on is rendered through a
        copy of that rack off the audio thread, then replayed from the wet render, so a
        replayed loop costs almost nothing. The live replay rack plays until the render is
        ready and while the rack's settings are moving (re-frozen after freezeIdleSeconds).
        Tracks with replay plugin inserts are never frozen (see serviceFreeze). */
    bool freezeReplay = true;
    /** Render freezes on a background thread (the app). Tests turn this off: service()
        renders them synchronously. */
    bool asyncFreeze = true;
    double freezeIdleSeconds = 0.3;
    /** Allow the amp input leveller to settle on repeated picks as well as letting
        delay and reverb tails wrap the seam. High-gain Lead needs more than 10 s. */
    double freezePreRollSeconds = 12.0;
};

/** What the transport, the Record button and the live monitor act on (docs/SONG-TRACKS.md). */
enum class AppMode : uint8_t { Loop, Song };

/** Per-track settings. Written by the UI (and by continuous MIDI on the audio thread),
    read by the audio thread. Gains are smoothed on the audio thread. */
struct TrackParams
{
    std::atomic<float> volume { 1.0f };
    std::atomic<float> pan { 0.0f };
    std::atomic<bool> mute { false };
    std::atomic<bool> solo { false };
    std::atomic<bool> monitor { true };      // software monitoring of its input (default on)
    // The four FX switches belong to an INSTRUMENT track (its own chain, docs/INPUT-FX.md). An
    // audio track records the input chain's output. Playback overrides are separate from both.
    std::atomic<bool> liveFx { true };       // apply the instrument's rack to live monitoring
    std::atomic<bool> replayFx { true };     // apply an independent rack to its loops' playback
    std::atomic<bool> replayFxChanges { true };
    std::atomic<bool> captureFxChanges { false };
    std::atomic<int> inputChannel { 0 };     // first device input channel
    std::atomic<bool> stereoInput { false }; // pair (inputChannel, inputChannel + 1)
    std::atomic<int> outputChannel { 0 };    // first device output channel of the pair
    /** Pre-record gain of an input that is not the board input, and of an instrument. The board
        input has one trim before the input chain (Engine::setBoardTrim). */
    std::atomic<float> inputTrim { 1.0f };
    std::atomic<int> outputBus { kMixerHardware };
    std::atomic<int> sendBus { kMixerHardware }; // off when no bus is selected
    std::atomic<float> sendLevel { 0.5f };
    /** The instrument slot's On switch: off, the track's instrument still takes its notes
        (no hung voices when it comes back) but renders silence. No effect on an audio track. */
    std::atomic<bool> instrumentOn { true };
    /** The instrument's performance pan (-1..1, 0 = as it is): part of what it plays, after its live
        FX and plugins, so it is heard and recorded like them. `pan` above is the mixer's: it moves the
        track's loops and is never recorded. No effect on an audio track. */
    std::atomic<float> playPan { 0.0f };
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
    std::atomic<bool> wrapPending { false };         // an overshoot close is being folded into the clip start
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

/** The click track: the metronome shown as a track (docs/DESIGN.md "Metronome"). It holds no loops
    and is not one of the kMaxTracks. While it exists the click is on or off per scene (`mutes`),
    can be soloed and panned; its level and outputs are the metronome's. */
struct ClickTrack
{
    std::atomic<bool> exists { false };
    std::array<std::atomic<bool>, kMaxScenes> mutes {};
    std::atomic<bool> solo { false };
    std::atomic<float> pan { 0.0f };
    std::atomic<bool> songMute { false };   // the Multitrack's one mute
    std::atomic<bool> songOff { false };    // switched off in the Multitrack (always muted there then): its row is folded
};

struct TransportStatus
{
    TransportStatus()
    {
        metronomeRoutes[0].enabled.store (true);
        const auto beats = defaultMetronomeBeats();
        for (size_t i = 0; i < beats.size(); ++i)
            metronomeBeats[i].store (beats[i]);
        for (auto& m : sceneMasterTrack)
            m.store (-1);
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
    std::atomic<int> numTracks { kDefaultTrackCount };   // the last used track slot + 1 (Engine::trackSlots)
    std::atomic<uint16_t> unusedTracks { 0 };            // the slots below it that hold no track
    std::atomic<int> numScenes { kDefaultSceneCount };
    std::atomic<bool> metronomeOn { false };   // the click is on (with a click track: in the active scene)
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

    // free mode: every scene has its own loop length (0 = free: the first loop sets it)
    std::array<std::atomic<int64_t>, kMaxScenes> sceneLength {};
    std::array<std::atomic<double>, kMaxScenes> sceneBpm {};
    std::atomic<int> activeScene { 0 };             // the scene the transport / click follow
    std::atomic<int> boardBank { 0 };               // FBV bank (see Engine::kEffectsBank)
    std::atomic<float> inputPedalGain { 1.0f };     // volume pedal on the board input (target)
    std::atomic<bool> wahLatched { false };         // bank 4 DELAY: wah on without the toe switch
    std::atomic<int> boardLatency { 0 };            // input chain + its plugins, samples (in a board take's record compensation)

    // a track press's mute / unmute waiting for its beat or bar (0 = none, 1 = mute, 2 = unmute)
    std::array<std::atomic<uint8_t>, kMaxTracks> mutePending {};

    // loop-region editor
    std::array<std::atomic<int>, kMaxScenes> sceneMasterTrack {}; // track whose loop set the scene's L (-1 = unknown)
    std::atomic<uint64_t> regionSession { 0 };      // session of the undoable region edit (0 = none)
    std::atomic<bool> regionUndone { false };       // that edit is currently undone (redo puts it back)
    std::atomic<uint32_t> regionRejects { 0 };      // region edits refused because the clip had changed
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

/** A trivially copyable value two threads share word by word (relaxed, never torn inside a word). */
template <class T>
class AtomicWords
{
public:
    void store (const T& value) noexcept
    {
        std::array<uint32_t, kWords> raw;
        std::memcpy (raw.data(), &value, sizeof (T));
        for (size_t i = 0; i < kWords; ++i)
            words[i].store (raw[i], std::memory_order_relaxed);
    }
    T load() const noexcept
    {
        std::array<uint32_t, kWords> raw;
        for (size_t i = 0; i < kWords; ++i)
            raw[i] = words[i].load (std::memory_order_relaxed);
        T value;
        std::memcpy (&value, raw.data(), sizeof (T));
        return value;
    }

private:
    static_assert (std::is_trivially_copyable_v<T> && sizeof (T) % sizeof (uint32_t) == 0);
    static constexpr size_t kWords = sizeof (T) / sizeof (uint32_t);
    std::array<std::atomic<uint32_t>, kWords> words {};
};

/** What a track is set to in one scene, beside its instrument, its plugins and its mute
    (docs/DESIGN.md "Model"): the instrument's macros and pads bank, its performance pan, its slot's On
    switch, the four FX switches, the keyboard that plays it and its FX chain (fx.count 0: not set). */
struct SceneValues
{
    std::array<float, kInstrumentMacros> macros {};
    int preset = -1;
    float pan = 0.0f;
    bool on = true, liveFx = true, replayFx = true, replayFxChanges = true, captureFxChanges = false;
    uint32_t midiInput = 0;
    FxState fx;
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
    // Set only on an isolated offline engine. Destinations are cleared by the exporter per block.
    struct StemCapture
    {
        bool song = false;
        std::array<std::array<float*, 2>, (kMaxTracks > kMaxSongTracks ? kMaxTracks : kMaxSongTracks)> channels {};
        void copy (size_t index, const float* l, const float* r, int offset, int frames) const noexcept
        {
            if (const auto& out = channels[index]; out[0] != nullptr)
            {
                std::copy_n (l, frames, out[0] + offset);
                std::copy_n (r, frames, out[1] + offset);
            }
        }
    };
    StemCapture* offlineStems = nullptr;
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
        // The callback is quiescent. Return its last partial chunk even if
        // the device stays disconnected and prepare() never follows.
        if (songRec.state != SongRecAudio::State::Idle)
        {
            songPlayer.stop();
            endSongRecord (SongRecordEnd::TransportStopped);
        }
    }
    double getSampleRate() const noexcept { return sampleRateAtomic.load(); }
    /** The rate of the session's clips, takes and loop lengths: the device's, except between a
        change of the device's rate and their conversion (audio::ClipRateChange). */
    double clipRate() const noexcept
    {
        const auto waiting = clipRateChange.rate();
        return waiting > 0.0 ? waiting : getSampleRate();
    }
    audio::ClipRateChange clipRateChange;   // message thread
    /** Message thread: every clip given to installClip is in its slot (and published). */
    bool installsApplied() const noexcept
    {
        return ! installed || transportStatus.blocksProcessed.load() - lastInstallBlock >= 2u;
    }

    /** Audio-thread load: the engine times every process() call against the block's real-time
        budget (numSamples / sampleRate). Any thread may read; the UI takes the peak. */
    struct AudioLoad
    {
        std::atomic<float> peak { 0.0f };          // highest load (1 = the whole budget) since the last take
        std::atomic<uint32_t> overloads { 0 };     // callbacks that took longer than their budget
    };
    /** The highest callback load since the last call (0..; above 1 the device glitched). */
    float takePeakLoad() noexcept { return load.peak.exchange (0.0f, std::memory_order_relaxed); }
    /** Callbacks that overran their budget since the device started (dropouts: crackle). */
    uint32_t overloadCount() const noexcept { return load.overloads.load (std::memory_order_relaxed); }

    /** Track `track`'s loop plays from its frozen wet render (not the live replay rack). Any thread. */
    bool isReplayFrozen (int track) const noexcept;
    /** Bytes held by frozen renders: in use, waiting to be swapped in, or being rendered. Any thread. */
    size_t frozenBytes() const noexcept { return frozenByteCount.load(); }
    /** Freeze renders finished so far. Any thread. */
    uint32_t freezeRenderCount() const noexcept { return freezeRenders.load(); }

    // ---- message thread ----------------------------------------------------------
    bool post (const Command& c);
    int freeCommandSlots() const noexcept { return commands.getFreeSpace(); }
    bool postMetronomeRoute (int index, MetronomeRoute route);
    bool postAction (Action a);
    /** Housekeeping, ~30-60 Hz: frees retired buffers/chains, prepares partial-layer
        undo/redo, refills the record pool (or wakes its thread), compacts finished clips. */
    void service();

    void setMaxClipSeconds (double seconds);
    double getMaxClipSeconds() const { return maxClipSecondsAtomic.load(); }
    /** Longest clip a recording or an import can produce at the current rate. */
    int64_t getMaxClipSamples() const noexcept;

    /** THE INPUT CHAIN (docs/INPUT-FX.md): the looper's one pedalboard, on the board input and
        before the looper. Every audio track whose input is the board input monitors and records
        its output (loops record wet); the board's presets, effect switches, TAP and pedal act
        on it and on nothing else. Swapped like every chain: prepared here, exchanged atomically,
        the previous one released once the audio thread can no longer be using it. */
    void setInputChain (std::unique_ptr<InputProcessor> chain);
    InputProcessor* getInputChain() const noexcept;
    /** The input chain's user plugins (one live set, at the chain's insert points). Their
        latency and the chain's are part of a board take's record compensation. */
    void setInputInserts (std::unique_ptr<FxInserts>);
    FxInserts* getInputInserts() const noexcept;
    /** The device input the input chain is on: a channel, or the stereo pair from it. An audio
        track records the chain when its input is exactly this; any other input is recorded and
        monitored dry. Never follows the selection. Message thread. */
    void setBoardInput (TrackInput input) noexcept
    {
        if (input.valid())
            boardInputState.store (((uint32_t) input.channel << 1) | (input.stereo ? 1u : 0u));
    }
    TrackInput boardInput() const noexcept
    {
        const auto v = boardInputState.load (std::memory_order_relaxed);
        return { (int) (v >> 1), (v & 1u) != 0 };
    }
    /** `track` is an audio track on the board input: it records the input chain's output. Any thread. */
    bool recordsBoardInput (int track) const noexcept;
    /** How many of the first `count` tracks record the board input. Message thread. */
    int countBoardTracks (int count) const noexcept;
    /** The user moves `track` to another input (the header's or the mixer's input menu): when it
        is the only track on the board input, the board moves with it. Then setTrackInput. */
    void chooseTrackInput (int track, int channel, bool stereo) noexcept;
    /** The Input FX panel's input picker. Message thread: the input chain moves to another
        socket and the audio tracks that record it come along. No MON changes (a MON the player
        has off stays off), except that a track arriving on an input another track is heard on
        gives way. */
    void moveBoardInput (TrackInput next) noexcept;
    /** Every move of the board input goes through here (moveBoardInput, chooseTrackInput, ProjectIO's
        fresh-project and new-track inputs): the instrument tracks in use (the first `count`, -1: the
        transport's) that were on it come along, so going back to an audio input lands on the board
        input. setBoardInput only sets a project's board input as loaded or reset. Message thread. */
    void retargetBoardInput (TrackInput next, int count = -1) noexcept;
    /** The board input's trim: one gain before the input chain (how hard the guitar hits the
        amp), 0..4 like a track's. The mixer shows it on every track that records the board input. */
    void setBoardTrim (float gain) noexcept                  { boardTrimTarget.store (std::clamp (gain, 0.0f, 4.0f)); }
    float getBoardTrim() const noexcept                      { return boardTrimTarget.load(); }
    /** Samples the input chain and its plugins delay the signal (a board take is written that
        much earlier). Any thread. */
    int boardLatencySamples() const noexcept                 { return transportStatus.boardLatency.load (std::memory_order_relaxed); }

    /** Swap an INSTRUMENT track's FX chain (nullptr = none): what it sounds through, heard and
        recorded. The engine adds a replay rack for loops recorded dry by an older version. An audio
        track never runs it. Same swap rules. */
    void setTrackChain (int track, std::unique_ptr<InputProcessor> chain);
    /** Message thread. A nonempty stack replaces the default loop playback sound on
        this track. Empty restores it. Neither the monitor nor recording uses this stack. */
    void setPlaybackFx (int track, const FxStackConfig&);
    void setBusChain (int bus, std::unique_ptr<InputProcessor> chain);
    void setOutputChain (int pair, std::unique_ptr<InputProcessor> chain);
    InputProcessor* getTrackChain (int track) const noexcept;
    InputProcessor* getBusChain (int bus) const noexcept;
    InputProcessor* getOutputChain (int pair) const noexcept;

    /** Instrument tracks (src/instruments): a track with an instrument records and monitors
        the instrument's stereo output instead of its audio input. Swapped like a chain
        (prepared here, released once the audio thread is done with the old one). Null makes
        it an audio track again. */
    void setTrackInstrument (int track, std::unique_ptr<Instrument> instrument);
    /** Song sources render stereo audio through the same monitor/recorder as a physical input.
        The hardware input remains configured and returns when the sound is cleared (-1). */
    void setSongInstrumentPreset (int st, int preset);
    Instrument* getSongInstrument (int st) const noexcept;
    bool songInputIsStereo (int st) const noexcept;
    Instrument* getTrackInstrument (int track) const noexcept;
    /** Which keyboard plays the track: 0 = all keyboards (it follows the selection), else a
        midiDeviceId(): that device always plays it. */
    void setTrackMidiInput (int track, uint32_t device) noexcept;
    uint32_t getTrackMidiInput (int track) const noexcept;

    /** Per-scene track state (docs/DESIGN.md "Model"). A track can be an instrument track in one
        scene and an audio track in another, with other FX, macros and plugins in each. Everything
        above (setTrackInstrument, getTrackInstrument, trackParams' FX switches...) is the ACTIVE
        scene's; setTrackInstrument, setTrackInserts and setPlaybackFx, which name no scene, set
        every scene. When another scene becomes active, each track takes that scene's state on that
        sample: an instrument that is the same object in both plays on, another fades out.
        Message thread. */
    /** The scene whose state the tracks show: the active one (scene 0 once a reset was posted). */
    int stateScene() const noexcept;
    Instrument* getSceneInstrument (int track, int scene) const noexcept;
    std::shared_ptr<InputProcessor> sceneInstrument (int track, int scene) const;
    /** The track plays `instrument` in `scene` (null: it is an audio track there). One object may
        serve several scenes of the SAME track. */
    void setSceneInstrument (int track, int scene, std::shared_ptr<InputProcessor> instrument);
    void setSceneInserts (int track, int scene, std::shared_ptr<InputProcessor> live, std::shared_ptr<InputProcessor> replay);
    FxInserts* getSceneInserts (int track, int scene) const noexcept;
    FxInserts* getSceneReplayInserts (int track, int scene) const noexcept;
    void setScenePlaybackFx (int track, int scene, const FxStackConfig&);
    SceneValues sceneValues (int track, int scene) const;
    void setSceneValues (int track, int scene, const SceneValues&);
    /** `to` takes everything `from` has on this track: the same instrument and plugins, the same values. */
    void shareSceneState (int track, int from, int to);
    /** An audio track with nothing of its own in `scene`. */
    void clearSceneState (int track, int scene);
    /** The two scenes of the track play the same instrument and plugins (the same objects). */
    bool sameSceneProcessors (int track, int a, int b) const noexcept;
    /** One kept state per track, for a take whose press changed what the track is: what `scene` had
        before the press (keep), given back when the take is dropped (restore). */
    void keepSceneState (int track, int scene);
    void restoreSceneState (int track, int scene);
    void dropKeptState (int track);
    const InputProcessor* keptInstrument (int track) const noexcept { return isCell (track, 0) ? cell (track, kKeptScene).instrument.owned.get() : nullptr; }
    /** The FX chain an instrument track plays through is in the engine (one per track; every scene's
        settings are applied to it). */
    bool hasTrackChain (int track) const noexcept { return track >= 0 && track < kMaxTracks && trackChains[(size_t) track].owned != nullptr; }
    /** The track slots in use. */
    TrackSlots trackSlots() const noexcept
    {
        return { transportStatus.numTracks.load(), transportStatus.unusedTracks.load() };
    }
    bool trackUsed (int t) const noexcept { return trackSlots().used (t); }
    /** Posts the slots and the scene count (a slot that goes loses its loops). */
    void setTrackSlots (TrackSlots slots, int scenes) noexcept;
    /** The click track. Adding it (message thread) turns the click on in every scene and never starts
        the transport; removing it leaves the click as the active scene had it. */
    ClickTrack& clickTrack() noexcept             { return click; }
    const ClickTrack& clickTrack() const noexcept { return click; }
    void addClickTrack();
    void removeClickTrack();
    void setClickMuted (bool muted) noexcept;   // the active scene's, as the click button
    /** The Multitrack's click: on for the song, or off. Never starts a transport. Turning it on with
        no click track adds one and leaves the loops' click as it is. Any thread. */
    bool songClickOn() const noexcept { return click.exists.load() && ! click.songMute.load(); }
    void setSongClickOn (bool on) noexcept;
    /** The switch of the Multitrack's click row: there is a click for the song, heard or muted. */
    bool songClickEnabled() const noexcept { return click.exists.load() && ! click.songOff.load(); }
    /** On is heard, whatever the mute was; off mutes it. The loops' click stays as it was. */
    void setSongClickEnabled (bool on) noexcept;
    /** The click of what Play controls: the song's in Multitrack, else the active scene's. */
    bool clickOnForTarget() const noexcept { return appMode() == AppMode::Song ? songClickOn() : transportStatus.metronomeOn.load(); }
    void setClickOnForTarget (bool on) noexcept;
    /** The track plays an instrument in any scene. */
    bool playsInstrumentAnywhere (int track) const noexcept;
    /** MON of a track as an audio track, and as an instrument track: it is the player's per kind,
        so a scene where the track changes kind brings back the MON it had as that kind. */
    bool monitorOfKind (int track, bool instrument) const noexcept;
    void setMonitorOfKind (int track, bool instrument, bool on) noexcept;
    /** What a project saves for monitorOfKind: a project opens in its first scene. */
    bool savedMonitor (int track, bool instrument) const noexcept;
    /** The LOOPER tracks' MON switches, for a change of kind the player did not choose (a scene
        launch, a press that records, its undo). `from`: the track each one had the MON of its input
        from. `loan`: the track it only holds the MON for, while that one is an instrument. */
    static constexpr int kNoTrack = -1, kNobodyHeld = -2;
    struct MonitorState
    {
        uint32_t used = 0, audio = 0, on = 0;   // one bit per track
        std::array<int8_t, kMaxTracks> from {}, loan {};
        uint32_t swaps = 0;   // monitorSwaps when it was read
    };
    MonitorState monitorState (int scene, TrackSlots) const noexcept;
    /** Brings `now` to the rule after tracks changed kind since `was`: a track that comes back as an
        audio track takes its input's MON back, and the MON of one that became an instrument goes to
        an audio track on that input. Atomics only: any thread. */
    void settleMonitors (const MonitorState& was, MonitorState& now, int selected) const noexcept;
    /** Stores what `now` changed since `was` was read, nothing else: a switch another thread
        moved in the meantime stays where it is. */
    void applyMonitors (const MonitorState& was, const MonitorState& now) noexcept;
    /** The same from the message thread: not when a scene launch has moved the switches since. */
    void postMonitors (const MonitorState& was, const MonitorState& now) noexcept;
    bool sameTrackInput (int a, int b) const noexcept;
    /** `to` holds the MON of the input `from` left by becoming an instrument, until it is back. */
    void lendMonitor (int from, int to) noexcept;

    /** User plugins (src/plugins) of an INSTRUMENT track: two insert sets with the same plugins
        (two instances each): `live` runs at its insert points in what the instrument plays (heard
        and recorded), `replay` in the playback of loops an older version recorded dry. The live
        set's latency is part of the track's record compensation (the take is written that much
        earlier), so a take through a latent plugin stays sample-aligned. Same prepare / swap /
        release rules as setTrackChain. An audio track never runs them (the input chain has its
        own: setInputInserts). */
    void setTrackInserts (int track, std::unique_ptr<FxInserts> live, std::unique_ptr<FxInserts> replay);
    void setBusInserts (int bus, std::unique_ptr<FxInserts>);
    void setOutputInserts (int pair, std::unique_ptr<FxInserts>);
    FxInserts* getTrackInserts (int track) const noexcept;
    FxInserts* getReplayInserts (int track) const noexcept;
    FxInserts* getBusInserts (int bus) const noexcept;
    FxInserts* getOutputInserts (int pair) const noexcept;
    /** UiRequest::effect of an FBV effects-bank press that switched a plugin slot
        (UiRequest::instance = the slot). */
    static constexpr int kPluginEffect = -2;
    /** UiRequest::effect of a pedal target switch (UiRequest::instance = the PedalAim now
        aimed, bypassed = the Whammy is off; done = false: no live stack, the message thread
        switches the chain's Whammy on). */
    static constexpr int kPedalAimEffect = -3;
    /** UiRequest::effect of a pad hit with no pads track (the message thread creates one:
        done = true) or with every track in use (done = false: it only says so). */
    static constexpr int kPadsTrackEffect = -4;
    /** UiRequest::effect of a board switch assigned a preset (BoardStomps preset code): the
        message thread recalls preset `instance` (0..3) of the preset page on the input chain. */
    static constexpr int kPresetSwitchEffect = -5;
    /** UiRequest::effect of a press that started a take and changed what its track is in the scene
        (UiRequest::instance = a TrackKindChange). */
    static constexpr int kTrackKindEffect = -6;
    enum TrackKindChange
    {
        kBecameAudio = 0,   // a pedalboard press: the audio thread has already taken the instrument out there
        kWantsKeys = 1,     // a keyboard press: the take waits (silent) for an instrument (keysTrack as below)
        kKindUndone = 2     // that take was dropped (hold, cancel): the scene gets back what it had
    };

    /** Copy `numChannels` x `length` samples into a new clip on (track, scene).
        `exactLength` is the loop period when it is not a whole number of samples (tempo
        mode); 0 = length. The engine refuses to replace a slot that is capturing. `posted`, when
        given, gets the new clip's audio (for clearMovedClip). Whatever `printedFx` says, the clip is
        final audio: a loop plays as recorded on every track. */
    bool installClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                      double exactLength = 0.0, int layerCount = 1, const FxAutomation* automation = nullptr,
                      bool printedFx = false, uint32_t stackTag = 0, const ClipBuffer** posted = nullptr,
                      uint32_t midiTag = 0);
    /** Allocate clips before a project restore can stop playback or replace the session.
        Only posting transfers ownership of the buffers to the audio thread. */
    class PreparedClip
    {
    public:
        explicit operator bool() const noexcept { return audio != nullptr; }
    private:
        friend class Engine;
        std::unique_ptr<ClipBuffer> audio, undo;
        Command command;
    };
    PreparedClip prepareClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                              double exactLength, int layerCount, const FxAutomation* automation);
    bool postClip (PreparedClip, bool printedFx, uint32_t stackTag, const ClipBuffer** posted = nullptr, uint32_t midiTag = 0);
    /** Replace the audio of the playing or stopped clip on (track, scene) with `length` samples of the
        same length, in place: it keeps its state and phase and crossfades into the new audio over
        10 ms (the loop-region fade). False when the slot holds no such clip or the queue is full; the
        audio thread also refuses it (dropping the new audio) when the clip changed meanwhile. */
    bool fadeSwapClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                       uint32_t stackTag, uint32_t midiTag = 0);
    /** The gain of the left (side -1) or right (side 1) channel at a performance pan: 1 on both at the
        centre and up to it, the far side falling to nothing. */
    static float playPanGain (float pan, float side) noexcept
    {
        return std::clamp (1.0f + side * snapPlayPan (pan), 0.0f, 1.0f);
    }
    /** The performance pan of a cell (the active scene's is what sounds). */
    float playPan (int track, int scene) const noexcept
    {
        return scene == stateScene() && ! soundWaitsFor (track) ? tracks[(size_t) track].playPan.load() : cell (track, scene).pan.load();
    }
    /** Message thread: turn the active scene's. */
    void setPlayPan (int track, float pan) noexcept
    {
        cell (track, stateScene()).pan.store (snapPlayPan (pan));
        if (! soundWaitsFor (track))
            tracks[(size_t) track].playPan.store (snapPlayPan (pan));
    }
    /** A 7-bit knob has no exact centre: the nearest steps are it. */
    static float snapPlayPan (float pan) noexcept { return std::abs (pan) < 0.012f ? 0.0f : std::clamp (pan, -1.0f, 1.0f); }
    bool copyClip (int srcTrack, int srcScene, int dstTrack, int dstScene, const ClipBuffer** posted = nullptr);
    /** A copy, then clearMovedClip: the source goes only once the copy is in, and only as it was copied. */
    bool moveClip (int srcTrack, int srcScene, int dstTrack, int dstScene);
    /** The second half of a move whose copy (audio `copy`) was posted to (dstTrack, dstScene): the
        source (track, scene) is cleared only if, when the audio thread gets to it, the copy is
        installed there and the source still holds `audio` at `contentVersion` (both read before the
        copy was made), playing or stopped and not being written. Otherwise both stay: a move never
        loses a loop (a copy refused by a take, an overdub started meanwhile). */
    bool clearMovedClip (int track, int scene, ClipBuffer* audio, uint32_t contentVersion, int dstTrack, int dstScene,
                         const ClipBuffer* copy);
    /** Copies the clip to the next empty scene on the same track. Returns the scene or -1. */
    bool doubleClipLength (int track, int scene);
    /** Read the published clip fields of a slot without tearing (retries across a publish). */
    bool readClip (int track, int scene, ClipSnapshot& out) const noexcept;
    /** A loop plays through its track's replay rack: the track plays an instrument in `scene`, its Replay
        FX is on there and the clip is not printed (docs/INPUT-FX.md). Message thread. */
    bool replaysTrackFx (int track, int scene, const ClipBuffer& clip) const noexcept
    {
        return getSceneInstrument (track, scene) != nullptr && ! clip.printedFx && sceneFlag (track, scene, &TrackParams::replayFx, &SceneCell::replayFx);
    }
    /** Message thread: loop (track, scene) as its replay rack plays it through `stack` (its
        layer gain, and its recorded effect changes when the track replays them), as a stereo
        wet print in `outLeft` / `outRight`. False (nothing written) for an empty slot or when
        the track's replay rack holds plugin inserts: those cannot run off the audio thread. */
    bool renderReplayPrint (int track, int scene, const FxStackConfig& stack,
                            std::vector<float>& outLeft, std::vector<float>& outRight);
    /** renderReplayPrint in two halves, so the slow half can run off the message thread: begin
        (message thread) copies the loop, its stack and its recorded moves, finish (any thread,
        static) renders. Null when begin has nothing to print (same cases as renderReplayPrint). */
    struct ReplayPrint;
    std::shared_ptr<ReplayPrint> beginReplayPrint (int track, int scene, const FxStackConfig& stack);
    static bool finishReplayPrint (const ReplayPrint&, std::vector<float>& outLeft, std::vector<float>& outRight);
    /** Any thread, no engine: `length` samples of a loop (`right` null: mono) through the replay
        DSP with `stack`, as the replay rack of 4.x played it once settled (the frozen-replay
        render: `preRollSeconds` of loop passes, then the pass that is kept). `gain` is the
        loop's layer gain (1 / layers), `points` its recorded effect changes (empty: none),
        `inserts` its plugins, prepared at `rate` and used by nothing else (null: none). The
        project migration prints the loops of a version 1 project with it. */
    struct PrintSource
    {
        const float* left = nullptr;
        const float* right = nullptr;
        int64_t length = 0;
        float gain = 1.0f;
        double bpm = 120.0, rate = 48000.0;
        FxStackConfig stack;
        std::vector<FxAutomationPoint> points;
        FxInserts* inserts = nullptr;
        double preRollSeconds = EngineConfig {}.freezePreRollSeconds;
    };
    static bool renderPrint (const PrintSource&, std::vector<float>& outLeft, std::vector<float>& outRight);

    // ---- SONG tracks (docs/SONG-TRACKS.md): their own strips, independent of the LOOPER tracks.
    //      Items of SONG track `st` (SongItem::track) play through that strip only: its chain,
    //      volume / pan / mute / solo (solo among song tracks only) and output pair / bus / send.
    /** How many song strips run (0..kMaxSongTracks). Message thread. */
    void setNumSongTracks (int n) noexcept                    { numSongTracksValue.store (std::clamp (n, 0, kMaxSongTracks)); }
    int getNumSongTracks() const noexcept                     { return numSongTracksValue.load(); }
    /** A song strip's settings (volume, pan, mute, solo, monitor, input, output / bus / send). Any thread.
        liveFx / replayFx and the scene flags are not used by song strips. */
    TrackParams& songTrackParams (int st) noexcept            { return songTracks[(size_t) st]; }
    const TrackParams& songTrackParams (int st) const noexcept { return songTracks[(size_t) st]; }
    /** The strip's chain: swapped like setTrackChain (prepared here, released once the audio
        thread is done). A MixerFxStack (the app's track chain, same FxStackConfig as a LOOPER
        track) is the MONITOR instance; the engine adds a PLAYBACK instance (MixerFxPlayback, its
        own DSP history) that follows the monitor's settings, so playback and monitor always
        sound the same. Any other InputProcessor is the monitor only: give playback its own with
        setSongTrackPlaybackChain. Null removes both mirrored instances. */
    void setSongTrackChain (int st, std::unique_ptr<InputProcessor> monitorChain);
    /** Replace the strip's playback instance (tests; the default mirrors the monitor chain). */
    void setSongTrackPlaybackChain (int st, std::unique_ptr<InputProcessor> playbackChain);
    /** The monitor chain (edit its slots like a LOOPER track's chain with updateSlot). Any thread. */
    InputProcessor* getSongTrackChain (int st) const noexcept;
    InputProcessor* getSongTrackPlaybackChain (int st) const noexcept;
    /** Loop: the LOOPER tracks monitor their inputs. Song: selected and armed strips
        with MON on monitor their inputs. The LOOPER live monitor is off. Any thread. */
    void setAppMode (AppMode m) noexcept                      { appModeValue.store ((uint8_t) m); }
    AppMode appMode() const noexcept                          { return (AppMode) appModeValue.load(); }
    void setSelectedSongTrack (int st) noexcept               { selectedSongTrackValue.store (std::clamp (st, 0, kMaxSongTracks - 1)); }
    int selectedSongTrack() const noexcept                    { return selectedSongTrackValue.load(); }
    /** The selected SONG track has another number now (the lanes were reordered, one above it was
        removed): the same selection, so MON stays where it is. Message thread. */
    void moveSelectedSongTrack (int st) noexcept;
    /** Armed strips for monitoring. The mask passed at punch-in is frozen separately. */
    void setSongArmMask (uint32_t mask) noexcept              { songArmMaskValue.store (mask); }
    uint32_t songArmMask() const noexcept                     { return songArmMaskValue.load(); }
    /** The SONG tracks Record takes: those recording, else the armed ones, else the selected one.
        A pedal punch can override the armed set. */
    uint32_t songPerformanceMask() const noexcept
    {
        if (songRecRequested.load())
            return songRecMask.load();
        const auto arms = songArmMask();
        return arms != 0 ? arms : songTrackBit (selectedSongTrack());
    }
    /** The SONG tracks the keys play, given which are instruments: those Record takes, else (they
        are all audio) the selected one. 0: the keys follow the routing in Loops. Any thread. */
    uint32_t songKeysMask (uint32_t instruments) const noexcept
    {
        const auto targets = songPerformanceMask() & instruments;
        return targets != 0 ? targets : songTrackBit (selectedSongTrack()) & instruments;
    }
    /** The same for the message thread, from the instruments installed now. */
    uint32_t songKeysMask() const noexcept;

    /** Punch in on song track `st` at the song position (the song transport starts if stopped).
        False (nothing happens) when a take is already running or requested, or `st` is not a
        running strip. The take's start is the song position at the first block after the
        command; input arriving at position P is placed at P minus the input + output latency
        and the calibration, exactly like LOOPER recording. Message thread. */
    bool startSongRecord (int st);
    /** One punch for all set bits (bit 0 = track 0). Reject empty masks or any missing
        strip without starting a partial group. Message thread.
        With the Multitrack loop region on, the take keeps recording across every wrap and is
        delivered as one take per pass (SongRecording::passes), latency-compensated: input that
        arrives after the wrap still belongs to the pass it was played in. Refused while the
        region is shorter than songLoopRecordMinimum(). The region must not change while the
        take runs (the UI blocks it); if it does anyway, the take ends there (Located). */
    bool startSongRecordMask (uint32_t mask);
    /** The shortest loop region that can be recorded pass by pass (a quarter second). */
    int64_t songLoopRecordMinimum() const noexcept { return std::max<int64_t> (1, (int64_t) std::ceil (getSampleRate() * 0.25)); }
    /** The loop region is on and too short to record over. Message thread. */
    bool songLoopTooShortToRecord() const noexcept
    {
        const auto lp = songPlayer.loop();
        return lp.enabled && lp.length() < songLoopRecordMinimum();
    }
    /** Punch out at the song position (the take keeps capturing for the latency, then ends).
        Message thread. */
    void stopSongRecord();
    /** Housekeeping for the recorder (also called by service()): tops up the free chunks,
        collects filled ones into the growing take, and delivers finished takes. Message thread. */
    void serviceSongRecorder();
    /** A finished take, oldest first (false: none). Message thread. A take that ended on its own
        (transport stop, locate, starvation) arrives here too; `end` says how. */
    bool pollSongRecording (SongRecording& out);
    /** The MIDI of instrument takes (docs/DESIGN.md "MIDI editing"), audio thread -> message thread.
        A LOOPER take on an instrument track gets a tag (ClipBuffer::midiTag, kMidiTagEngine set) and a
        TakeBegin; every message its instrument plays while the take or an overdub records follows as
        a LoopMessage at `at` = its loop index before folding (transport position less the record
        latency less the anchor: where its sound lands in the clip), on `layer` (1 = the take). A note
        held when the window closes still sends its note-off. An overdub that starts a new layer sends
        LayerBegin first. A Multitrack take on a song track with an instrument sends SongMessage, `at`
        = the take sample its sound lands on, `serial` = SongRecording::serial. Message thread:
        MidiTakes::drain. A full queue drops events and counts them (midiCaptureDrops). Gap: the take or
        layer `layer` holds more than its notes say (`gaps`, MidiGap). */
    struct MidiCaptureEvent
    {
        enum class Kind : uint8_t { TakeBegin, LoopMessage, LayerBegin, SongMessage, Gap };
        Kind kind = Kind::LoopMessage;
        uint8_t size = 0;
        std::array<uint8_t, 3> data {};
        int16_t track = 0, scene = 0;
        int32_t layer = 1;
        uint32_t tag = 0;       // loops
        uint32_t serial = 0;    // songs
        int64_t at = 0;
        uint8_t gaps = 0;       // Gap: MidiGap bits
        int64_t end = -1;       // loops: a message owed after its take or overdub stopped recording
                                // (a late pedal-up): where that recording ended, on the same axis
    };
    static constexpr uint32_t kMidiTagEngine = 0x80000000u;
    bool popMidiCapture (MidiCaptureEvent& out) noexcept { return midiCapture.pop (out); }
    uint32_t midiCaptureDrops() const noexcept { return midiCaptureDropped.load (std::memory_order_relaxed); }

    /** A board A-D press while the app is in Song mode (TRACKS): the audio thread hands it to the
        message thread, which punches the song track in / out (Press) or takes its last take back
        (HoldUndo). `songTrack` is the paged track (A = 4 * page + 1). */
    struct SongPadEvent
    {
        enum class Kind : uint8_t { Press, HoldUndo };
        Kind kind = Kind::Press;
        int songTrack = 0;
    };
    bool pollSongPad (SongPadEvent& out) noexcept { return songPadEvents.pop (out); }
    /** How many tracks the board's A-D pages over: the SONG tracks in Song mode, else the LOOPER tracks. */
    int boardTracks() const noexcept
    {
        return appMode() == AppMode::Song ? numSongTracksValue.load() : transportStatus.numTracks.load();
    }
    /** Shared position of the punch (lowest track) or progress of a specific strip. Any thread. */
    SongRecordStatus songRecordStatus() const noexcept;
    SongRecordStatus songRecordStatus (int st) const noexcept;
    /** The LOOPER loops heard so far in the running take (open spans end at -1). Valid after
        serviceSongRecorder(). Message thread. */
    const std::vector<SongLoopSpan>& songRecordLoops() const noexcept { return songRecMsg.loops; }
    /** Peaks of the lowest recorded strip or of the specified strip, after serviceSongRecorder(). */
    const std::vector<float>& songRecordPeaks() const noexcept { return songRecordPeaks (songRecordStatus().songTrack); }
    const std::vector<float>& songRecordPeaks (int st) const noexcept;
    int songRecordPeakBinSamples() const noexcept             { return songRecMsg.binSamples; }
    int songRecordChunkSamples() const noexcept;

    // ---- any thread -------------------------------------------------------------
    TrackParams& trackParams (int track) noexcept           { return tracks[(size_t) track]; }
    const TrackParams& trackParams (int track) const noexcept { return tracks[(size_t) track]; }
    MixerBusParams& busParams (int bus) noexcept { return buses[(size_t) bus]; }
    const MixerBusParams& busParams (int bus) const noexcept { return buses[(size_t) bus]; }
    MixerOutputParams& outputParams (int pair) noexcept { return outputPairs[(size_t) pair]; }
    const MixerOutputParams& outputParams (int pair) const noexcept { return outputPairs[(size_t) pair]; }
    MixerStreamParams& streamParams() noexcept { return stream; }
    const MixerStreamParams& streamParams() const noexcept { return stream; }
    int getBusOutputBus (int bus) const noexcept;
    /** Select hardware or a downstream bus. Rejects any route that would form a cycle. */
    bool setBusOutputBus (int bus, int destination) noexcept;
    const SlotStatus& slotStatus (int track, int scene) const noexcept { return status[(size_t) track][(size_t) scene]; }
    const TransportStatus& transport() const noexcept        { return transportStatus; }
    /** The multitrack song's player (SONG view): its own transport beside the loop grid. */
    SongPlayer& song() noexcept                               { return songPlayer; }
    const SongPlayer& song() const noexcept                   { return songPlayer; }
    /** The master level as a linear gain, 1 = 0 dB, up to +12 dB like a track's (VolumeLaw.h). */
    void setMasterVolume (float v) noexcept                  { masterVolumeTarget.store (VolumeLaw::clampTrackGain (v)); }
    float getMasterVolume() const noexcept                   { return masterVolumeTarget.load(); }
    /** MON, one rule in one place: a track's MON switch on turns it off on every other track that
        records the SAME input (the same first channel and the same mono / stereo pair). A track
        with an instrument has no audio input: it never conflicts, so keys monitor alongside the
        guitar. Every route that flips a track's MON (the header, the mixer, the board's new live
        track, a saved project) goes through here or through enforceMonitorRule. Message thread. */
    void setTrackMonitor (int track, bool on) noexcept;
    /** The same rule among the SONG strips (their MON switches). */
    void setSongTrackMonitor (int songTrack, bool on) noexcept;
    /** The user picks a track's record input (the header's or the mixer's input menu). A track that moves
        to an input no other track monitors starts monitoring it (as every track did before the rule);
        one that moves onto an input another track already monitors does not take it over. */
    void setTrackInput (int track, int channel, bool stereo) noexcept;
    /** The audio track that takes the MON over when `track`, an audio track holding it, stops
        recording its input (-Track, or it becomes an instrument track): `preferred` when it is an
        audio track among the first `count` on the same input, else the one it had the MON from, else
        the lowest such; -1: none. As the tracks are in `scene` (-1: the active one). Ask
        before `track` changes (its input and instrument decide which tracks share it). */
    int monitorSuccessor (int track, int count, int preferred = -1, int scene = -1) const noexcept;
    void setSongTrackInput (int songTrack, int channel, bool stereo) noexcept;
    /** Whether two different SONG tracks take the same hardware input (mono 2 and stereo 1-2 do);
        never an instrument. MON and the record arms (SongModel) both go by it. */
    bool songSharesMonitorInput (int a, int b) const noexcept;
    /** Bring the MON switches to the rule: one monitoring track per input, the selected track
        keeping it, else the lowest. `minTracks`: count at least that many tracks as in use (a
        project load whose grid the engine has not applied yet); `selected`: a selection other than
        the engine's (-1: the engine's). service() calls this, and moves MON to a newly selected
        track when another track on its input holds it. Message thread. */
    void enforceMonitorRule (int minTracks = 0, int selected = -1) noexcept;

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
    /** MIDI from a keyboard controller (any device that is not the foot controller): pads,
        faders / knobs and notes for the instrument tracks (see KeyboardHub). */
    void pushKeyboardMidi (uint32_t device, const uint8_t* data, int size, int port = 1) noexcept { keyboard.push (device, data, size, port); }
    /** The same for a message from a MIDI device: placed at its own time stamp
        (MidiMessage::getTimeStamp(), seconds), so a burst delivered in one callback keeps its spacing. */
    void pushKeyboardMidi (uint32_t device, const uint8_t* data, int size, int port, double stampSeconds) noexcept
    {
        keyboard.pushStamped (device, data, size, port, stampSeconds);
    }
    KeyboardHub& keyboardHub() noexcept                      { return keyboard; }
    const KeyboardHub& keyboardHub() const noexcept          { return keyboard; }
    /** What a keyboard control's target is set to now, 0..1 (message thread, for the Keys view):
        the focused instrument's macro, or the volume / pan / monitor value the hub drives.
        -1 when the target has no value (an action, pad bank, none) or does not exist. */
    float getKeyTargetValue (KeyTarget, int param) const noexcept;
    MidiMapping& mapping() noexcept                          { return midiMapping; }
    const MidiMapping& mapping() const noexcept              { return midiMapping; }
    const FbvPerformance& fbv() const noexcept              { return fbvPerformance; }
    /** Message thread: LOOPER or PEDALBOARD at once (the screen switch, Tab, a restart). The
        board itself switches with a FUNCTION 2 tap (Action::ToggleBoardMode). */
    void setBoardMode (BoardMode boardMode) noexcept      { fbvPerformance.setMode (boardMode); }
    /** The stomp code (BoardStomps.h) a switch toggles in a mode (Action::StompSwitch). Any thread. */
    int stompAssignment (BoardMode boardMode, BoardSlot slot) const noexcept
    {
        return slot == BoardSlot::None || (int) slot >= kNumBoardSlots ? BoardStomps::kNone
                                                                    : stomps[(size_t) boardMode][(size_t) slot].load (std::memory_order_relaxed);
    }
    /** Message thread (the pedalboard view, settings). */
    void setStompAssignment (BoardMode boardMode, BoardSlot slot, int code) noexcept
    {
        if (slot != BoardSlot::None && (int) slot < kNumBoardSlots)
            stomps[(size_t) boardMode][(size_t) slot].store (code >= 0 && code < BoardStomps::kCount ? code : BoardStomps::kNone);
    }
    BoardStomps::Table stompAssignments() const noexcept
    {
        BoardStomps::Table table {};
        for (size_t m = 0; m < 2; ++m)
            for (size_t s = 0; s < (size_t) kNumBoardSlots; ++s)
                table[m][s] = stomps[m][s].load();
        return table;
    }
    void setStompAssignments (const BoardStomps::Table& table) noexcept
    {
        for (int m = 0; m < 2; ++m)
            for (int s = 0; s < kNumBoardSlots; ++s)
                setStompAssignment ((BoardMode) m, (BoardSlot) s, table[(size_t) m][(size_t) s]);
    }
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
    /** Is a control of the FCB1010 (a switch or pedal target, Fcb1010Profile::isFcbTarget) being
        learned, and is this a message it can learn (Program Change, CC)? The MIDI router sends
        it from any port, as the FCB is on the audio interface. Thread safe. */
    bool isLearningFootController (const uint8_t* data, int size) const noexcept
    {
        const auto entry = learnEntry.load();
        if (entry < 0 || entry >= MidiMapping::kMaxEntries)
            return false;
        const auto e = midiMapping.getEntry (entry);
        if (e.boardSlot != BoardSlot::None || ! Fcb1010Profile::isFcbTarget (e.target))
            return false;
        MidiBinding control;
        int value = 0;
        return MidiBinding::identify (data, size, control, value)
            && (control.type == MidiBinding::Type::Program || control.type == MidiBinding::Type::CC);
    }
    struct Learned { int entry; uint64_t packed; int stolen = -1; uint64_t stolenPacked = 0; };
    bool popLearned (Learned& out) noexcept                  { return learnedFifo.pop (out); }

    /** Actions the message thread carries out because they rebuild FX stacks or tracks:
        RecallPreset1-4, Prev/NextPresetBank and the preset steps (the input chain; `track` is
        only the selected track, for the record), AddTrack (track = the new track; instance 1
        when an empty track switch added it and it records) and DuplicateTrack (track = the
        selected track). */
    struct UiRequest
    {
        Action action = Action::Count;
        int track = 0;
        int scene = 0;
        int bank = 0;        // the board bank the press happened in
        int effect = -1;     // FxType switched in the input chain, or -1
        int instance = 0;    // which instance of `effect` (Drive 1 = 0, Drive 2 = 1)
        bool done = false;   // the engine already toggled it (status message only)
        bool bypassed = false; // insert it bypassed (TAP: set the delay time only)
        float value = -1.0f;   // first parameter for the insert (wah position, delay ms); < 0 = default
        /** AddTrack from a keyboard (its track buttons, the computer keyboard's 1-8, NextTrackOrNew):
            the track whose instrument the keys play. The new track becomes an instrument track
            with that instrument (ProjectIO::takeKeysInstrument). -1: a plain new track. */
        int keysTrack = -1;
        /** A keyboard press that records: the track becomes an instrument track even when no track
            plays the keys (keysTrack -1): InstrumentTracks::giveKeysInstrument finds one. */
        bool keys = false;
    };
    bool popUiRequest (UiRequest& out) noexcept              { return uiRequests.pop (out); }

    /** A momentary board switch held this long fires its hold action. */
    static constexpr double kHoldSeconds = 0.6;
    static constexpr double kToggleDetectSeconds = 1.5;
    /** After a held switch was learned as a toggle, its trailing release (<= 63) is ignored
        if it arrives within this time, so it cannot fire the action. */
    static constexpr double kHeldReleaseGraceSeconds = 1.5;
    static constexpr double kMonitorFadeSeconds = 0.008;

    /** Phase-locked recording in a scene with a loop length L: the take is k * L long, k = the
        recorded span (start press to close press) in loops, rounded half up (at least 1). A close
        past the k * L end ends the clip there; the overshoot wraps to the clip start: it fills
        the silent start of a late take and fades out under the take's fade-in where it reaches
        it (kWrapSeamFadeSeconds, the complement of that fade-in: one level through the seam), or
        over kTailFadeSeconds where it ends inside the silence. */
    static constexpr double kTailFadeSeconds = 0.003;
    static constexpr double kWrapSeamFadeSeconds = 0.005;

    /** A loop never starts, ends or changes on a jump. A loop that starts, stops or changes under
        the playhead (play, stop, a scene switch, undo, clear, a removed track) crossfades over
        kLoopDeclickSeconds, and so does the instrument slot's On switch; a take and an overdub fade
        in over it; a replaced or removed instrument fades out over kInstrumentFadeSeconds. */
    static constexpr double kLoopDeclickSeconds = 0.005;
    static_assert (kWrapSeamFadeSeconds == kLoopDeclickSeconds, "the overshoot fades out under the take's fade-in");
    static constexpr double kInstrumentFadeSeconds = 0.010;
    /** What the instrument still sounds when a take or an overdub ends (a chord held across the
        loop end, the ring of released notes) is recorded on into the loop start, as it sounds
        live, until it falls silent (kTailSilence for kTailQuietSeconds), a new note is struck,
        the loop stops or kTailMaxSeconds (at most the loop length) have passed. A tail that ends
        on a sound fades out over its last kTailReleaseSeconds, like a damper. A late close
        (overshoot) with no new note after the loop end is the start of that tail: it is added
        to the loop start rather than crossfaded. */
    static constexpr double kTailReleaseSeconds = 0.08;
    static constexpr double kTailMaxSeconds = 8.0;
    static constexpr double kTailQuietSeconds = 0.1;
    static constexpr float kTailSilence = 1.0e-4f;
    /** A toe-switch CC this soon after a pedal CC already switched the mode is only a hint. */
    static constexpr double kToeHintSeconds = 0.3;

    /** Legacy FX banks for user mappings: 0 = presets 1-4, 1..3 = effect
        switches of the input chain (bankEffect), 4+ = the remaining presets, four per bank.
        Instance kWahLatch = the wah latched on (the pedal drives it without the toe switch). */
    static constexpr int kFirstEffectsBank = 1;
    static constexpr int kNumEffectsBanks = 3;
    static constexpr int kWahLatch = -1;
    struct BankEffect { FxType type; int instance; };
    static BankEffect bankEffect (int bank, int bankSlot) noexcept
    {
        constexpr BankEffect effects[kNumEffectsBanks][4] {
            { { FxType::Drive, 0 }, { FxType::Drive, 1 }, { FxType::Delay, 0 }, { FxType::Reverb, 0 } },
            { { FxType::Phaser, 0 }, { FxType::Tremolo, 0 }, { FxType::Chorus, 0 }, { FxType::AutoFunk, 0 } },
            { { FxType::Whammy, 0 }, { FxType::Compressor, 0 }, { FxType::Wah, kWahLatch }, { FxType::Room, 0 } } };
        return effects[std::clamp (bank - kFirstEffectsBank, 0, kNumEffectsBanks - 1)][std::clamp (bankSlot, 0, 3)];
    }
    static bool isEffectsBank (int bank) noexcept { return bank >= kFirstEffectsBank && bank < kFirstEffectsBank + kNumEffectsBanks; }
    /** Message thread (BoardController): how many banks there are (wraps at this). */
    void setBoardBankCount (int banks) noexcept { boardBankCount.store (std::max (1, banks)); }
    int getBoardBankCount() const noexcept { return boardBankCount.load(); }
    /** Board A-D: TRACKS (record / play / mute a track) or SCENES (launch a scene), each
        with its own page of four. BANK pages the tracks. ToggleSwitchMode remains available
        to learned mappings for the older paged scene controls. */
    struct BoardSwitches
    {
        bool scenes = false;
        int trackPage = 0, scenePage = 0;
        bool operator== (const BoardSwitches&) const noexcept = default;
    };
    static constexpr int kSwitchPages = kMaxTracks / 4;
    BoardSwitches boardSwitches() const noexcept { return unpackSwitches (boardSwitchState.load()); }
    void setBoardSwitches (BoardSwitches value) noexcept { boardSwitchState.store (packSwitches (value)); }
    /** The Behringer FCB1010's own pages (Fcb1010Profile.h): tracks 1-4 / 5-8 on its switches 1-4,
        scenes 1-4 / 5-8 on 6-9 (0 or 1 each). Independent of the A-D mode and pages above.
        Switch 5 / 10 flip them; the message thread restores and saves them. */
    struct FcbPages
    {
        int trackPage = 0, scenePage = 0;
        bool operator== (const FcbPages&) const noexcept = default;
    };
    FcbPages fcbPages() const noexcept
    {
        const auto v = fcbPageState.load (std::memory_order_relaxed);
        return { (int) (v & 1u), (int) ((v >> 1) & 1u) };
    }
    void setFcbPages (FcbPages value) noexcept
    {
        fcbPageState.store ((uint32_t) (value.trackPage != 0) | ((uint32_t) (value.scenePage != 0) << 1), std::memory_order_relaxed);
    }
    /** The page A-D show now: the mode's page clamped to what exists. Tracks reach the page
        holding the next new track (its empty switches add and record one); scenes reach the
        project's last scene. */
    static int switchPage (const BoardSwitches& value, int tracks, int scenes) noexcept
    {
        const auto last = value.scenes ? std::clamp ((scenes - 1) / 4, 0, kMaxScenes / 4 - 1)
                                       : std::clamp (tracks / 4, 0, kSwitchPages - 1);
        return std::clamp (value.scenes ? value.scenePage : value.trackPage, 0, last);
    }
    /** A-D switch index (0..3) of a board press whose action pages with the mode, or -1. */
    static int switchIndex (BoardSlot slot, Target target) noexcept
    {
        if (slot < BoardSlot::A || slot > BoardSlot::D || target.isContinuous())
            return -1;
        const auto action = target.getAction();
        return action >= Action::CycleTrack1 && action <= Action::CycleTrack4 ? (int) action - (int) Action::CycleTrack1 : -1;
    }

    /** A track press on a playing loop: MUTE (default: mute / unmute the track, the loop keeps
        running in phase) or OVERDUB (the 1.1.0 cycle). LoopMind > Board (the board menu) sets it;
        Action::TogglePressMode (a learnable action; HOLD BANK DOWN's LOOPER default before 5.1.0)
        flips it; the message thread restores and saves it. Any thread. */
    PressMode pressMode() const noexcept { return (PressMode) pressModeState.load (std::memory_order_relaxed); }
    void setPressMode (PressMode value) noexcept { pressModeState.store ((uint8_t) value, std::memory_order_relaxed); }
    /** When a press's mute / unmute lands (settings). Any thread. */
    MuteTiming muteTiming() const noexcept { return (MuteTiming) muteTimingState.load (std::memory_order_relaxed); }
    void setMuteTiming (MuteTiming value) noexcept { muteTimingState.store ((uint8_t) value, std::memory_order_relaxed); }
    /** The hold-to-undo of a press that started a recording (a new take on an empty slot, armed
        or at once; a Multitrack take) comes this long after the press instead of kHoldSeconds:
        room to stay on the switch a moment after stamping the take in. The take still starts on
        the press. 1.5 s by default, 0.6 to 3 s (settings); applies from the next press. Any thread. */
    double recordHoldSeconds() const noexcept { return recordHoldState.load (std::memory_order_relaxed); }
    void setRecordHoldSeconds (double seconds) noexcept { recordHoldState.store (clampRecordHoldSeconds (seconds), std::memory_order_relaxed); }
    SceneSwitch sceneSwitch() const noexcept { return (SceneSwitch) sceneSwitchState.load (std::memory_order_relaxed); }
    void setSceneSwitch (SceneSwitch value) noexcept { sceneSwitchState.store ((uint8_t) value, std::memory_order_relaxed); }
    /** A track's mute (TrackParams::mute: the mixer's M, the track header, a press) fades the
        track's loops over this long; the loops keep running in phase. */
    static constexpr double kMuteFadeSeconds = 0.010;

    /** Per-scene mutes (docs/DESIGN.md "Model"): every scene remembers which tracks it mutes.
        TrackParams::mute is the ACTIVE scene's (the one the transport follows): whatever sets it
        (a press, the mixer's M, the track header, MIDI) sets it for that scene. When another scene
        becomes active, on its launch sample, every track's mute becomes that scene's (the usual
        kMuteFadeSeconds fade). Any thread: the active scene's is TrackParams::mute. */
    bool sceneMuted (int track, int scene) const noexcept;
    /** Bit t = track t muted in `scene`. Any thread. */
    uint32_t sceneMuteMask (int scene) const noexcept;
    /** Message thread: one track's mute in `scene` (TrackParams::mute too when it is the active one). */
    void setSceneMute (int track, int scene, bool muted);
    /** Message thread: a whole scene's mutes (bit t = track t muted). */
    void setSceneMutes (int scene, uint32_t mask);

    static constexpr double kSongTailSeconds = 4.0;   // a song strip's chain keeps running this long after its last item

    /** The volume pedal's current gain on the board input (target, before smoothing). */
    float getInputPedalGain() const noexcept { return inputPedalTarget.load(); }

    // ---- audio thread ------------------------------------------------------------
    /** Process one block. `timedMidi` (optional) carries sample-stamped MIDI inside this
        block; queued MIDI from pushMidi() is applied at the start of the block. MIDI that
        was queued while the audio device was stopped is discarded. callbackTicks
        timestamps the start of this block on the keyboard input clock. */
    void process (const float* const* inputs, int numInputs,
                  float* const* outputs, int numOutputs,
                  int numSamples, const juce::MidiBuffer* timedMidi = nullptr,
                  int64_t callbackTicks = juce::Time::getHighResolutionTicks()) noexcept;

#if LOOPMIND_TEST_SEAMS
    /** Tests of the replay rack only: installed clips may be unprinted, as before project format 4. */
    bool installsDryClips = false;
    int failClipUndoAllocationOnTrack = -1;   // fail after allocating the first of the two buffers
    /** Tests only: a MarkPrinted waits for track `t`'s replay rack to fade out (audio thread state,
        read between blocks). */
    bool printPendingForTest (int t) const noexcept { return t >= 0 && t < kMaxTracks && printWhenDry[(size_t) t] >= 0; }
    /** Tests only (the test runner's build): called inside process() after the instruments are
        read and before the tracks' FX are, so a test can make the message thread's stores land
        between the two (InstrumentChanges). */
    std::function<void()> betweenInstrumentAndFxSnapshots;
#endif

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
        bool wrapPending = false;     // overshoot close: [length, length + wrapLen) is folded into
        int64_t wrapLen = 0;          // the clip start on the message thread (WrapInstall)
        int64_t wrapSeam = 0;         // first clip index the take recorded (its silent start ends here)
        bool wrapDeferred = false;    // an instrument take's overshoot: pushed once its tail is decided
        bool wrapAdditive = false;    // fold the overshoot by adding it (pure ring-out, no new note)
        bool wrapEnds = false;        // ... and no tail goes on from it: its end fades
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
        int64_t recSound = 0, dubSound = 0;   // the part of it a note takes to sound (soundLatencyFor)
        int64_t fxPointSpacing = 1;
        bool capturingFx = false;
        // click-free edges of what is captured (kLoopDeclickSeconds): a take fades in, and the
        // seamFold samples that arrive past its loop end are added, fading out, at its start; an
        // overdub fades in from dubFadeFrom and out over the last dubFadeOut samples of its window
        int seamFold = 0;
        int64_t seamAt = 0;   // where the take's audio ends: its loop end, or before it (a take cut short)
        bool kindChanged = false;   // the press that started this take changed what its track is in the scene
        bool halveWanted = false;   // Halve asked for while the loop was not whole yet
        int dubFadeOut = 0;
        int64_t dubFadeFrom = 0;

        // overdub layer (copy-on-write undo)
        int64_t layerStartIdx = 0;
        int64_t layerWritten = 0;
        int layerCount = 0;
        int undoLayerCount = 0;
        Smoothed playbackGain;
        float averageLevel() const noexcept { return 1.0f / (float) std::max (1, layerCount); }
        bool canUndo = false, canRedo = false;
        uint8_t undoPending = 0;      // 1 = undo, 2 = redo being built on the message thread
        bool undoAfterDub = false;    // undo asked for while its layer was still being written (undoLayer)

        uint64_t gen = 0;
        uint32_t contentVersion = 0;

        // loop-region edit: the replaced audio fades out over the new one (never owned here;
        // the buffer outlives the fade, see retireAfterRegionFade)
        const ClipBuffer* regionFadeFrom = nullptr;
        int64_t regionFadeLength = 0;
        int64_t regionFadeUntil = 0;  // engine clock after which the fade is over in any case
        int regionFadeChannels = 1;
        int regionFadeLeft = 0, regionFadeTotal = 1;

        // instrument tail (kTailReleaseSeconds): input arriving in [tailFrom, tailEnd) is added at
        // its loop index; tailEnd == tailFrom: none, kForever: open
        bool fromInstrument = false;  // recorded from an instrument (its playback is declicked)
        bool tailDecided = false;     // the new-note check at tailFrom has passed
        bool tailLayer = false;       // the tail of an overdub: part of that layer's undo
        bool tailBarred = false;      // the sound was changed before it began: the end fades instead
        bool dubSmooth = false;       // the overdub continues a tail: no fade-in
        int64_t tailFrom = 0, tailEnd = 0, tailLatency = 0;
        int64_t tailNotesFrom = 0;    // a note-on at or after this position is a new note
        int64_t tailWritten = 0, tailMax = 0, tailQuiet = 0;
        int64_t tailQuietMax = 0;     // it ends after this long a silence (armTail)
        int tailFadeOut = 0;          // its last samples fade out (a new overdub takes over)
        uint32_t tailNotes = 0;
        const void* tailInstrument = nullptr;
        bool tailOpen() const noexcept { return tailEnd > tailFrom; }

        // MIDI capture (MidiCaptureEvent): keys this take or overdub caught down, whose note-off is
        // still owed, and the latency they were placed with
        std::array<uint64_t, 32> midiHeld {};   // 16 channels x 128 keys
        bool midiSustain = false;
        bool midiStateSent = false;   // the controllers' state at the window's start went out
        bool midiLastDub = false;     // the last window was an overdub (else the take)
        int64_t midiLatency = 0;
        uint8_t midiGaps = 0;         // MidiGap bits sent for what records now (findMidiGaps)

        bool fractional() const noexcept { return exactLen != (double) length || phase != (double) anchor; }
    };

    /** Position inside a (possibly fractional-period) loop, advanced sample by sample. */
    struct LoopCursor
    {
        double k = 0.0;
        int64_t start = 0, next = 0;
    };
    static int64_t roundStart (double at) noexcept;
    static void initCursor (const Slot& c, int64_t p, LoopCursor& cur) noexcept;
    static int64_t cursorIndex (const Slot& c, LoopCursor& cur, int64_t p) noexcept;
    static int roundWrites (const Slot& c, const LoopCursor& cur, int64_t p) noexcept;

    struct Ramp
    {
        float current = 0.0f;
        float next (float target, float step) noexcept
        {
            current = current < target ? std::min (target, current + step) : std::max (target, current - step);
            return current;
        }
    };

    struct Retired { ClipBuffer* buffer = nullptr; uint32_t block = 0; int64_t untilClock = 0; };

    struct UndoRequest
    {
        int track = 0, scene = 0;
        ClipBuffer* audio = nullptr;
        ClipBuffer* undo = nullptr;
        int64_t length = 0, start = 0, written = 0;
        int channels = 1;
    };

    struct WrapRequest
    {
        int track = 0, scene = 0;
        ClipBuffer* audio = nullptr;
        ClipBuffer* undo = nullptr;
        int64_t length = 0, over = 0, seam = 0;
        int channels = 1;
        bool additive = false, ends = false;
    };

    // command / action handling (audio thread)
    void handleCommand (const Command& c) noexcept;
    void handleMidi (const uint8_t* data, int size) noexcept;
    void fireFbvHolds() noexcept;
    void trackButton (int track, bool down) noexcept;
    template <class Press> void watchTrackPress (int track, Press press) noexcept;
    struct TrackButtonHold { int64_t at = kForever; int scene = 0; bool song = false; };
    std::array<TrackButtonHold, kNumDirectCycleTracks> trackButtons {};
    /** The board input's first channel that the device delivers (the tuner listens to it). */
    const float* boardInputPtr() const noexcept;
    const float* songTrackInput (int st) const noexcept;
    void finishLearn (TriggerMode mode) noexcept;
    void applyContinuous (Continuous c, float value01) noexcept;
    void doAction (Action a) noexcept;

    /** THE press cycle, shared by every control that presses a clip (A-D, Space / the record
        button = Action::Cycle on the live track, number keys, board keys, a grid click, a
        PEDALBOARD hold that records the live track): record -> close and play -> mute / unmute
        (press mode MUTE) or overdub / play (OVERDUB); a stopped clip launches in sync. */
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
    void stopClipsExcept (int scene) noexcept;
    void takeScene (int s) noexcept;
    void stopTrack (int t) noexcept;
    void stopAll() noexcept;
    void finishStop (bool keepWindows = false) noexcept;
    void closeCaptureWindows() noexcept;
    void closeCaptureWindow (int t, int s) noexcept;
    void launchScene (int s, int onlyTrack = -1) noexcept;
    void undoLayer (int t, int s, bool redo) noexcept;
    void undoOrClear (int t, int s) noexcept;
    void playStopAll() noexcept;
    void beginTentativeDub (int t, int s, const Slot& before) noexcept;
    void cancelTentativeDub (const Slot&) noexcept;
    void finishTrackPress (int track) noexcept;
    bool restoreTentativeDub (int t, int s) noexcept;
    // press to mute: a track's mute, now or on the grid (muteAt), faded by muteGain
    void pressMute (int t) noexcept;
    void scheduleMute (int t, int scene, bool muted, int64_t at) noexcept;
    void startOverdubCommand (int t, int s) noexcept;
    void installUndo (const Command& c) noexcept;
    void requestWrap (int t, int s) noexcept;
    void installWrap (const Command& c) noexcept;
    void clearSlot (int t, int s) noexcept;
    // instrument tails and click-free loop edges (kLoopDeclickSeconds, kTailReleaseSeconds)
    bool capturing (const Slot& c) const noexcept
    {
        return running && (c.recEnd > pos || c.dubEnd > pos || (c.tailOpen() && c.tailEnd > pos));
    }
    void keepCaptureWindows (int64_t shift) noexcept;
    void armSeamFold (Slot& c) noexcept;
    void fadeOutDub (Slot& c) noexcept;
    void fadeEndWithoutTail (Slot& c) noexcept;
    void armTail (Slot& c, int t, int64_t from, int64_t tailLatency, bool layer) noexcept;
    void decideTail (Slot& c, int t, int s, const Instrument* instrument) noexcept;
    void endTail (Slot& c, int64_t at, bool fade) noexcept;
    /** What an instrument sounds like while its tail is recorded. The tail is the sound the take
        ended with ringing out: a change of any of this ends it (renderTrack), so nothing turned
        after the close is written into the loop. (A move inside a plugin's own window is not seen.) */
    struct TailSound
    {
        std::array<float, kInstrumentMacros> macros {};
        int preset = -1;
        float pan = 0.0f;
        bool on = true, liveFx = true;
        const void* inserts = nullptr;
        std::array<int, 4> plugins {};   // each one switched on or off
        FxState fx;
        bool operator== (const TailSound&) const noexcept = default;
    };
    std::array<TailSound, kMaxTracks> tailSounds {};
    TailSound tailSoundNow (int track) const noexcept;
    void pushTail (int t, const Slot& c, int64_t index, float l, float r) noexcept;
    bool trackFading (int t) const noexcept;
    void halve (Slot& c) noexcept;
    void install (const Command& c) noexcept;
    void swapBuffers (const Command& c) noexcept;
    void fadeSwap (const Command& c) noexcept;
    void clearMoved (const Command& c) noexcept;
    void resetAll() noexcept;
    void tapTempo() noexcept;
    void setTempo (double requestedBpm) noexcept;
    void setMasterFromClip (const Slot& c) noexcept;
    // free mode: per-scene loops
    double snapUnitFor (int scene) const noexcept;
    double takeUnitFor (const Slot& c, int scene) const noexcept;   // 0 where the unit does not fit in the take's buffer
    bool sceneRunning (int scene, bool includeClick) const noexcept;
    int64_t sceneBoundaryAtOrBefore (int scene, int64_t p) const noexcept;
    void activateScene (int scene) noexcept;
    void setSceneFromClip (int scene, const Slot& c) noexcept;
    void setSceneLoop (int scene, int64_t length, double sceneTempo) noexcept;
    bool sceneHasClips (int scene) const noexcept;
    bool trackHasClips (int track) const noexcept;   // any scene of the track holds a clip (audio thread)
    // loop-region editor (one undoable edit, possibly spanning every clip of a scene)
    struct RegionEntry
    {
        int track = -1;
        ClipBuffer* heldAudio = nullptr;   // the other version (owned by the record)
        ClipBuffer* heldUndo = nullptr;
        int64_t heldLength = 0;
        double heldExact = 0.0;
        const ClipBuffer* current = nullptr; // what the slot holds while the record is valid
        int64_t currentLength = 0;
    };
    struct RegionRecord
    {
        bool active = false, undone = false, rejected = false, sceneSaved = false;
        uint64_t session = 0;
        int scene = -1;
        int count = 0;
        std::array<RegionEntry, kMaxTracks> entries {};
        int64_t heldSceneLength = 0;
        double heldSceneTempo = 0.0;
    };
    static constexpr double kRegionFadeSeconds = 0.01;
    void regionEdit (const Command&) noexcept;
    void regionScene (const Command&) noexcept;
    void regionRevert (const Command&) noexcept;
    bool regionUndo (int t, int s, bool redo) noexcept;
    bool regionEditable (const Slot&) const noexcept;
    bool regionValid() const noexcept;
    void regionSwap() noexcept;
    void discardRegion() noexcept;
    void startRegionFade (Slot&) noexcept;
    void retireAfterRegionFade (ClipBuffer*) noexcept;
    RegionRecord region;
    std::array<int, kMaxScenes> sceneMaster {};
    uint32_t regionRejectCount = 0;
    // board: everything the FBV and the screen's board do lands on the input chain
    MixerFxStack* boardStack() const noexcept;
    FxInserts* boardInserts() const noexcept { return activeInserts (inputInserts); }
    /** The input chain's output for this chunk (scratchBoard), and whether a track needs it. */
    void renderBoardInput (int offset, int numSamples) noexcept;
    bool boardWanted() const noexcept;
    bool recordsBoard (int track) const noexcept;   // audio thread: recordsBoardInput with this block's instruments
    int boardLatencyNow() const noexcept;
    void stepBoardBank (int step) noexcept;
    void cycleTrack (int t) noexcept;
    void markTrackPrinted (int t, int s) noexcept;   // track t's loop in scene s (audio and undo) is final
    void keysFollowBoard (TrackInput next, int count) noexcept;
    void onBoardInput (int first, int end) noexcept;   // tracks first..end-1 the board adds: on the board input
    void addTrack (int slot, bool keys = false) noexcept;
    void pageSwitches (int step) noexcept;
    static uint32_t packSwitches (BoardSwitches v) noexcept
    {
        return (v.scenes ? 1u : 0u) | ((uint32_t) std::clamp (v.trackPage, 0, kSwitchPages - 1) << 8)
               | ((uint32_t) std::clamp (v.scenePage, 0, kMaxScenes / 4 - 1) << 16);
    }
    static BoardSwitches unpackSwitches (uint32_t v) noexcept
    {
        return { (v & 1u) != 0, (int) ((v >> 8) & 0xffu), (int) ((v >> 16) & 0xffu) };
    }
    void toggleBankEffect (FxType type, int instance, Action source) noexcept;
    /** A board switch with Action::StompSwitch: its assigned scene, effect, pedal target or preset. */
    void toggleStomp (BoardMode mode, BoardSlot slot) noexcept;
    void requestPresetSwitch (int pageSlot) noexcept;
    bool togglePluginSlot (int pluginSlot, Action source) noexcept;
    void tapDelay() noexcept;
    void setPedalWah (bool wah) noexcept;
    void engageWah (bool on) noexcept;
    /** A pedal target switch (GAIN / WHAMMY / DLY TIME / WAH): aim the pedal's WAH position,
        or release it back to the wah when it is already aimed there. */
    void syncPedalEffects() noexcept;
    void aimPedal (PedalAim target) noexcept;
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
    void fireDeferredUndo() noexcept;
    int64_t earliestPending() const noexcept;
    void render (int offset, int numSamples) noexcept;
    void prepareLoopMix (bool anySolo) noexcept;
    void renderTrack (int t, int offset, int numSamples) noexcept;
    void renderSongTrack (int st, int offset, int numSamples) noexcept;
    void songRecordChunk (int n) noexcept;
    void endSongRecord (SongRecordEnd) noexcept;
    void songCaptureScan (int64_t songSample) noexcept;
    int64_t loopReadIndex (const Slot&, int64_t p) const noexcept;
    void songDrainLoopEvents();
    void startSongRecordNow (uint32_t mask) noexcept;
    void resetSongRecorder();
    void renderReplayFx (int track, int scene, const FxAutomation*, float* left, float* right, int numSamples) noexcept;
    void selectReplayScene (int track, int scene) noexcept;
    FxState trackFxState (int track) const noexcept;
    void captureTrackFx (Slot&, int64_t sample, const FxState&) noexcept;
    void syncBusRouting() noexcept;
    void mixToHardware (int channel, const float* left, const float* right, int offset, int numSamples) noexcept;
    void mixToBus (int bus, const float* left, const float* right, int numSamples) noexcept;
    void renderBuses (int offset, int numSamples) noexcept;
    void renderOutputEffects (int offset, int numSamples) noexcept;
    void renderOutputFaders (int offset, int numSamples) noexcept;
    void captureStream (int offset, int numSamples) noexcept;
    void mixStream (int offset, int numSamples) noexcept;
    void publishMixerMeters (int numSamples) noexcept;
    void computeMonitorOwners() noexcept;
    bool sharesMonitorInput (int a, int b) const noexcept;
    void serviceMonitorRule() noexcept;
    int monitorSeenTrack = -1, monitorSeenSongTrack = -1;   // message thread
    bool metronomeFollowsRecording() const noexcept;
    void publishWaveforms() noexcept;
    int waveformCursor = 0;
    void renderMetronome (int offset, int numSamples, int64_t songAt) noexcept;   // songAt: the playing song's position (-1: stopped)
    /** The click's switch: the active scene's with a click track, else the metronome's. */
    bool clickOn() const noexcept;
    void setClickOn (bool on) noexcept;
    void publish() noexcept;

    // message thread helpers
    void serviceRetired();
    void serviceUndo();
    void serviceWrap();
    void serviceCompaction();
    /** A one-channel loop where an instrument plays gets two channels (the same audio), so an overdub
        keeps the instrument's stereo and pan. True: one was posted. */
    bool serviceMonoClips();
    bool postFadeSwap (int track, int scene, const ClipSnapshot&, const float* const* data, int numChannels,
                       uint32_t stackTag, uint32_t midiTag, bool sameAudio);

    const float* inPtr (int deviceChannel) const noexcept;
    float* outPtr (int deviceChannel) const noexcept;
    Slot& slot (int t, int s) noexcept { return slots[(size_t) t][(size_t) s]; }

    // ---- configuration
    EngineConfig config;
    std::atomic<double> sampleRateAtomic { 48000.0 };
    std::atomic<double> maxClipSecondsAtomic { 120.0 };
    std::atomic<bool> audioRunning { false };
    AudioLoad load;
    double ticksPerSecond = (double) juce::Time::getHighResolutionTicksPerSecond();
    int maxBlock = 512;

    // ---- audio-thread state
    double sampleRate = 48000.0;
    float smoothCoeff = 0.001f;
    float pedalCoeff = 0.002f;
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
    std::array<int64_t, kMaxScenes> sceneLen {}, sceneOrigin {};
    std::array<double, kMaxScenes> sceneTempo {};
    int activeScene = 0;
    int boardBank = 0;
    std::atomic<int> boardBankCount { 5 };
    std::atomic<uint32_t> boardSwitchState { 0 };
    std::atomic<uint32_t> fcbPageState { 0 };
    std::array<int, kNumBoardSlots> switchTrack = [] { std::array<int, kNumBoardSlots> a {}; a.fill (-1); return a; }();   // the track a press whose hold undoes acted on
    std::array<std::array<std::atomic<int>, kNumBoardSlots>, 2> stomps {};   // [BoardMode][BoardSlot]: stomp codes (BoardStomps.h)
    bool wahLatch = false;
    std::atomic<float> inputPedalTarget { 1.0f };
    Smoothed inputPedalSm;
    bool wahEngaged = false;        // the pedal (or the latch) switched the input chain's wah on
    std::atomic<uint32_t> boardInputState { 0 };   // channel << 1 | stereo
    std::atomic<float> boardTrimTarget { 1.0f };
    Smoothed boardTrimSm;
    bool boardValid = false;        // scratchBoard holds this chunk's chain output
    int64_t pedalModeClock = -1;    // when a pedal CC last switched VOL/WAH
    int64_t lastDelayTapClock = -1;
    std::atomic<bool> metronomeOn { false };   // the click with no click track (removeClickTrack writes it on the message thread)
    ClickTrack click;
    bool clickSilenced = false;     // a loop is soloed and the click track is not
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
    int keyboardBuffer = 0;
    int numTracks = kDefaultTrackCount, numScenes = kDefaultSceneCount;
    uint16_t unusedTracks = 0;
    TrackSlots slotsInUse() const noexcept { return { numTracks, unusedTracks }; }
    void useSlot (int t) noexcept;   // a new track in an unused slot, on the board input
    int selTrack = 0, selScene = 0;
    ExpressionTarget exprTarget = ExpressionTarget::TrackVolume;

    std::atomic<float> masterVolumeTarget { 1.0f };
    std::atomic<float> feedbackTarget { 1.0f };
    std::atomic<float> metronomeLevelTarget { 0.5f };
    std::atomic<float> inputMonitorTarget { 1.0f };
    Smoothed masterSm, feedbackSm, metroSm, inputMonitorSm;
    Smoothed metroAccentSm, metroDivisionSm, metroPanL, metroPanR;
    std::array<Smoothed, kMetronomeRouteCount> metroRouteSm;
    std::array<Smoothed, kMaxTracks> panLSm {}, panRSm {};
    std::array<Smoothed, kMaxTracks> instLSm {}, instRSm {};   // a monitored instrument's track fader and pan
    std::array<Smoothed, kMaxTracks> inputTrimSm {}, sendSm {};
    std::array<Smoothed, kMixerBusCount> busGainSm {};
    std::array<Smoothed, kMixerOutputCount> outputGainSm {};
    std::array<Ramp, kMaxTracks> monLSm {}, monRSm {};   // monitor owner crossfade per bus side

    /** How the overshoot of a take closed late (what it recorded past its loop end, at buffer
        index length + w) lies in the loop start: sample w of it is added to clip index w at
        gain (w). It fills the take's silent start [0, fill), fading out over its last `tail`
        samples where it ends there, or under the take's fade-in [start, start + fade) where it
        reaches the take (the complement of that fade-in); an additive overshoot (an instrument
        ringing on) is added as it is, its end faded where no tail goes on from it. The message
        thread folds it into a new buffer with these gains (serviceWrap); until that is installed
        the loop plays it from where it was recorded with the same gains, so the loop sounds the
        same before and after. */
    struct WrapFold
    {
        int64_t from = 0;             // buffer index of the overshoot's first sample (the loop length)
        int64_t fill = 0, tail = 0;
        int64_t start = 0, fade = 0;
        int64_t end = 0;              // clip indices from here on take nothing
        float gain (int64_t w) const noexcept
        {
            if (w < fill)
                return w >= fill - tail && tail > 0 ? (float) (fill - w) / (float) (tail + 1) : 1.0f;
            if (w >= start && w < start + fade)
                return 1.0f - (float) (w - start + 1) / (float) (fade + 1);   // 1 - the take's own fade-in
            return 0.0f;
        }
        static WrapFold of (int64_t len, int64_t overLen, int64_t seam, int64_t seamFade, int64_t tailFade, bool additive, bool ends) noexcept
        {
            WrapFold f;
            if (len <= 0 || overLen <= 0)
                return f;
            f.from = len;
            if (additive)
            {
                f.fill = f.start = f.end = std::min (overLen, len);
                f.tail = ends ? std::clamp<int64_t> (tailFade, 1, f.fill) : (int64_t) 0;
                return f;
            }
            f.start = std::min (seam, len);
            f.fill = std::min (overLen, f.start);
            f.tail = overLen < f.start ? std::clamp<int64_t> (tailFade, 1, f.fill) : (int64_t) 0;
            f.fade = overLen > f.start ? std::min ({ seamFade, overLen - f.start, len - f.start }) : (int64_t) 0;
            f.end = f.fade > 0 ? f.start + f.fade : f.fill;   // (never past the overshoot: nothing is read there)
            return f;
        }
    };
    /** Folds the overshoot `over` into the clip start `dst`. Added, not replaced: an overdub made
        before the fold stays. The rest of the overshoot is dropped (the take already holds that
        part of the loop). */
    static void foldOvershoot (float* dst, const float* over, const WrapFold& fold) noexcept
    {
        for (int64_t w = 0; w < fold.end; ++w)
            dst[w] += over[w] * fold.gain (w);
    }
    /** The fold of a slot whose overshoot waits to be installed (none: end == 0). */
    WrapFold pendingFold (const Slot& c) const noexcept;

    // click-free loop edges (kLoopDeclickSeconds)
    struct LoopTrace   // what a slot played last block: where it would continue
    {
        const ClipBuffer* audio = nullptr;
        int channels = 1;
        int64_t length = 0, next = 0;
        float gain = 0.0f, fadeIn = 1.0f;
        WrapFold fold;   // the overshoot it played from past its end
    };
    std::array<std::array<LoopTrace, kMaxScenes>, kMaxTracks> loopTraces {};
    struct LoopTail    // a loop that stopped or jumped, fading out where it would have continued
    {
        const ClipBuffer* audio = nullptr;
        int channels = 1, scene = -1, left = 0;
        int64_t length = 0, index = 0;
        float gain = 0.0f;
        WrapFold fold;
    };
    static constexpr int kLoopTails = 4;
    std::array<std::array<LoopTail, kLoopTails>, kMaxTracks> loopTails {};
    std::array<Ramp, kMaxTracks> loopEnvelope {};          // the loop bus after the replay rack
    // An instrument track's own FX come and go with a fade (kLoopDeclickSeconds): 1 is through them, 0 the
    // dry sound. Live FX on its monitor (they run on an instrument taken out until they have faded), the
    // replay rack on its loops. Switched, or the instrument put in or taken out: never a step.
    std::array<Ramp, kMaxTracks> liveFxMix {}, replayFxMix {};
    // The instrument taken out takes its FX with it (InstrumentTracks::chooseSlot removes the track's
    // chain and plugins at once): the audio thread keeps running the ones it was heard through
    // (chain, live plugins, replay plugins) until both mixes have faded to 0, then lets them go.
    // So it does with a chain or plugin set that is replaced under an instrument that plays on (a
    // plugin added, removed, moved), until the live mix has faded: the next one fades in after it.
    // They stay alive while fxHeldPublished names them (serviceRetired).
    static constexpr int kHeldFx = 3;
    std::array<std::array<InputProcessor*, kHeldFx>, kMaxTracks> fxHeld {};
    std::array<std::array<std::atomic<const InputProcessor*>, kHeldFx>, kMaxTracks> fxHeldPublished {};
    std::array<uint8_t, kMaxTracks> fxHolds {};    // bit k: fxHeld[k] is held (null: that there was none)
    std::array<bool, kMaxTracks> fxLeaves {};      // held because the instrument left: the replay rack fades too
    bool holdsFx (size_t track) const noexcept { return fxHolds[track] != 0; }
    /** Something may be heard or recorded through a track's live FX. In Loops always, so they are
        settled when a take starts; in Multitrack only while the track captures or waits to. */
    bool liveWanted (int track) const noexcept;
    /** Live FX nobody listens to any more run on with silence at their input until they have rung
        out (kBoardQuietSeconds, kBoardDrainSeconds), so no old echo is left in them to sound in,
        or be recorded with, what plays through them next. */
    void drainTrackFx (int numSamples) noexcept;
    std::array<bool, kMaxTracks> fxDraining {};    // one of the track's sets may still ring
    std::array<Smoothed, kMaxTracks> playPanL {}, playPanR {};   // TrackParams::playPan
    std::array<bool, kMaxTracks> panReseeds {};    // another instrument is in: it starts at its own pan
    struct FadePan { float left = 1.0f, right = 1.0f; bool apart = false; };
    std::array<FadePan, kMaxTracks> fadePans {};   // the place the one it replaced fades out at
    // the input trim the instrument was heard at, for its fade-out once the track reads its input
    std::array<float, kMaxTracks> fadeTrim = [] { std::array<float, kMaxTracks> a {}; a.fill (1.0f); return a; }();
    struct InputBridge { float last0 = 0.0f, last1 = 0.0f, d0 = 0.0f, d1 = 0.0f; int left = 0; bool armed = false; };
    std::array<InputBridge, kMaxTracks> inputBridges {};   // a device restart under a capture, an instrument at another pan: the input's jump, let go over 5 ms
    std::array<bool, kMaxTracks> loopFading {};             // keeps the frozen replay out of a fade
    // The input chain never changes on a jump. What the board renders with (its socket, its
    // chain, its plugins) is replaced under a short dip: the output fades out with the old
    // set (kLoopDeclickSeconds), the new one is taken at silence and fades in. The old chain
    // and plugins stay alive while boardPublished names them (serviceRetired).
    struct BoardPath
    {
        TrackInput input;
        InputProcessor* chain = nullptr;
        FxInserts* inserts = nullptr;
        bool operator== (const BoardPath&) const = default;
    };
    BoardPath boardPath;
    bool boardPathValid = false;
    Ramp boardDuck { 1.0f };
    int boardDuckHold = 0;   // samples the dip stays at silence (the new path's latency)
    /** The chain when nothing is heard or recorded through it any more (Multitrack mode between
        takes): it runs on with its input closed until its output has been silent for
        kBoardQuietSeconds (longer than a delay's longest repeat), kBoardDrainSeconds at most. */
    static constexpr double kBoardDrainSeconds = 30.0, kBoardQuietSeconds = 2.5;
    Ramp boardFeed { 1.0f };
    float boardFeedTarget = 1.0f;
    int64_t boardDrainSamples = 0, boardQuietSamples = 0, boardDrainLeft = 0, boardQuiet = 0;
    std::array<std::atomic<const InputProcessor*>, 2> boardPublished {};
    void takeBoardPath (const BoardPath& next) noexcept;
    void renderBoardPiece (int off, int at, int n, float duckTarget, float trimTarget) noexcept;
    // A track's input never changes on a jump either (another socket, onto or off the board
    // input): what it reads fades out, the new input is taken at silence and fades in.
    struct InputSource
    {
        enum class Kind : uint8_t { None, Direct, Board, Keys };
        Kind kind = Kind::None;
        int channel = -1;
        bool stereo = false;
        bool operator== (const InputSource&) const = default;
    };
    std::array<InputSource, kMaxTracks> trackSource {};
    std::array<Ramp, kMaxTracks> trackSourceGain {};
    int declickSamples = 240;
    float declickStep = 1.0f / 240.0f;
    int64_t wrapTailFade = 144;   // kTailFadeSeconds
    // instruments: a replaced one fades out, the On switch ramps, note-ons are timed
    static constexpr int kInstrumentFades = 3;   // instruments replaced inside one fade-out, fading side by side
    std::array<Instrument*, kMaxTracks> seenInstrument {};
    static constexpr std::array<int, kMaxTracks> kNoScenes = [] { std::array<int, kMaxTracks> a {}; a.fill (-1); return a; }();
    std::array<int, kMaxTracks> printWhenDry = kNoScenes;   // MarkPrinted waiting for the replay rack to fade out: the scene, or -1
    // A track a keyboard added (its track button, NextTrackOrNew) takes the keys' instrument: the
    // message thread installs a copy (UiRequest::keysTrack), and so does an audio track a keyboard
    // records on. Until it is there, however long a plugin takes to load, the track reads silence,
    // never its audio input, and a take it started becomes the instrument's take when it arrives.
    std::array<bool, kMaxTracks> keysWait {};
    /** What a press came from. It only matters to a press that starts a new take: a pedalboard
        records an audio track, a keyboard an instrument track, anything else what the track is. */
    enum class PressSource : uint8_t { Other, Board, Keyboard };
    PressSource pressSource = PressSource::Other;
    void applyPressKind (int track, int scene) noexcept;
    void undoPressKind (int track, int scene, Slot&) noexcept;
    int keysSource = -1;   // while a keyboard's control acts: the track whose instrument a new track takes
    int keysInstrumentTrack() const noexcept;
    std::atomic<float>& keysPan() noexcept;   // what the keyboard's Pan knob turns
    void adoptKeysInstrument (int track) noexcept;
    uint32_t newMidiTag() noexcept;
    void beginTakeMidi (int track, int scene, Slot&) noexcept;
    /** Did a press start a recording on (track, scene)? `before`: the slot's state before it
        (song: the press went to a Multitrack track; it starts a take when none runs). */
    bool pressStartedRecording (int track, int scene, ClipState before, bool song) const noexcept;
    int64_t recordHoldAt() const noexcept { return clock + (int64_t) std::llround (recordHoldSeconds() * sampleRate); }
    std::array<std::array<Instrument*, kInstrumentFades>, kMaxTracks> fadingInstrument {};
    std::array<std::array<std::atomic<const InputProcessor*>, kInstrumentFades>, kMaxTracks> fadingPublished {};   // not freed while set
    std::array<std::array<int, kInstrumentFades>, kMaxTracks> instrumentFadeLeft {};
    std::array<bool, kMaxTracks> fadeIntoCapture {};   // the track recorded the instrument as it was taken out
    int instrumentFadeTotal = 480;
    std::array<Ramp, kMaxTracks> instrumentOnGain = [] { std::array<Ramp, kMaxTracks> a {}; for (auto& r : a) r.current = 1.0f; return a; }();
    std::array<float, kMaxTracks> instrumentOnTarget = [] { std::array<float, kMaxTracks> a {}; a.fill (1.0f); return a; }();   // where that ramp heads
    // the On switch a fading instrument was heard at as it left, and the ramp it was on
    std::array<std::array<Ramp, kInstrumentFades>, kMaxTracks> fadingOnGain {};
    std::array<std::array<float, kInstrumentFades>, kMaxTracks> fadingOnTarget {};
    std::array<const Instrument*, kMaxTracks> noteOnsOf {};
    std::array<uint32_t, kMaxTracks> noteOnsSeen {};
    std::array<int64_t, kMaxTracks> lastNoteOnPos = [] { std::array<int64_t, kMaxTracks> a {}; a.fill (std::numeric_limits<int64_t>::min() / 4); return a; }();
    // the last kTailReleaseSeconds a tail wrote (index, input), so its end can fade out afterwards
    struct TailRing
    {
        std::vector<int64_t> index;
        std::vector<float> left, right;
        int head = 0, count = 0;
        const Slot* owner = nullptr;
        const ClipBuffer* audio = nullptr;
    };
    std::array<TailRing, kMaxTracks> tailRings;
    int64_t tailQuietSamples = 4800;
    int64_t tailMaxSamples = 384000;
    std::atomic<int64_t> publishedClock { 0 };   // the engine clock at the end of the last block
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

    /** In press mode OVERDUB a track press starts an overdub at once, but
        holding the same switch means "undo the last layer". The press's overdub would
        overwrite the undo copy of that last layer, so while the hold is still possible
        (kHoldSeconds after the press) every sample the overdub changes is saved first; the
        hold puts them back (newest first, so wrapped writes restore correctly) and then
        undoes the layer before it. Buffers are allocated in prepare(); a window longer than
        them (never with the default sizes) falls back to a plain undo. Work at the hold is
        bounded by the hold window, not by the clip length. */
    struct TentativeDub
    {
        const Slot* slot = nullptr;   // nullptr = none
        int64_t until = 0;            // engine clock after which the hold can no longer fire
        struct Write { int64_t index; float audio0, audio1, undo0, undo1; };
        std::vector<Write> saved;
        size_t count = 0;
        Slot before;                  // the slot's fields before the press
    };
    std::array<TentativeDub, kMaxTracks> tentativeDubs;
    /** The same for a press that muted / unmuted a playing loop: a hold within kHoldSeconds puts
        the track's mute back as it was before the press, then undoes. */
    struct TentativeMute
    {
        int64_t until = -1;
        bool muted = false;           // TrackParams::mute before the press
        int64_t at = -1;              // its pending change before the press (muteAt / muteTo)
        bool to = false;
        int scene = -1;
    };
    std::array<TentativeMute, kMaxTracks> tentativeMutes;
    bool restoreTentativeMute (int t) noexcept;

    std::atomic<uint8_t> pressModeState { (uint8_t) PressMode::Mute };
    std::atomic<uint8_t> muteTimingState { (uint8_t) MuteTiming::Instant };
    std::atomic<double> recordHoldState { kDefaultRecordHoldSeconds };
    static_assert (std::atomic<double>::is_always_lock_free);   // read on the audio thread
    std::atomic<uint8_t> sceneSwitchState { (uint8_t) SceneSwitch::LoopEnd };
    std::array<int64_t, kMaxTracks> muteAt = [] { std::array<int64_t, kMaxTracks> a {}; a.fill (-1); return a; }();   // transport position of a pending press mute, or -1
    std::array<bool, kMaxTracks> muteTo {};          // what it sets TrackParams::mute to
    std::array<int, kMaxTracks> muteScene {};        // a pending mute belongs to the scene that requested it
    // every scene's mutes; the active scene's entry follows TrackParams::mute (syncSceneMutes)
    std::array<std::array<std::atomic<bool>, kMaxScenes>, kMaxTracks> sceneMutes {};
    void syncSceneMutes() noexcept;                       // audio thread: the active scene's entries = TrackParams::mute
    void setMuteIn (int t, int scene, bool muted) noexcept;   // audio thread: a scene's mute (TrackParams::mute if active)
    void initSceneMutes (int firstTrack, int endTrack, int firstScene, int endScene) noexcept;   // = TrackParams::mute
    std::array<Ramp, kMaxTracks> muteGain = [] { std::array<Ramp, kMaxTracks> a {}; for (auto& r : a) r.current = 1.0f; return a; }();   // 1 = audible, 0 = muted (linear, kMuteFadeSeconds)
    float muteStep = 0.002f;

    Metronome metronome;
    std::array<std::array<Slot, kMaxScenes>, kMaxTracks> slots {};
    std::array<TrackParams, kMaxTracks> tracks {};
    std::array<MixerBusParams, kMixerBusCount> buses {};
    std::array<MixerOutputParams, kMixerOutputCount> outputPairs {};
    MixerStreamParams stream;
    struct TrackMix
    {
        int bus = kMixerHardware;
        int channel = 0;
        bool audible = true;
        int replayScene = -1, playbackScene = -1;
        float level = 1.0f;
        Smoothed gain;
    };
    std::array<TrackMix, kMaxTracks> trackMix {};
    SongPlayer songPlayer;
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
    /** One track in one scene. The message thread owns the processors and writes a scene's values
        while it is not active; the audio thread stores the active scene's values (TrackParams, the
        instrument, the chain) here when it leaves it. `current` is null again at once when a
        pedalboard press takes the instrument out. */
    struct ScenePart
    {
        std::atomic<InputProcessor*> current { nullptr };
        std::shared_ptr<InputProcessor> owned;
    };
    struct SceneCell
    {
        ScenePart instrument, inserts, replayInserts, playback;
        std::atomic<bool> playbackOn { false };
        std::array<std::atomic<float>, kInstrumentMacros> macros {};
        std::atomic<int> preset { -1 };
        std::atomic<float> pan { 0.0f };
        std::atomic<bool> on { true }, liveFx { true }, replayFx { true }, replayFxChanges { true }, captureFxChanges { false };
        std::atomic<uint32_t> midiInput { 0 };
        AtomicWords<FxState> fx;
        std::atomic<bool> fxSet { false };
    };
    static constexpr int kKeptScene = kMaxScenes;   // the column of keepSceneState
    using SceneCells = std::array<std::array<SceneCell, kMaxScenes + 1>, kMaxTracks>;
    std::unique_ptr<SceneCells> sceneCells = std::make_unique<SceneCells>();
    SceneCell& cell (int t, int s) noexcept { return (*sceneCells)[(size_t) t][(size_t) s]; }
    const SceneCell& cell (int t, int s) const noexcept { return (*sceneCells)[(size_t) t][(size_t) s]; }
    static bool isCell (int t, int s) noexcept { return t >= 0 && t < kMaxTracks && s >= 0 && s < kMaxScenes; }
    bool sceneFlag (int t, int s, std::atomic<bool> TrackParams::* live, std::atomic<bool> SceneCell::* stored) const noexcept
    {
        return s == stateScene() ? (tracks[(size_t) t].*live).load() : (cell (t, s).*stored).load();
    }
    std::array<std::array<std::atomic<bool>, 2>, kMaxTracks> kindMonitorOff {};   // monitorOfKind, inverted: [track][instrument]
    std::array<std::atomic<int8_t>, kMaxTracks> monitorFrom {}, monitorLoan {};   // MonitorState (kNoTrack: the constructor)
    std::atomic<uint32_t> monitorSwaps { 0 };   // odd while the audio thread changes tracks' kinds
    std::atomic<uint32_t> keysWaiting { 0 };    // keysWait as last published
    MonitorState monitorsIn (int scene, const MonitorState& now, int selected) const noexcept;   // as launching `scene` leaves them
    std::atomic<uint32_t> resetsPosted { 0 }, resetsApplied { 0 };   // ResetAll: the active scene is 0 once it was applied
    // A launch that closes a take leaves the last of it still to arrive (the record latency). Where
    // both scenes play the same instrument, the track goes on sounding as the scene it leaves until
    // that is in the loop, then it takes the new scene's settings (settleSceneSounds).
    std::array<int, kMaxTracks> soundScene {};                      // the scene a track sounds as: activeScene, but for that
    std::array<std::atomic<bool>, kMaxTracks> soundWaits {};        // ... and it has the active scene's settings still to take
    bool soundWaitsFor (int track) const noexcept                   // message thread: they are in the scene's cell only
    {
        return soundWaits[(size_t) track].load() && resetsPosted.load() == resetsApplied.load();
    }
    bool closesTakeOutside (int track, int scene) const noexcept;
    void loadTrackState (int track, int scene, bool wasRunning) noexcept;
    void settleSceneSounds (bool blockStart, bool wasRunning) noexcept;
    static SceneValues storedValues (const SceneCell&) noexcept;
    static void storeValues (SceneCell&, const SceneValues&) noexcept;
    void setPart (int track, ScenePart&, std::shared_ptr<InputProcessor>);
    void storeSceneState (int scene) noexcept;   // audio thread
    void loadSceneState (int scene) noexcept;    // audio thread
    void takeSceneProcessors (int track, bool wasRunning) noexcept;   // audio thread: the active scene's, from this sample
    void takeInstrument (int track, Instrument* now, bool wasRunning) noexcept;
    void takePlaybackFx (int track, bool wasRunning) noexcept;
    void takeTrackFx (int track, bool wasRunning) noexcept;
    std::array<std::atomic<const InputProcessor*>, kMaxTracks> playbackPublished {};   // a scene's playback stack fading out after it
    ChainSlot inputChain, inputInserts;              // the looper's one pedalboard (docs/INPUT-FX.md)
    std::array<ChainSlot, kMaxTracks> trackChains {};   // instrument tracks: their own FX
    std::array<ChainSlot, kMaxTracks> replayChains {};
    std::array<ChainSlot, kMaxTracks> playbackFx {};   // (this, instrumentSlots, trackInserts, replayInserts: only `active`; sceneCells holds them)
    std::array<Ramp, kMaxTracks> playbackFxMix {};

    // ---- frozen replay (EngineFreeze.cpp)
    /** One loop rendered through a copy of its replay rack: left/right indexed like the clip. */
    struct FrozenLoop
    {
        const ClipBuffer* audio = nullptr;
        uint64_t gen = 0;
        int64_t length = 0;
        int scene = -1;
        float gain = 1.0f;
        uint32_t fxVersion = 0;
        double bpm = 0.0, rate = 0.0;
        std::vector<float> left, right;
        size_t bytes() const noexcept { return (left.capacity() + right.capacity()) * sizeof (float); }
    };
    /** Audio -> message thread: the key of a loop to freeze (and the rack state it plays). */
    struct FreezeRequest
    {
        int track = -1, scene = -1;
        const ClipBuffer* audio = nullptr;
        uint64_t gen = 0;
        int64_t length = 0;
        float gain = 1.0f;
        uint32_t fxVersion = 0;
        double bpm = 0.0, rate = 0.0;
        bool automated = false;
        FxState state;
    };
    struct FreezeJob
    {
        FreezeRequest request;
        int channels = 1;
        std::vector<float> dryLeft, dryRight;
        std::vector<FxAutomationPoint> points;
        FxInserts* inserts = nullptr;   // renderPrint only: plugins of its own, never the engine's
    };
    struct TrackFreeze
    {
        std::atomic<FrozenLoop*> ready { nullptr };   // rendered, not yet taken by the audio thread
        std::atomic<bool> frozen { false };
        // audio thread
        FrozenLoop* active = nullptr;
        FrozenLoop* next = nullptr;
        const ClipBuffer* audio = nullptr;
        uint64_t gen = 0;
        int64_t length = 0;
        int scene = -1;
        float gain = 0.0f;
        double bpm = 0.0;
        bool automated = false;
        FxState state;
        uint32_t fxVersion = 0;
        int64_t changedAt = 0;
        bool requested = false;
        bool liveStale = false;
        float mix = 0.0f;   // 0 = live replay rack, 1 = frozen render
    };
    class FreezeWorker;
    bool renderFrozenReplay (int track, int scene, int playingCount, const FxAutomation* motion,
                             float* left, float* right, int numSamples) noexcept;
    void dropFreeze (int track) noexcept;
    bool retireFrozen (FrozenLoop*&) noexcept;
    bool frozenMatches (const FrozenLoop&, const TrackFreeze&) const noexcept;
    void serviceFreeze();
    void publishFrozen (int track, FrozenLoop*);
    static FrozenLoop* renderFreeze (MixerFxPlayback& rack, const FreezeJob& job, double preRollSeconds);
    static FrozenLoop* renderFreezeChecked (MixerFxPlayback& rack, const FreezeJob& job, double preRollSeconds,
                                            const juce::Thread* thread);
    void deleteFrozen (FrozenLoop*);
    void freeAllFrozen();
    std::array<TrackFreeze, kMaxTracks> freezes {};
    SpscFifo<FreezeRequest, 64> freezeRequests;   // audio -> message
    SpscFifo<FrozenLoop*, 256> frozenGarbage;     // audio -> message
    std::array<std::unique_ptr<FreezeRequest>, kMaxTracks> pendingFreeze {};   // message thread
    std::array<FreezeRequest, kMaxTracks> lastFreezeDispatch {};
    int freezeCursor = 0;
    std::unique_ptr<MixerFxPlayback> freezeRack;  // owned by the worker while it renders
    double freezeRackRate = 0.0;
    size_t freezeRackStateFloats = 0;
    struct FreezeWorkerDeleter { void operator() (FreezeWorker*) const noexcept; };   // EngineFreeze.cpp
    std::unique_ptr<FreezeWorker, FreezeWorkerDeleter> freezeWorker;
    std::atomic<size_t> frozenByteCount { 0 };
    std::atomic<uint32_t> freezeRenders { 0 };
    std::array<ChainSlot, kMixerBusCount> busChains {};
    std::array<ChainSlot, kMixerOutputCount> outputChains {};
    std::array<ChainSlot, kMaxTracks> instrumentSlots {};
    std::array<ChainSlot, kMaxSongTracks> songInstruments {};
    std::array<ChainSlot, kMaxTracks> trackInserts {}, replayInserts {};
    std::array<ChainSlot, kMixerBusCount> busInserts {};
    std::array<ChainSlot, kMixerOutputCount> outputInserts {};
    static FxInserts* activeInserts (const ChainSlot& slot) noexcept { return static_cast<FxInserts*> (slot.active); }
    static void runFx (InputProcessor* chain, FxInserts* inserts, float* const* channels, int numChannels, int numSamples) noexcept;
    bool togglePluginSwitch (int bankSlot, Action source) noexcept;
    std::array<std::atomic<uint32_t>, kMaxTracks> trackMidiInputs {};
    Instrument* liveInstrument (int track) const noexcept
    {
        return static_cast<Instrument*> (instrumentSlots[(size_t) track].active);
    }
    int64_t recordLatencyFor (int track) const noexcept;
    /** How long a note takes from the instrument to what the track monitors and records: the
        instrument's latency, and its live FX chain's and plugins' while they are on. */
    int soundLatencyFor (int track) const noexcept;
    int trackOfSlot (const Slot& c) const noexcept;

    /** The engine side of KeyboardHub (audio thread). */
    struct KeysHost final : KeyboardHost
    {
        explicit KeysHost (Engine& owner) : e (owner) {}
        int numTracks() const noexcept override;
        int selectedTrack() const noexcept override;
        Instrument* instrument (int track) const noexcept override;
        uint32_t trackMidiInput (int track) const noexcept override;
        float getValue (KeyTarget, int param) const noexcept override;
        void setValue (KeyTarget, int param, float value01) noexcept override;
        void action (Action) noexcept override;
        void trackButton (int track, bool down) noexcept override { e.trackButton (track, down); }
        bool requestPadsTrack() noexcept override;
        bool songPerformance (const uint8_t*, int size, bool pad) noexcept override;
        void delivered (int track, const uint8_t* data, int size) noexcept override { e.captureLoopMidi (track, data, size); }
        void boardMidi (const uint8_t* data, int size) noexcept override;
        Engine& e;
    };
    bool padsFullNoticed = false;   // audio thread: "all tracks in use" was posted for the pads
    KeyboardHub keyboard;
    KeysHost keysHost { *this };
    struct RetiredChain { std::shared_ptr<InputProcessor> chain; uint32_t afterBlock; };
    std::vector<RetiredChain> retiredChains;

    // per-block pointers and scratch (fixed size: no allocation)
    juce::MidiBuffer emptyMidi;
    const float* const* curIn = nullptr;
    float* const* curOut = nullptr;
    int curNumIn = 0, curNumOut = 0;
    std::array<int, kMaxDeviceChannels> inMap {};
    std::array<int, kMaxDeviceChannels> outMap {};
    using StereoBuffer = std::array<std::array<float, kChunk>, 2>;
    StereoBuffer scratchIn {}, scratchLive {}, scratchBus {}, scratchInstrument {}, scratchFading {}, scratchFaded {};
    StereoBuffer scratchGone {};   // an instrument taken out, fading out through its FX
    StereoBuffer scratchPlayback {};   // the loop alone, before the instrument replay rack
    StereoBuffer scratchReplayDry {};   // a loop's dry sound while the replay rack fades in or out
    std::array<float, kChunk> scratchFxMix {};   // liveFxMix / replayFxMix a sample, while they fade
    StereoBuffer scratchBoard {};   // the input chain's output: what board tracks monitor and record
    std::array<int64_t, kChunk> scratchReplayPhase {};
    std::array<StereoBuffer, kMixerBusCount> groupBuffers {};
    std::array<bool, kMixerBusCount> groupHasSignal {};
    std::array<float, kChunk> scratchSendLeft {}, scratchSendRight {}, scratchMissingOutput {};
    std::array<float, kChunk> scratchStreamLeft {}, scratchStreamRight {};
    Smoothed streamSm { 0.0f };
    int streamDestination = -1;   // the pair the copy went to last chunk (a new one fades in)
    bool streamCaptured = false;
    std::array<float, kChunk> scratchFeedback {}, scratchMaster {}, scratchMonitor {}, scratchPedal {};
    std::array<float, kChunk> scratchGateKey {};   // the board input's level before the volume pedal (amp gate key)
    std::array<float, kChunk> scratchDuck {};      // the dip around a change of the board path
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
    StereoPeaks streamPeaks {};

    /** The tail every strip shares: peaks, output pair / bus, send. b0 / b1 hold the strip's final signal. */
    void routeStrip (const TrackParams&, int bus, int channel, Smoothed& sendGain, StereoPeaks& peak,
                     float* b0, float* b1, int offset, int numSamples) noexcept;

    // ---- SONG tracks
    std::atomic<int> numSongTracksValue { 0 };
    bool songSoloActive = false;   // audio thread: a running song strip is soloed
    std::atomic<uint8_t> appModeValue { (uint8_t) AppMode::Loop };
    std::atomic<int> selectedSongTrackValue { 0 };
    std::atomic<uint32_t> songArmMaskValue { 0 };
    std::array<TrackParams, kMaxSongTracks> songTracks {};
    std::array<ChainSlot, kMaxSongTracks> songMonitorChains {}, songPlaybackChains {};
    struct SongStrip
    {
        Smoothed panL, panR, trim, send;
        Ramp mute, monL, monR;
        int64_t tailLeft = 0;      // samples the playback chain keeps running after the last item sounded
        StereoPeaks inputPeak, peak;
    };
    std::array<SongStrip, kMaxSongTracks> songStrips {};

    // ---- song recorder: queues (audio <-> message thread)
    static constexpr int kSongFreeTarget = 6;       // chunks kept free while a take may run
    static constexpr int kSongMaxChunks = 12;
    static constexpr int kSongLiveBins = 4096;
    SpscFifo<SongRecChunk*, 32> songRecFree;        // message -> audio: empty chunks
    SpscFifo<SongRecMsg, 64> songRecMsgs;           // audio -> message: start / filled chunks / end
    SpscFifo<SongPadEvent, 32> songPadEvents;       // audio -> message: board A-D presses in Song mode
    std::array<std::array<std::atomic<float>, kSongLiveBins>, kMaxSongTracks> songRecLiveBins {};
    std::atomic<int64_t> songRecLiveCount { 0 };    // bins completed in the running take
    std::atomic<bool> songRecActive { false }, songRecRequested { false };
    std::atomic<uint32_t> songRecMask { 0 };   // one immutable group from request through delivery
    uint64_t songRecEpoch = 0;                // invalidate queued commands on device restart
    std::atomic<int64_t> songRecStartStatus { 0 }, songRecLengthStatus { 0 };
    std::atomic<int64_t> songRecLoopFirstStatus { 0 }, songRecLoopLastStatus { 0 };
    // audio thread
    struct SongRecAudio
    {
        enum class State : uint8_t { Idle, Armed, Recording } state = State::Idle;
        uint32_t mask = 0, stereoMask = 0;
        // captured: samples written = the take's continuous timeline (it keeps running across
        // loop wraps); stopAt: the timeline sample of the punch-out
        int64_t start = 0, expected = 0, captured = 0, stopAt = 0;
        // the loop region the take records passes over, frozen at punch-in (first == last: none)
        SongPlayer::LoopRange loop;
        bool wrapped = false;   // the playhead has wrapped at least once
        std::array<int64_t, kMaxSongTracks> latency {};
        int64_t longestLatency = 0;
        int64_t length() const noexcept { return std::max<int64_t> (0, captured - longestLatency); }
        bool stopRequested = false, stopPending = false;
        SongRecChunk* chunk = nullptr;
        int fill = 0;
        std::array<float, kMaxSongTracks> binPeak {};
    };
    SongRecAudio songRec;
    std::array<StereoBuffer, kMaxSongTracks> songRecInputs {};
    // loops that play while a take runs (audio thread: the audible flags; message thread: the spans)
    static constexpr int kSongLoopEvents = 1024;
    SpscFifo<SongLoopEvent, kSongLoopEvents> songLoopEvents;   // audio -> message
    // MIDI of instrument takes (MidiCaptureEvent): audio -> message
    SpscFifo<MidiCaptureEvent, 4096> midiCapture;
    std::atomic<uint32_t> midiCaptureDropped { 0 };
    uint32_t midiTagCounter = 0;          // audio thread
    uint32_t songRecSerial = 0;           // audio thread: the take being recorded
    void pushMidiCapture (const MidiCaptureEvent&) noexcept;
    void captureLoopMidi (int track, const uint8_t* data, int size) noexcept;
    /** Tells the model what a take or an overdub of `track` records in this chunk that its notes do not
        hold. `x0` / `x1`: what is recorded; `instrument`: the track plays one now. */
    void findMidiGaps (int track, const float* x0, const float* x1, int n, bool instrument) noexcept;
    void pushMidiGap (int track, int scene, uint32_t tag, int layer, uint8_t gaps) noexcept;
    /** The take or layer a note-on was kept in (tag 0: in none). */
    struct NoteHome { uint32_t tag = 0; int layer = 0; };
    // the track's last note-on, and the last one before those of the same take or layer
    std::array<std::array<NoteHome, 2>, kMaxTracks> lastNotes {};
    // samples since the track's instrument was last above silence
    std::array<int64_t, kMaxTracks> soundQuiet = [] { std::array<int64_t, kMaxTracks> a {}; a.fill (int64_t (1) << 40); return a; }();
    int64_t quietWait (int track) const noexcept;
    void captureSongMidi (int st, const uint8_t* data, int size) noexcept;
    // the controllers each instrument was last sent (a take records those held at its start)
    std::array<MidiControllerState, kMaxTracks> loopControllers;
    std::array<MidiControllerState, kMaxSongTracks> songControllers;
    std::array<uint32_t, kMaxSongTracks> songControllersSent {};   // songRecSerial whose start state went out
    struct SongCaptureAudio
    {
        bool active = false, dropped = false;
        std::array<std::array<bool, kMaxScenes>, kMaxTracks> on {};
    };
    SongCaptureAudio songCap;
    // message thread
    struct SongRecMessageSide
    {
        int chunkSamples = 0, binSamples = 0;
        std::vector<std::unique_ptr<SongRecChunk>> store;   // every chunk ever made
        std::vector<SongRecChunk*> spare;                   // owned here, not in flight
        bool active = false;
        uint32_t stereoMask = 0;
        int64_t start = 0;
        int64_t loopFirst = 0, loopLast = 0;   // the running take's loop region (equal: none)
        struct Lane
        {
            int64_t skip = 0;  // input latency still to trim from the head
            std::array<std::vector<float>, 2> data;
            std::vector<float> peaks;
        };
        std::array<Lane, kMaxSongTracks> lanes;
        int64_t liveHave = 0;
        std::vector<SongRecording> finished;                // oldest first
        std::vector<SongLoopSpan> loops;                    // spans of the running take (open ones end at -1)
        uint32_t serial = 0;                                // the running take's MIDI serial
    };
    SongRecMessageSide songRecMsg;
    void songRecTopUp();
    void songRecDrainLiveBins();
    void finishSongRecording (const SongRecMsg&);

    // ---- status
    std::array<std::array<SlotStatus, kMaxScenes>, kMaxTracks> status {};
    TransportStatus transportStatus;

    // ---- queues
    SpscFifo<Command, 1024> commands;
    bool installed = false;           // message thread: installClip, and when last (installsApplied)
    uint32_t lastInstallBlock = 0;
    SpscFifo<Retired, 1024> garbage;            // audio -> message: retired buffers, block-stamped
    SpscFifo<UndoRequest, 256> undoRequests;    // audio -> message: partial-layer undo/redo
    SpscFifo<WrapRequest, 256> wrapRequests;    // audio -> message: fold an overshoot into the clip start
    SpscFifo<Learned, 64> learnedFifo;
    SpscFifo<UiRequest, 64> uiRequests;          // audio -> message: preset recall, duplicate track
    MidiInputQueue midiQueue;
    MidiMapping midiMapping;
    FbvPerformance fbvPerformance;
    PitchTap pitchTap;

    // message-thread side of the queues
    std::vector<Retired> pendingFree;
    std::vector<UndoRequest> pendingUndo;
    std::vector<WrapRequest> pendingWrap;

    // record pool: filled by the message thread or the pool thread (null entries only),
    // the audio thread takes via exchange
    static constexpr int kPoolMax = 2 * kMaxTracks + 4;
    std::array<std::atomic<ClipBuffer*>, kPoolMax> pool {};
    std::atomic<bool> poolAllocFailed { false };
    class PoolThread;
    std::unique_ptr<PoolThread> poolThread;

    // message-thread bookkeeping for compaction
    std::array<std::array<ClipBuffer*, kMaxScenes>, kMaxTracks> compactRequested {};
    std::array<std::array<uint64_t, kMaxScenes>, kMaxTracks> widenRequested {};   // the gen it was asked for at
    uint32_t lastCompactBlock = 0;

    JUCE_DECLARE_NON_COPYABLE (Engine)
};
} // namespace lm
