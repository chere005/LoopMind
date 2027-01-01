#pragma once

#include "../engine/Engine.h"
#include "../engine/MixerFx.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <functional>
#include <optional>
#include <vector>

namespace lm
{
/** `Input`: the looper's one input chain (docs/INPUT-FX.md; index 0): the pedalboard on the
    board input, with its user plugins. `Track`: a LOOPER track; it has FX of its own (a chain
    and plugins) only while it plays an instrument. `SongTrack`: a SONG track's strip
    (docs/SONG-TRACKS.md): its chain and settings, no plugin inserts. */
enum class MixerStripKind { Track, Bus, Output, Master, SongTrack, Input };

/** A SONG track's settings (the engine's songTrackParams hold the live values). */
struct SongTrackSettings
{
    float volume = 1.0f, pan = 0.0f;
    bool mute = false, solo = false, monitor = true;
    int inputChannel = 0;
    bool stereoInput = false;
    float inputTrim = 1.0f;
    int outputChannel = 0, outputBus = kMixerHardware, sendBus = kMixerHardware;
    float sendLevel = 0.5f;

    static SongTrackSettings from (const TrackParams&);
    void apply (TrackParams&) const;
};

/** One SONG track: name, colour (a Palette::track index), its chain, and its settings as last
    captured (SongModel captures them before it changes the list; the engine holds the live ones). */
struct SongTrackInfo
{
    juce::String name;
    int colour = 0;
    FxStackConfig fx;
    SongTrackSettings settings;
    /** The scene whose loops this track captures while SONG records (-1: none; saved with the project). */
    int captureScene = -1;
    /** A built-in sound replaces the live audio input, leaving the route and existing takes intact. */
    int instrumentPreset = -1;
};

struct LoopStack;   // model/LoopStack.h
struct LoopMidi;    // model/MidiTakes.h

/** Names and other non-audio project data owned by the message thread. */
struct ProjectInfo
{
    ProjectInfo();
    /** Message thread: the strip's stack into the engine (edited in place when the engine's
        chain has the same layout, else swapped). A LOOPER track only has a chain in the engine
        while it plays an instrument: for an audio track this removes one that is left. */
    void applyFxStack (Engine&, MixerStripKind, int index) const;

    std::array<juce::String, kMaxTracks> trackNames;
    std::array<juce::String, kMaxScenes> sceneNames;
    std::array<std::array<juce::String, kMaxScenes>, kMaxTracks> clipNames;
    /** A loop stack per cell (null: a plain loop). The cell's clip is the stack's mix; LoopStacks::service
        keeps this in step with the engine (copies follow the clip, an edit of the audio flattens it). */
    std::array<std::array<std::shared_ptr<LoopStack>, kMaxScenes>, kMaxTracks> loopStacks;
    /** A grid move's source the engine has yet to clear (LoopStacks::dropLoop): it keeps its name
        until LoopStacks::service sees it cleared, and keeps it for good when the engine kept it
        (the move became a copy). `block`: TransportStatus::blocksProcessed when it was posted. Not saved. */
    struct PendingMove
    {
        int track = 0, scene = 0;
        uint32_t block = 0;
    };
    std::vector<PendingMove> pendingMoves;
    /** The MIDI of each cell's instrument take (null: none). MidiTakes::service keeps it bound to the
        engine's clip by ClipBuffer::midiTag; the project saves it beside the clip ("midi"). */
    std::array<std::array<std::shared_ptr<LoopMidi>, kMaxScenes>, kMaxTracks> loopMidi;
    /** Multitrack MIDI captured for takes not delivered yet (MidiTakes::drain). Not saved. */
    std::vector<Engine::MidiCaptureEvent> songMidiPending;
    /** Engine::midiCaptureDrops as MidiTakes::drain last saw it (unset: not yet). Not saved. */
    std::optional<uint32_t> midiDropsSeen;
    std::array<juce::String, kMixerBusCount> busNames;
    /** The looper's input chain (docs/INPUT-FX.md): the full track chain (MixerFx.h trackChain),
        fixed slots in a fixed order, switched on and off. The board's presets, switches, TAP
        and pedal act on it; every loop recorded from the board input is recorded through it. */
    FxStackConfig inputFx;
    /** Set by load: the project gave the input chain its sound (a version 2 project always; a
        version 1 project when it had an audio track). Unset, the app starts the chain from the
        saved default sound, else Clean (BoardController::loadStartupSound). */
    bool inputFxLoaded = false;
    /** What each instrument track plays through: heard and recorded. */
    std::array<FxStackConfig, kMaxTracks> trackFx;
    /** A Loops track's Playback FX: a stack its loops play through. Empty, or a stack that is all
        off: they play as recorded. */
    std::array<FxStackConfig, kMaxTracks> playbackFx;
    void setPlaybackFx (Engine&, int track, FxStackConfig);
    /** A Loops track's vocal chain (MixerFx.h vocalChain), heard and recorded while its VOX is on
        (TrackParams::vocalFx), in every scene where it is an audio track. Empty until VOX is first used. */
    std::array<FxStackConfig, kMaxTracks> vocalFx;
    /** Switch VOX, with the chain as it was last set (else the first VocalStyles entry). */
    void setVocalFx (Engine&, int track, bool on);
    /** VOX on with these settings. `style`: the VocalStyles name they came from (vocalStyle). */
    void setVocalStack (Engine&, int track, const FxStackConfig&, const juce::String& style = {});
    /** The VocalStyles name each vocal chain started as, for its reset ("" = not known). */
    std::array<juce::String, kMaxTracks> vocalStyle;
    /** The vocal chain as it was when its style was chosen, and the Vocoder on its own chord again. */
    void resetVocals (Engine&, int track);
    /** Message thread: take over what a keyboard's knobs turned on the live vocal chains. */
    void takeLiveVocals (const Engine&);
    std::array<FxStackConfig, kMixerBusCount> busFx;
    std::array<FxStackConfig, kMixerOutputCount> outputFx;
    /** Instrument tracks: the keyboard (MIDI device group) that plays the track; empty = all. */
    std::array<juce::String, kMaxTracks> trackMidiInputs;
    /** The MON an audio track had when it became an instrument track in place
        (InstrumentTracks::chooseSlot): "Back to an audio input" gives it back and never switches
        on a MON the player had off (a microphone beside the speakers). Unset: not known, or off
        only because another track held its input. Saved with the project (the track's optional
        "audioMonitor", only while it plays an instrument). */
    std::array<std::optional<bool>, kMaxTracks> audioMonitorBeforeInstrument;
    /** trackFx, playbackFx and trackMidiInputs above are the scene `viewScene`'s (the active one:
        SceneStates::follow). The other scenes' are here; their FX are Engine::sceneValues. */
    struct SceneTrack
    {
        FxStackConfig playbackFx;
        juce::String midiInput;
    };
    std::array<std::array<SceneTrack, kMaxScenes>, kMaxTracks> sceneTracks;
    int viewScene = 0;
    /** What a scene of the track had before a press that started a take changed its kind
        (SceneStates::pressChanged; the engine keeps the instrument). Not saved. */
    struct KeptState
    {
        int scene = 0;
        SceneTrack state;
        std::optional<bool> audioMonitor;
        bool monitor = true;
        juce::var plugins;   // only without the app's plugin rack
        // the track whose keyboard binding moved to this one with the press (-1: none)
        int boundTrack = -1;
        uint32_t boundInput = 0;
        juce::String boundName;
    };
    std::array<std::optional<KeptState>, kMaxTracks> keptStates;
    int firstTrack = 0;   // the first track slot a load put in use (the engine applies the slots a block later)
    juce::File folder;   // empty until saved / loaded
    bool saveAsCopy = false;   // keep prior-format projects usable by their original app

    /** The multitrack song (SONG view, SongModel): items with their audio. */
    std::vector<SongItem> songItems;
    int songNextId = 1;
    /** The SONG tracks (at most kMaxSongTracks); SongItem::track indexes this list. */
    std::vector<SongTrackInfo> songTracks;
    /** The Multitrack's Stems switch: each Save also writes the project's Stems folder, one WAV per
        lane, all the same length (ProjectExport::keepEqual). Saved as the root's "equalStems". */
    bool equalStems = false;
    /** Set by load (SongIO::load): the multitrack takes whose audio could not be read (missing,
        locked or cloud-only file, not audio...), each {"take": its saved entry, "items": the saved
        items that play it}, the take's length and the items' positions at the device's rate
        (SongModel::rescale follows a rate change). Their items are not drawn and cannot be
        selected; the open report says on which SONG track and where they are.
        SongModel::removeTrack drops the kept items on the deleted track and moves later ones up,
        SongModel::clear drops them all (undo brings them back); an entry left without items
        stays here but is not saved. A save writes back every entry an item still plays (under a
        fresh take id, positions as they are) and never deletes the WAV of any entry, played or
        not (Save As copies it), like unloadedClips; the take loads at the next open once its
        file can be read. */
    juce::Array<juce::var> unloadedSongTakes;

    /** Clip entries of the loaded project whose audio could not be imported (locked or
        cloud-only file, unreadable...) or converted. Every save writes them back, whatever became of
        their cell (and never deletes their WAVs), so a failed open can never turn into lost
        recordings; the next open finds one without its cell a free one on its track. "sampleRate":
        the rate its lengths are at. */
    juce::Array<juce::var> unloadedClips;

    /** Set by load, by New project and by a sample-rate conversion (convertClips): the engine applies what load posted (the reset, the clips) at its next
        blocks, and a save reads the engine. `loadBlock` is TransportStatus::blocksProcessed at
        the load; until two blocks have run since, save refuses: it would write the session that
        was there before over the project just opened (no audio device running). */
    bool loadPending = false;
    uint32_t loadBlock = 0;

    /** Set by load: audio files of the loaded project that no loaded loop uses any more and a
        save must still never delete (the members of a loop stack that could not be loaded). */
    juce::StringArray keptFiles;

    /** Set by load: effects of an older project that had no slot in the track chain, and what
        opening it changed (loops rendered through their track effects). */
    juce::StringArray fxNotes;

    /** Set by load: what loops of an older project were converted without (a plugin, an amp model or a
        cabinet IR that is not on this computer), and which ones (track, scene). The player is told
        this and the lists below in a window (ProjectMigration::openMessage). */
    struct ConvertedWithout
    {
        juce::String piece;
        std::vector<std::pair<int, int>> loops;
    };
    std::vector<ConvertedWithout> convertedWithout;
    /** Set by load (track, scene): loop stacks that were rendered into one plain loop, and loops that
        had to be converted and are not in the grid (their entries are in unloadedClips). */
    std::vector<std::pair<int, int>> flattenedStacks, unconverted;
    /** Set by load: loops an earlier open could not load and whose cell is taken or gone by now. `relocated`
        ones are in another cell of their track, `unplaced` ones (track, scene) found none free: their
        entries are in unloadedClips. */
    struct Relocated
    {
        int track, scene, now;
    };
    std::vector<Relocated> relocated;
    std::vector<std::pair<int, int>> unplaced;

    /** Set by load: the board input is missing or disabled on this device (ProjectIO::boardInputNote), for the open message. */
    juce::String inputNote;
};

/** A project folder contains project.loopmind (JSON) and 32-bit float WAVs beside it. */
/** The audio device has this input (a channel, or the pair from it) and it is enabled. */
using InputUsable = std::function<bool (TrackInput)>;

namespace ProjectIO
{
    constexpr const char* kProjectFileName = "project.loopmind";
    /** Version 2 (LoopMind 5.0, docs/INPUT-FX.md): one input chain, loops recorded through it.
        Its "format" is kFormat, which LoopMind 4 and older do not accept: they refuse the
        project ("Not a LoopMind project") instead of loading it without its effects. Version 1
        (kFormatV1) is opened and converted (ProjectMigration). */
    // v3 uses flat WAV paths. Earlier readers must refuse it before loading silent clips.
    // v4: every loop is finished audio, an instrument's too (docs/INPUT-FX.md "Format 4"). An earlier
    // reader would record dry overdubs into it and drop the performance pan. Older projects are converted.
    constexpr int kFormatVersion = 4;
    constexpr const char* kFormat = "LoopMind2";
    constexpr const char* kFormatV1 = "LoopMind";
    /** Where the first save of a converted version 1 project keeps that project: its
        project.loopmind and every audio file it used, a complete LoopMind 4 project. */
    constexpr const char* kBackupFolderName = "backup-before-5.0";
    /** The same for a project of version 2 or 3 (LoopMind 5.0 to 6.5). */
    constexpr const char* kBackupFolderNameV3 = "backup-before-6.6";

    /** Saves without ever damaging the previous save: every clip is written to a new,
        uniquely named WAV and verified, the JSON is written to a temporary file and then
        swapped in, and only after that are the WAVs the old JSON used (and the new one does
        not) deleted. If anything fails, the files written so far are removed and the
        existing project is left exactly as it was. Saving over a project of an older version first
        copies it into its backup folder (kBackupFolderName, kBackupFolderNameV3; a failed copy fails
        the save). Refused while a project
        just loaded is not in the engine yet (ProjectInfo::loadPending). */
    bool save (const Engine&, const ProjectInfo&, const juce::File&, juce::String& error);

    // Prepare on the message thread. The writer owns every sample and never calls the engine.
    struct SaveJob
    {
        using Write = std::function<bool (juce::String&)>;
        std::vector<std::pair<juce::File, Write>> assets;
        juce::File destination, source;
        juce::StringArray referenced, preserved;
        juce::var manifest;
        juce::Array<juce::File> created;
        bool requireNewFolder = false;
        struct ClipAsset
        {
            int track, scene;
            uint64_t generation;
            uint32_t version;
            int64_t length;
            double rate;
            juce::String name;
        };
        std::vector<ClipAsset> previousClips, clips;
        juce::StringArray reused;
        bool commit (juce::String& error);
    };
    bool prepareSave (const Engine&, const ProjectInfo&, const juce::File&, SaveJob&, juce::String& error);

    /** Posts commands to the engine (ResetAll, settings, clip installs). The engine applies
        them at its next block. Clips are resampled to the engine's rate when the project
        was saved at another rate, keeping whole multiples of the master loop. A project of a
        newer format is refused before anything is reset. An older project is converted in
        memory (ProjectMigration: its loops rendered through the effects they played through);
        the file is not touched until the next save. Tracks beyond the project's count start on
        `newTrackInput` and end on the project's board input. A board input `usable` rejects is
        kept as it is and reported in `info.inputNote` (boardInputNote). */
    bool load (Engine& engine, ProjectInfo& info, const juce::File& folder, juce::String& error,
               TrackInput newTrackInput = {}, const InputUsable& usable = {});

    /** Clear the mixer state that belongs to the previous project. Message thread only.
        Every track's record input becomes `newTrackInput` (the remembered input choice). */
    void resetMixer (Engine&, TrackInput newTrackInput = {});

    /** New UUID-stamped project WAVs or legacy audio/<name>.wav. */
    bool isProjectAudioPath (const juce::String& rel);
    /** `folder`/rel when isProjectAudioPath (rel) and it resolves inside the project, else {}. */
    juce::File projectAudioFile (const juce::File& folder, const juce::String& rel);

    /** Writes `file` (never deletes first) and verifies it by reading the header back. */
    bool writeWav (const juce::File& file, const float* const* data, int numChannels,
                   int64_t length, double sampleRate, juce::String& error);

    struct ReadOptions
    {
        int64_t maxLength = 0;     // > 0: truncate the result to this many samples
        int64_t exactLength = 0;   // > 0: resample to exactly this many samples
        bool cyclic = false;       // the file is one loop period (seamless resampling)
        bool* truncated = nullptr; // set when maxLength cut the file
    };

    /** Read WAV/AIFF/FLAC/Ogg (max 2 channels), resampled to targetSampleRate with a
        band-limited (anti-aliased) windowed-sinc resampler. Thread-safe: imports run it on
        a background thread. */
    bool readAudio (const juce::File& file, double targetSampleRate,
                    std::vector<std::vector<float>>& out, juce::String& error,
                    const ReadOptions& options = {});

    bool exportClip (const Engine& engine, int track, int scene, const juce::File& file, juce::String& error);
    /** Synchronous import, capped at the engine's max clip length. */
    bool importClip (Engine& engine, int track, int scene, const juce::File& file, juce::String& error,
                     bool* truncated = nullptr);

    /** After the device sample rate changed from oldRate to the engine's current rate:
        resample every clip (message thread) and reinstall it, rescaling the master loop
        and keeping whole-multiple clip lengths. A loop stack goes with its mix (LoopStacks::rescaled).
        The transport must be stopped. */
    bool resampleSession (Engine& engine, ProjectInfo& info, double oldRate, juce::String& error);
    /** Call when the device starts, after Engine::prepare, with the rate it had before: stops the
        transport and marks the session's clips for conversion when the rate differs. */
    void deviceRateChanged (Engine& engine, double oldRate);
    /** Call from a message-thread timer: converts the clips once the stop has applied. The rate they
        were at when it did (SongModel::rescale follows), else nothing. `error`: clips that could not
        be converted. */
    std::optional<double> convertClips (Engine& engine, ProjectInfo& info, juce::String& error);

    /** Target length of a clip when moving it from one rate to another. */
    int64_t rescaledLength (int64_t length, double exactLength, int64_t oldMaster, int64_t newMaster,
                            double ratio, double& newExactLength);

    bool isSupportedAudioFile (const juce::File& f);

    /** The JSON form of an FX stack used by projects and presets. Unknown effect types
        (e.g. from a newer LoopMind) are skipped; missing parameters keep their defaults. */
    juce::var fxStackToJson (const FxStackConfig&);
    /** Message thread. Installs the input chain (ProjectInfo::inputFx) and every instrument
        track's chain (ProjectInfo::trackFx) in the engine, so the board and the mixer switch
        slots on the audio thread from the start. */
    void installTrackChains (Engine&, const ProjectInfo&);
    /** Message thread. Installs the SONG tracks in the engine (setNumSongTracks, every track's
        settings and chain; strips beyond the list are reset), the way installTrackChains does for
        LOOPER tracks. */
    void installSongTracks (Engine&, const ProjectInfo&);
    /** A new SONG track named `name` (colour from its place), its chain all off. */
    SongTrackInfo makeSongTrack (int index, const juce::String& name);
    /** The SONG tracks as the project saves them (live values from the engine). */
    juce::var songTracksToVar (const Engine&, const ProjectInfo&);
    /** Message thread: copy every loop of `scene` and what every track is there (its name + " 2") into the
        first empty scene after it, adding a scene at the end when there is none. Returns that
        scene, -1 when there is no room; `copied` = loops copied (one still recording is skipped). */
    int duplicateScene (Engine&, ProjectInfo&, int scene, int& copied);
    /** Message thread: the scene a copy of `scene` goes to: the first empty one after it, else a new
        one at the end (its grid change is posted here). -1 when `scene` is not valid or no room is left. */
    int duplicateTargetScene (Engine&, ProjectInfo&, int scene);
    FxStackConfig fxStackFromJson (const juce::var&);

    /** The input chain's stack with the live bypass, pedal and TAP moves (what Save preset
        writes and the project saves). */
    FxStackConfig liveInputFx (const Engine&, const ProjectInfo&);
    /** `stored` with every slot the live `chain` (a MixerFxStack) also has taken from it: the
        bypass and the values the board, the pedal and TAP moved. The mixer takes them before
        an edit writes the whole stack back, so an edit never reverts them. */
    FxStackConfig withLiveSettings (const FxStackConfig& stored, const InputProcessor* chain);

    /** Message thread. Appends a track after the last one with a copy of `source`'s
        instrument and its FX, input, routing, levels and monitoring. Its clips are
        empty. Fails with a message when all kMaxTracks tracks are in use. The new track
        exists once the engine applied the grid change (its next block). */
    bool duplicateTrack (Engine&, ProjectInfo&, int source, int& created, juce::String& error);

    /** A new project's tracks: an audio track in slot 1 and an instrument track (the default sound)
        in slot 5, the same in every scene. Posts the grid size. */
    void installDefaultTracks (Engine&, ProjectInfo&, int scenes = kDefaultSceneCount);
    /** Message thread. `target`, a track a keyboard just added (Engine::UiRequest::keysTrack),
        becomes an instrument track playing what the keys play on `source`: the same instrument
        (preset, macros, slot switch), its FX and plugins and their switches, named after the
        instrument. A MIDI input `source` is bound to moves to it, so the two never sound together;
        `source` then plays when it is selected. Its levels and routing stay its own, and "None" returns it to its board
        input. False when
        `source` plays no instrument any more or `target` already has one. */
    bool takeKeysInstrument (Engine&, ProjectInfo&, int source, int target);

    /** Message thread. Sets the record input of tracks firstTrack..kMaxTracks-1, the ones
        not in use yet, so a track added later (+Track, the board's B/C/D) starts on it. */
    void setNewTrackInput (Engine&, int firstTrack, TrackInput);

    /** Message thread. The audio device opened or changed. While `freshTracksToo` (the app-open
        project, before any input was picked) the visible tracks with no clips follow `input` (the
        remembered one, or the first enabled input), and the board with them, so track 1 gets the
        remembered input even when the device opens after startup; not while the board input is
        missing or disabled on this device (nothing moves then). Tracks not in use then wait on
        the board input. Returns boardInputNote's message (empty when the board input is usable). */
    juce::String applyDeviceTrackInput (Engine&, TrackInput input, bool freshTracksToo, const InputUsable& usable = {});
    /** The board input is not `usable` on this device: the message saying so (it names the input,
        and says to plug the interface back in or pick another input in the Input FX menu), else
        empty. Nothing moves: the board and its tracks keep the project's inputs. */
    juce::String boardInputNote (const Engine&, const InputUsable& usable);
    /** "In 3/4", "In 1". */
    juce::String inputName (TrackInput);

    /** User plugin slots (src/plugins/PluginRack) of a track, bus or output. The app installs
        these; projects store save()'s value as "plugins" (identity + base64 state) and hand
        it to load() (void = no plugins: resetMixer clears every strip this way). copyTrack
        runs for duplicateTrack. `offline` builds a prepared plugin set of its own from a saved
        "plugins" value (fresh instances, used by nothing else; null when it holds no plugin
        that loads; `missing` gets the names of those that do not): the project migration
        renders an older project's loops through it. Message thread. Unset in the tests
        that do not host plugins. */
    struct PluginHooks
    {
        std::function<juce::var (MixerStripKind, int index)> save;
        std::function<void (MixerStripKind, int index, const juce::var&)> load;
        std::function<void (int source, int target)> copyTrack;
        std::function<std::shared_ptr<FxInserts> (const juce::var& plugins, double rate, juce::StringArray& missing)> offline;
        // a track's plugins in one scene (save / load with a track index mean the active scene's):
        // shareScene lets `to` play the same instances (the engine shares them:
        // Engine::shareSceneState), copyScene gives the other cell instances of its own.
        std::function<juce::var (int track, int scene)> saveScene;
        std::function<void (int track, int scene, const juce::var&)> loadScene;
        std::function<void (int track, int from, int to)> shareScene;
        std::function<void (int track, int scene, int toTrack, int toScene)> copyScene;
        std::function<void (int track, int scene)> keepScene, restoreScene;   // beside Engine::keepSceneState
        std::function<void (int track)> dropKept;
    };
    PluginHooks& pluginHooks();
}
} // namespace lm
