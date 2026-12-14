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
    /** Soft-limit the hardware outputs above -1 dBFS (the sum of unity loops can go over).
        Sample-exact tests that write counters through the outputs turn it off. */
    bool outputLimiter = true;
    /** Leave room for several summed loops before the hardware output limiter. */
    float outputHeadroomDb = -4.5f;
    /** Restore the live monitor to unity after the output trim. Three independent loops
        add about 4.8 dB of power. This lift never changes what is recorded. */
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
    /** The instrument slot's On switch: off, the track's instrument still takes its notes
        (no hung voices when it comes back) but renders silence. No effect on an audio track. */
    std::atomic<bool> instrumentOn { true };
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
    /** The pedalboard's live input track (Engine::liveInputTrack): the track every preset,
        effect switch and pedal move of the board lands on. Not always the selected track: an
        instrument track is never it while an audio-input track exists. */
    std::atomic<int> liveTrack { 0 };
    /** liveTrack and the tracks the engine judged instrument tracks in the same block, in one
        word so the message thread never mixes two blocks' judgments (BoardController): bits
        0-15 one per track (set: it plays an instrument), bits 16-23 the live input track,
        bits 24-31 the selected track (the live track follows a selection only when they match). */
    std::atomic<uint32_t> liveInput { 0 };
    static constexpr int liveTrackOf (uint32_t word) noexcept { return (int) ((word >> 16) & 0xffu); }
    static constexpr int selectedTrackOf (uint32_t word) noexcept { return (int) ((word >> 24) & 0xffu); }
    static constexpr bool playsInstrument (uint32_t word, int track) noexcept
    {
        return track >= 0 && track < kMaxTracks && ((word >> track) & 1u) != 0;
    }
    static constexpr uint32_t packLiveInput (int track, int selected, uint32_t instruments) noexcept
    {
        return (((uint32_t) selected & 0xffu) << 24) | (((uint32_t) track & 0xffu) << 16) | (instruments & 0xffffu);
    }
    static_assert (kMaxTracks <= 16, "liveInput holds one instrument bit per track in 16 bits");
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

    // free mode: every scene has its own loop length (0 = free: the first loop sets it)
    std::array<std::atomic<int64_t>, kMaxScenes> sceneLength {};
    std::array<std::atomic<double>, kMaxScenes> sceneBpm {};
    std::atomic<int> activeScene { 0 };             // the scene the transport / click follow
    std::atomic<int> boardBank { 0 };               // FBV bank (see Engine::kEffectsBank)
    std::atomic<float> inputPedalGain { 1.0f };     // volume pedal on the live input (target)
    std::atomic<bool> wahLatched { false };         // bank 4 DELAY: wah on without the toe switch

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
        // The callback is quiescent. Return its last partial chunk even if
        // the device stays disconnected and prepare() never follows.
        if (songRec.state != SongRecAudio::State::Idle)
        {
            songPlayer.stop();
            endSongRecord (SongRecordEnd::TransportStopped);
        }
    }
    double getSampleRate() const noexcept { return sampleRateAtomic.load(); }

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

    /** User plugins (src/plugins). A track has two insert sets with the same plugins (two
        instances each): `live` runs at its insert points in the monitor path, `replay` in
        loop playback. The replay set's latency is added to the track's record compensation
        (the dry take is written that much earlier), so loops played through a latent plugin
        stay sample-aligned. Same prepare / swap / release rules as setTrackChain. */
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
        message thread recalls preset `instance` (0..3) of the preset page on the live track. */
    static constexpr int kPresetSwitchEffect = -5;

    /** Copy `numChannels` x `length` samples into a new clip on (track, scene).
        `exactLength` is the loop period when it is not a whole number of samples (tempo
        mode); 0 = length. The engine refuses to replace a slot that is capturing. */
    bool installClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                      double exactLength = 0.0, int layerCount = 1, const FxAutomation* automation = nullptr,
                      bool legacyPrintedFx = false, uint32_t stackTag = 0);
    /** Replace the audio of the playing or stopped clip on (track, scene) with `length` samples of the
        same length, in place: it keeps its state and phase and crossfades into the new audio over
        10 ms (the loop-region fade). False when the slot holds no such clip or the queue is full; the
        audio thread also refuses it (dropping the new audio) when the clip changed meanwhile. */
    bool fadeSwapClip (int track, int scene, const float* const* data, int numChannels, int64_t length,
                       uint32_t stackTag);
    bool copyClip (int srcTrack, int srcScene, int dstTrack, int dstScene);
    bool moveClip (int srcTrack, int srcScene, int dstTrack, int dstScene);
    /** Copies the clip to the next empty scene on the same track. Returns the scene or -1. */
    int duplicateClip (int track, int scene);
    bool doubleClipLength (int track, int scene);
    /** Read the published clip fields of a slot without tearing (retries across a publish). */
    bool readClip (int track, int scene, ClipSnapshot& out) const noexcept;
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
    /** Loop: the live LOOPER track monitors the input. Song: selected and armed strips
        with MON on monitor their inputs. The LOOPER live monitor is off. Any thread. */
    void setAppMode (AppMode m) noexcept                      { appModeValue.store ((uint8_t) m); }
    AppMode appMode() const noexcept                          { return (AppMode) appModeValue.load(); }
    void setSelectedSongTrack (int st) noexcept               { selectedSongTrackValue.store (std::clamp (st, 0, kMaxSongTracks - 1)); }
    int selectedSongTrack() const noexcept                    { return selectedSongTrackValue.load(); }
    /** Armed strips for monitoring. The mask passed at punch-in is frozen separately. */
    void setSongArmMask (uint32_t mask) noexcept              { songArmMaskValue.store (mask); }
    uint32_t songArmMask() const noexcept                     { return songArmMaskValue.load(); }
    /** Current Song performance destinations. A pedal punch can override the armed set. */
    uint32_t songPerformanceMask() const noexcept
    {
        if (songRecRequested.load())
            return songRecMask.load();
        const auto arms = songArmMask();
        return arms != 0 ? arms : songTrackBit (selectedSongTrack());
    }

    /** Punch in on song track `st` at the song position (the song transport starts if stopped).
        False (nothing happens) when a take is already running or requested, or `st` is not a
        running strip. The take's start is the song position at the first block after the
        command; input arriving at position P is placed at P minus the input + output latency
        and the calibration, exactly like LOOPER recording. Message thread. */
    bool startSongRecord (int st);
    /** One punch for all set bits (bit 0 = track 0). Reject empty masks or any missing
        strip without starting a partial group. Message thread. */
    bool startSongRecordMask (uint32_t mask);
    /** Punch out at the song position (the take keeps capturing for the latency, then ends).
        Message thread. */
    void stopSongRecord();
    /** Housekeeping for the recorder (also called by service()): tops up the free chunks,
        collects filled ones into the growing take, and delivers finished takes. Message thread. */
    void serviceSongRecorder();
    /** A finished take, oldest first (false: none). Message thread. A take that ended on its own
        (transport stop, locate, starvation) arrives here too; `end` says how. */
    bool pollSongRecording (SongRecording& out);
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
        audio track among the first `count` on the same input, else the lowest such; -1: none. Ask
        before `track` changes (its input and instrument decide which tracks share it). */
    int monitorSuccessor (int track, int count, int preferred = -1) const noexcept;
    void setSongTrackInput (int songTrack, int channel, bool stereo) noexcept;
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
        RecallPreset1-4 and Prev/NextPresetBank (track = the live input track, liveInputTrack():
        the one whose FX you hear on the input and record through), AddTrack (track = the new
        live track; instance 1 when an empty track switch added it and it records) and
        DuplicateTrack (track = the selected track). */
    struct UiRequest
    {
        Action action = Action::Count;
        int track = 0;
        int scene = 0;
        int bank = 0;        // the board bank the press happened in
        int effect = -1;     // FxType to insert on the track (it was missing), or -1
        int instance = 0;    // which instance of `effect` (Drive 1 = 0, Drive 2 = 1)
        bool done = false;   // the engine already toggled it (status message only)
        bool bypassed = false; // insert it bypassed (TAP: set the delay time only)
        float value = -1.0f;   // first parameter for the insert (wah position, delay ms); < 0 = default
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
        the silent start of a late take (crossfaded into the take over kWrapSeamFadeSeconds, or
        faded out over kTailFadeSeconds where it ends inside the silence), and where the start
        already holds the take it only crossfades across the loop seam (kWrapBoundaryFadeSeconds). */
    static constexpr double kTailFadeSeconds = 0.003;
    static constexpr double kWrapSeamFadeSeconds = 0.005;
    static constexpr double kWrapBoundaryFadeSeconds = 0.010;

    /** Instrument tracks never end a sound on a jump. A loop that starts, stops or changes under
        the playhead (play, stop, a scene switch, undo, clear, a removed track) crossfades over
        kLoopDeclickSeconds, and so does the instrument slot's On switch; a take and an overdub fade
        in over it; a replaced or removed instrument fades out over kInstrumentFadeSeconds. */
    static constexpr double kLoopDeclickSeconds = 0.005;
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
        switches on the live track (bankEffect), 4+ = the remaining presets, four per bank.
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
        running in phase) or OVERDUB (the 1.1.0 cycle). HOLD BANK DOWN in LOOPER
        (Action::TogglePressMode) and the screen switch flip it; the message thread restores and
        saves it. Any thread. */
    PressMode pressMode() const noexcept { return (PressMode) pressModeState.load (std::memory_order_relaxed); }
    void setPressMode (PressMode value) noexcept { pressModeState.store ((uint8_t) value, std::memory_order_relaxed); }
    /** When a press's mute / unmute lands (settings). Any thread. */
    MuteTiming muteTiming() const noexcept { return (MuteTiming) muteTimingState.load (std::memory_order_relaxed); }
    void setMuteTiming (MuteTiming value) noexcept { muteTimingState.store ((uint8_t) value, std::memory_order_relaxed); }
    SceneSwitch sceneSwitch() const noexcept { return (SceneSwitch) sceneSwitchState.load (std::memory_order_relaxed); }
    void setSceneSwitch (SceneSwitch value) noexcept { sceneSwitchState.store ((uint8_t) value, std::memory_order_relaxed); }
    /** A track's mute (TrackParams::mute: the mixer's M, the track header, a press) fades the
        track's loops over this long; the loops keep running in phase. */
    static constexpr double kMuteFadeSeconds = 0.010;
    static constexpr double kSongTailSeconds = 4.0;   // a song strip's chain keeps running this long after its last item

    /** The volume pedal's current gain on the live input (target, before smoothing). */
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
        bool dubSmooth = false;       // the overdub continues a tail: no fade-in
        int64_t tailFrom = 0, tailEnd = 0, tailLatency = 0;
        int64_t tailNotesFrom = 0;    // a note-on at or after this position is a new note
        int64_t tailWritten = 0, tailMax = 0, tailQuiet = 0;
        uint32_t tailNotes = 0;
        const void* tailInstrument = nullptr;
        bool tailOpen() const noexcept { return tailEnd > tailFrom; }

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
        bool additive = false;
    };

    // command / action handling (audio thread)
    void handleCommand (const Command& c) noexcept;
    void handleMidi (const uint8_t* data, int size) noexcept;
    void fireFbvHolds() noexcept;
    void trackButton (int track, bool down) noexcept;
    template <class Press> void watchTrackPress (int track, Press press) noexcept;
    struct TrackButtonHold { int64_t at = kForever; int scene = 0; bool song = false; };
    std::array<TrackButtonHold, kNumDirectCycleTracks> trackButtons {};
    int monitoredTrack() const noexcept;
    /** The pedalboard's live input track: one rule for every board action (presets, effect and
        plugin switches, TAP delay, the wah / whammy pedal, the tuner) and for the screen's
        "LIVE: Track N" (TransportStatus::liveTrack, BoardController::liveTrack):
          1. the selected track, when it records an audio input (no instrument in its slot);
          2. else (an instrument track is selected) an audio track that monitors its input: the
             one that was live last when it is among them, else the lowest;
          3. else (no audio track monitors) the audio track that was live last, else the lowest
             audio track;
          4. else (no audio track at all) the selected instrument track: the board then works
             on that track's own FX, as it always did.
        Loop and mixer actions (record / stop / undo, the track fader, the volume pedal's
        swell of the selected track) are not board-FX actions: they stay on the selected track. Always a valid track index. Audio thread. */
    int liveInputTrack() const noexcept;
    const float* trackInput (int track) const noexcept;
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
    void finishStop() noexcept;
    void closeCaptureWindows() noexcept;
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
    void armTail (Slot& c, int t, int64_t from, int64_t tailLatency, bool layer) noexcept;
    void decideTail (Slot& c, int t, int s, const Instrument* instrument) noexcept;
    void endTail (Slot& c, int64_t at, bool fade) noexcept;
    void pushTail (int t, const Slot& c, int64_t index, float l, float r) noexcept;
    bool trackFading (int t) const noexcept;
    void halve (Slot& c) noexcept;
    void install (const Command& c) noexcept;
    void swapBuffers (const Command& c) noexcept;
    void fadeSwap (const Command& c) noexcept;
    void resetAll() noexcept;
    void tapTempo() noexcept;
    void setTempo (double requestedBpm) noexcept;
    void setMasterFromClip (const Slot& c) noexcept;
    // free mode: per-scene loops
    double snapUnitFor (int scene) const noexcept;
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
    // board
    MixerFxStack* liveStack (int track) const noexcept;
    void stepBoardBank (int step) noexcept;
    void cycleTrack (int t) noexcept;
    void addTrack() noexcept;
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
    void captureStream (int offset, int numSamples) noexcept;
    void mixStream (int offset, int numSamples) noexcept;
    void publishMixerMeters (int numSamples) noexcept;
    void computeMonitorOwners() noexcept;
    bool sharesMonitorInput (int a, int b) const noexcept;
    bool songSharesMonitorInput (int a, int b) const noexcept;
    void serviceMonitorRule() noexcept;
    int monitorSeenTrack = -1, monitorSeenSongTrack = -1;   // message thread
    bool metronomeFollowsRecording() const noexcept;
    void publishWaveforms() noexcept;
    int waveformCursor = 0;
    void renderMetronome (int offset, int numSamples) noexcept;
    void publish() noexcept;

    // message thread helpers
    void serviceRetired();
    void serviceUndo();
    void serviceWrap();
    void serviceCompaction();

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
    int wahTrack = -1;              // the track whose wah the pedal engaged
    int64_t pedalModeClock = -1;    // when a pedal CC last switched VOL/WAH
    int64_t lastDelayTapClock = -1;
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
    int keyboardBuffer = 0;
    int numTracks = kDefaultTrackCount, numScenes = kDefaultSceneCount;
    int selTrack = 0, selScene = 0;
    int audioLiveTrack = -1;   // the audio-input track that was selected last (liveInputTrack); -1: none yet
    /** The tracks that play an instrument, one bit per track: the one judgment liveInputTrack,
        audioLiveTrack and the board (TransportStatus::liveInput) use in a block. Taken with the
        block's chain snapshot, then once more after the block's commands (judgeInstrumentTracks). */
    uint32_t instrumentTracks = 0;
    void judgeInstrumentTracks (bool afterCommands) noexcept;
    bool isInstrumentTrack (int track) const noexcept
    {
        return track >= 0 && track < kMaxTracks && ((instrumentTracks >> track) & 1u) != 0;
    }
    ExpressionTarget exprTarget = ExpressionTarget::TrackVolume;

    std::atomic<float> masterVolumeTarget { 1.0f };
    std::atomic<float> feedbackTarget { 1.0f };
    std::atomic<float> metronomeLevelTarget { 0.5f };
    std::atomic<float> inputMonitorTarget { 1.0f };
    Smoothed masterSm, feedbackSm, metroSm, inputMonitorSm;
    Smoothed metroAccentSm, metroDivisionSm;
    std::array<Smoothed, kMetronomeRouteCount> metroRouteSm;
    std::array<Smoothed, kMaxTracks> panLSm {}, panRSm {};
    std::array<Smoothed, kMaxTracks> instLSm {}, instRSm {};   // a monitored instrument's track fader and pan
    std::array<Smoothed, kMaxTracks> inputTrimSm {}, sendSm {};
    std::array<Smoothed, kMixerBusCount> busGainSm {};
    std::array<Smoothed, kMixerOutputCount> outputGainSm {};
    std::array<Ramp, kMaxTracks> monLSm {}, monRSm {};   // monitor owner crossfade per bus side

    // click-free loop edges on instrument tracks (kLoopDeclickSeconds)
    struct LoopTrace   // what a slot played last block: where it would continue
    {
        const ClipBuffer* audio = nullptr;
        int channels = 1;
        int64_t length = 0, next = 0;
        float gain = 0.0f, fadeIn = 1.0f;
        bool declick = false;
    };
    std::array<std::array<LoopTrace, kMaxScenes>, kMaxTracks> loopTraces {};
    struct LoopTail    // a loop that stopped or jumped, fading out where it would have continued
    {
        const ClipBuffer* audio = nullptr;
        int channels = 1, scene = -1, left = 0;
        int64_t length = 0, index = 0;
        float gain = 0.0f;
    };
    static constexpr int kLoopTails = 4;
    std::array<std::array<LoopTail, kLoopTails>, kMaxTracks> loopTails {};
    std::array<Ramp, kMaxTracks> loopEnvelope {};          // the loop bus after the replay rack
    std::array<bool, kMaxTracks> loopFading {};             // keeps the frozen replay out of a fade
    int declickSamples = 240;
    float declickStep = 1.0f / 240.0f;
    // instruments: a replaced one fades out, the On switch ramps, note-ons are timed
    std::array<Instrument*, kMaxTracks> seenInstrument {}, fadingInstrument {};
    std::array<std::atomic<const InputProcessor*>, kMaxTracks> fadingPublished {};   // not freed while set
    std::array<int, kMaxTracks> instrumentFadeLeft {};
    int instrumentFadeTotal = 480;
    std::array<Ramp, kMaxTracks> instrumentOnGain = [] { std::array<Ramp, kMaxTracks> a {}; for (auto& r : a) r.current = 1.0f; return a; }();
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
    std::atomic<uint8_t> sceneSwitchState { (uint8_t) SceneSwitch::LoopEnd };
    std::array<int64_t, kMaxTracks> muteAt = [] { std::array<int64_t, kMaxTracks> a {}; a.fill (-1); return a; }();   // transport position of a pending press mute, or -1
    std::array<bool, kMaxTracks> muteTo {};          // what it sets TrackParams::mute to
    std::array<int, kMaxTracks> muteScene {};        // a pending mute belongs to the scene that requested it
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
        bool playing = false;
        int replayScene = -1;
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
    std::array<ChainSlot, kMaxTracks> trackChains {};
    std::array<std::array<ChainSlot, kMaxScenes>, kMaxTracks> sceneTrackChains {};
    std::array<ChainSlot, kMaxTracks> replayChains {};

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
        void boardMidi (const uint8_t* data, int size) noexcept override;
        Engine& e;
    };
    bool padsFullNoticed = false;   // audio thread: "all tracks in use" was posted for the pads
    KeyboardHub keyboard;
    KeysHost keysHost { *this };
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
    StereoBuffer scratchIn {}, scratchLive {}, scratchBus {}, scratchInstrument {}, scratchFading {};
    std::array<int64_t, kChunk> scratchReplayPhase {};
    std::array<StereoBuffer, kMixerBusCount> groupBuffers {};
    std::array<bool, kMixerBusCount> groupHasSignal {};
    std::array<float, kChunk> scratchSendLeft {}, scratchSendRight {}, scratchMissingOutput {};
    std::array<float, kChunk> scratchStreamLeft {}, scratchStreamRight {};
    Smoothed streamSm { 0.0f };
    int streamDestination = -1;   // the pair the copy went to last chunk (a new one fades in)
    bool streamCaptured = false;
    std::array<float, kChunk> scratchFeedback {}, scratchMaster {}, scratchMonitor {}, scratchPedal {};
    std::array<float, kChunk> scratchGateKey {};   // a track's input level before the volume pedal (amp gate key)
    int pedalChannel = -1, pedalChannel2 = -1;   // input channels the volume pedal scales (this chunk)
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
    // audio thread
    struct SongRecAudio
    {
        enum class State : uint8_t { Idle, Armed, Recording } state = State::Idle;
        uint32_t mask = 0, stereoMask = 0;
        int64_t start = 0, expected = 0, captured = 0, stopAt = 0;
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
    uint32_t lastCompactBlock = 0;

    JUCE_DECLARE_NON_COPYABLE (Engine)
};
} // namespace lm
