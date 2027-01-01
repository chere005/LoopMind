#pragma once

#include "Instrument.h"
#include "KeyboardLayouts.h"
#include "../engine/Types.h"
#include "../midi/MidiAction.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <limits>
#include <mutex>

namespace lm
{
/** Device id of a MIDI device group (MidiDevices::groupKey of its port names): a non-zero
    hash. 0 means "all keyboards" in a track's MIDI-input choice. */
uint32_t midiDeviceId (const juce::String& groupKey);

/** Pickup ("soft takeover") for a hardware fader / knob: it only takes control once it
    reaches or crosses the parameter's current value, so moving it never makes the value
    jump. A parameter changed elsewhere (mouse, pedal) drops the pickup again. */
struct SoftTakeover
{
    static constexpr float kCatch = 0.03f;
    bool picked = false;
    float lastWritten = -1.0f, lastIncoming = -1.0f;

    bool apply (float incoming, float current, float& out) noexcept
    {
        if (picked && std::abs (current - lastWritten) > 0.02f)
            picked = false;
        if (! picked)
        {
            const bool near = std::abs (incoming - current) <= kCatch;
            const bool crossed = lastIncoming >= 0.0f && (lastIncoming - current) * (incoming - current) <= 0.0f;
            picked = near || crossed;
        }
        lastIncoming = incoming;
        if (! picked)
            return false;
        lastWritten = out = incoming;
        return true;
    }
    void reset() noexcept { picked = false; lastIncoming = -1.0f; }
};

/** What KeyboardHub needs from the engine (audio thread). Normalised values are 0..1
    (track / master volume on the VolumeLaw fader curve, pan 0 = left). */
struct KeyboardHost
{
    virtual ~KeyboardHost() = default;
    virtual int numTracks() const noexcept = 0;
    virtual int selectedTrack() const noexcept = 0;
    virtual Instrument* instrument (int track) const noexcept = 0;
    virtual uint32_t trackMidiInput (int track) const noexcept = 0;
    virtual float getValue (KeyTarget, int param) const noexcept = 0;
    virtual void setValue (KeyTarget, int param, float value01) noexcept = 0;
    /** The selected track while the keys play an effect on it (a Vocoder) in an instrument's place, else -1:
        the Macro knobs then turn that effect's knobs (0..1; get: -1 = it has no such knob). */
    virtual int effectTrack() const noexcept { return -1; }
    virtual float getEffectKnob (int /*knob*/) const noexcept { return -1.0f; }
    virtual void setEffectKnob (int /*knob*/, float /*value01*/) noexcept {}
    virtual void action (Action) noexcept = 0;
    /** Momentary track controls act down, then undo on a long press. */
    virtual void trackButton (int track, bool down) noexcept
    {
        if (down) action ((Action) ((int) Action::CycleTrack1 + track));
    }
    /** A pad was hit and no track plays pads: ask the message thread to create a pads track
        ("Pads", the default pads preset). False when it cannot (every track in use: the
        message thread says so). Audio thread; the hub asks at most once per pending request. */
    virtual bool requestPadsTrack() noexcept = 0;
    /** True if a live Song instrument takes this performance event instead of a loop instrument.
        Key-up and pedal releases still reach the original note owners after a mode change. */
    virtual bool songPerformance (const uint8_t*, int, bool) noexcept { return false; }
    /** A performance message was handed to the instrument of LOOPER `track` (after handleMidi):
        the engine keeps the MIDI of the takes that record it. */
    virtual void delivered (int /*track*/, const uint8_t*, int) noexcept {}
    /** CC / program change no keyboard control claimed: only learned board mappings (or a
        running MIDI learn) may use it. The built-in FBV profile never sees keyboard traffic. */
    virtual void boardMidi (const uint8_t* data, int size) noexcept = 0;
};

/** Everything keyboard controllers do, on the audio thread. Each connected controller has a
    profile (up to kMaxKeyDevices): its layout (KeyboardLayouts) and its learned map.
      - pads (by channel + note, learnable) play the pads track's instrument, as notes
        36 + pad; a program change on the pad channel or a PadBank control switches the bank;
      - faders / knobs / encoders / buttons drive their targets (faders and knobs with soft
        takeover);
      - notes, pitch bend, aftertouch and performance CCs (mod wheel, sustain...) play the
        instrument tracks: a track set to this device always, else the keyboard's focus
        track (the selected instrument track, kept while an audio track is selected).
        A note-off reaches the tracks its note-on did, so changing tracks never hangs notes;
      - anything else may reach learned board mappings only (never the FBV profile).
    Profile 0 starts unattached (device 0): it serves any keyboard that has no profile yet.
    The FBV never feeds this hub (MidiInputRouter sends board ports to Engine::pushMidi). */
class KeyboardHub
{
public:
    static_assert (kMaxTracks <= 16, "track masks are 16 bits");
    static constexpr int kMaxKeyDevices = 4;
    /** Pair duplicate (CC, value) messages for ordinary buttons. Track buttons
        always wait for the matching release, including across an undo hold. */
    static constexpr uint32_t kButtonPairMs = 400;
    /** A tap-and-hold button (KeyLayoutControl::tapHold) held this long fires its hold (Undo): the FBV's
        hold time, Engine::kHoldSeconds (asserted equal in Engine.cpp). */
    static constexpr uint32_t kHoldMs = 600;

    KeyboardHub();

    // ---- MIDI device threads
    /** `port` = the OS port number of the device's port (KeyboardLayouts::portNumber):
        1 = main port. System messages (clock, start / stop, system reset, sysex) are
        dropped here: they never reach the audio thread, except MMC (F0 7F <dev> 06 <cmd> F7), kept in
        the compact form of kCompactMmcStatus for controls bound to it. */
    void push (uint32_t device, const uint8_t* data, int size, int port = 1,
               int64_t arrivalTicks = juce::Time::getHighResolutionTicks()) noexcept;
    /** push() for a message a MIDI device delivered, placed at its own time stamp
        (juce::MidiMessage::getTimeStamp(): seconds on Time::getMillisecondCounterHiRes()'s
        clock, from the device's own timing), not at the callback's arrival: messages delivered
        together in one callback keep their spacing. `nowMs` / `nowTicks` are the two clocks
        read together (tests pass their own). See stampTicks for the fallback. */
    void pushStamped (uint32_t device, const uint8_t* data, int size, int port, double stampSeconds,
                      double nowMs = juce::Time::getMillisecondCounterHiRes(),
                      int64_t nowTicks = juce::Time::getHighResolutionTicks()) noexcept;
    /** A time stamp further back than this is not believed (a stale or foreign clock). */
    static constexpr double kMaxStampAgeMs = 1000.0;
    /** The high-resolution tick a message stamped `stampSeconds` was sent at, given the two
        clocks read together now. A stamp that is missing (<= 0), more than 2 ms ahead of now or
        older than kMaxStampAgeMs falls back to the arrival (`nowTicks`). */
    static int64_t stampTicks (double stampSeconds, double nowMs, int64_t nowTicks, double ticksPerSecond) noexcept;

    // ---- audio thread
    /** Start of a block: update the focus track and apply the queued messages. */
    void process (KeyboardHost&) noexcept;
    /** Snapshot queued input once. Hardware events keep their relative positions
        within the preceding device buffer. dispatchThrough returns the next offset. */
    void beginBlock (KeyboardHost&, int64_t nowTicks, double samplesPerTick, int bufferDelay, int frames) noexcept;
    int dispatchThrough (KeyboardHost&, int offset) noexcept;
    /** Fire the holds whose threshold has passed at `nowMs` (process does it with the real clock). */
    void checkHolds (KeyboardHost&, uint32_t nowMs) noexcept;
    /** One message. `timeMs` (a millisecond counter) pairs the doubled (CC, value) button
        messages. A message from the layout's DAW port only drives controls bound to that
        port, never an instrument; the layout's other extra ports are ignored. */
    void handle (KeyboardHost&, uint32_t device, const uint8_t* data, int size, int port = 1, uint32_t timeMs = 0) noexcept;
    void discardQueued() noexcept;

    // ---- devices (message thread)
    /** The profile of `device`, giving it one (on `layout`, at its defaults) if it has none:
        a free profile, else the least recently attached one. */
    int attachDevice (uint32_t device, int layout);
    /** Profile of a device, or -1. */
    int profileOf (uint32_t device) const noexcept;
    uint32_t getDevice (int profile) const noexcept;
    int getLayout (int profile = 0) const noexcept;
    const KeyboardLayout& layoutOf (int profile = 0) const noexcept { return KeyboardLayouts::get (getLayout (profile)); }
    /** Switch a profile to another layout, at that layout's defaults. */
    void setLayout (int profile, int layout) noexcept;

    // ---- configuration of a profile (any thread; the UI and settings)
    KeyControlConfig getControl (int control, int profile = 0) const noexcept;
    void setControl (int control, const KeyControlConfig&, int profile = 0) noexcept;
    void resetControls (int profile = 0) noexcept;   // controls and pads back to the layout's
    int getPadChannel (int profile = 0) const noexcept;
    int getPadCount (int profile = 0) const noexcept;
    int getPadNote (int pad, int profile = 0) const noexcept;
    void setPads (int channel, const int* notes, int count, int profile = 0) noexcept;
    /** Pad index for a note-on/off on `channel` (1..16), or -1. */
    int padForNote (int channel, int note, int profile = 0) const noexcept;
    /** Pad mode: the pad notes play the pads track. Off (a layout whose pads share the keys'
        notes, until turned on) they are plain keys. Learning the pads turns it on. */
    bool arePadsActive (int profile = 0) const noexcept;
    void setPadsActive (bool active, int profile = 0) noexcept;

    void beginPadLearn (int pads = 8, int profile = 0) noexcept;
    bool isPadLearning (int profile = 0) const noexcept;
    int getPadLearnProgress (int profile = 0) const noexcept;
    void beginControlLearn (int control, int profile = 0) noexcept;
    int getControlLearn (int profile = 0) const noexcept;
    void cancelLearn() noexcept;

    // ---- status for the UI
    uint32_t getPadHits (int pad, int profile = 0) const noexcept;
    uint32_t getControlHits (int c, int profile = 0) const noexcept;
    int getControlValue (int c, int profile = 0) const noexcept;
    uint32_t getNoteHits (int profile = 0) const noexcept;
    int getLastNote (int profile = 0) const noexcept;
    int getPitchBend (int profile = 0) const noexcept;   // 0..16383, 8192 centre
    int getModWheel (int profile = 0) const noexcept;
    /** The track the keyboard plays (-1 none). */
    int getFocusTrack() const noexcept { return focusPublished.load(); }
    /** Bumps when the configuration changed (save settings, refresh the UI). */
    uint32_t getConfigVersion() const noexcept { return configVersion.load(); }

    /** A profile holds the layout's factory maps (1, or 2 with KeyboardLayout::hasAltMap) and the maps
        learned with beginMapLearn ("Learn this keyboard"), up to kMaxKeyMaps in all. */
    static constexpr int kMaxKeyMaps = 8;
    int getMapCount (int profile = 0) const noexcept;
    int getFactoryMapCount (int profile = 0) const noexcept;
    /** "full map (Dec 5 preset)", "learned Dec 14"... (message thread) */
    juce::String getMapName (int map, int profile = 0) const;
    /** Forget a learned map (a factory map stays). The keyboard's map is found again if it was that one. */
    bool removeLearnedMap (int map, int profile = 0);

    /** Which map (preset) the keyboard is on: -1 not known yet, else a map index; with a fixed map choice,
        that map. With more than one map and the choice Auto it is found from what arrives: a control
        message that only one map binds (the Oxygen's Dec 14 B1 / B2, CC 49 / 50; its Dec 5 faders, knobs
        and fader buttons) settles that map, from not known or from another map. A message no map binds
        (bank select, CC 7, a control nobody measured) or one two maps read differently (CC 33: Dec 5 K2,
        Dec 14 F1) never changes it. It is saved with the profile ("preset"), so the next launch starts on
        it. getControl / setControl / learning work on the active map (map 0 while it is not known).
        setPreset (-1) forgets it (the choice becomes Auto); setPreset (m) with a fixed choice fixes m. */
    int getPreset (int profile = 0) const noexcept;
    void setPreset (int preset, int profile = 0) noexcept;

    /** The player's choice of map (Keys > Pads & mapping > Keyboard preset): -1 Auto (found from what
        the keyboard sends, see getPreset), else that map always, and nothing is detected. Saved with the
        profile ("mapChoice"), so the next launch uses it. Auto keeps the map in use as its start. */
    int getMapChoice (int profile = 0) const noexcept;
    void setMapChoice (int map, int profile = 0) noexcept;

    /** With more than one map: is the keyboard's map known (and did its last control message belong to
        some map)? Always true with a single map or a fixed map choice. */
    bool isMapRecognised (int profile = 0) const noexcept;
    /** What the Keys view and the main window say about the map, with what to do when it may be wrong:
        "Oxygen 49: full map (Dec 5 preset), found automatically - if that is wrong, press the button under
        fader 1 or pick the map in Keys > Pads & mapping", "..., picked in Keys > Pads & mapping", or
        "Oxygen 49: preset not recognised - ...". The control it names sends, in every map, a message only
        that map binds, so it settles whichever known preset the keyboard is on (the Oxygen: B1); with no
        such control only the pick is offered. Empty with a single map (nothing to pick). Message thread. */
    juce::String mapStatus (int profile = 0) const;
    /** Bumps when the recognised map changes or the first control message arrives (the main window shows
        mapStatus briefly then). */
    uint32_t getMapStatusVersion (int profile = 0) const noexcept;
    /** A control message (not a note) has arrived from this profile's keyboard. */
    bool hasControlArrived (int profile = 0) const noexcept;

    // ---- "Learn this keyboard": a guided learn of a new map, one control at a time (message thread,
    //      except the messages it takes, on the audio thread). Faders and fader buttons first, then the
    //      optional knobs and other buttons. Each step takes the first message that fits (a CC no earlier
    //      step took; a button's press, whose release is swallowed; a button may share an earlier
    //      button's CC with another value: value-encoded buttons). Control messages do nothing else
    //      while it runs. Cancel changes nothing; finish adds the map (or replaces a learned map with
    //      the same faders and fader buttons) and makes it the active one.
    bool beginMapLearn (int profile = 0);
    bool isMapLearning (int profile = 0) const noexcept;
    int getMapLearnStep() const noexcept;
    int getMapLearnStepCount() const noexcept;
    int getMapLearnRequiredSteps() const noexcept;
    /** The control the current step learns, -1 when every step is done or none runs. */
    int getMapLearnControl (int profile = 0) const noexcept;
    int getMapLearnStepControl (int step) const noexcept;
    /** What a step took (type None if nothing yet). */
    KeyBinding getMapLearnCapture (int step) const noexcept;
    /** "Step 3 of 18: Move fader 3 (F3)", "All done: Save map"... */
    juce::String mapLearnPrompt() const;
    /** The last step taken, as a live check: "F2: CC 34". Empty before the first. */
    juce::String mapLearnCheck() const;
    /** Why the last message was not taken: "CC 64 (sustain pedal) is a performance controller: ...". Empty
        once a step takes a message (and after Skip / Back). */
    juce::String mapLearnRefusal() const;
    void mapLearnSkip() noexcept;
    void mapLearnBack() noexcept;
    void cancelMapLearn() noexcept;
    /** Save what was learned as a map (name empty: "learned <date>"). Returns its index, or -1. */
    int finishMapLearn (const juce::String& name = {});
    /** The phrase for learning a control: "Move fader 3", "Press the button under fader 1", "Turn knob 2". */
    static juce::String learnPhrase (const KeyboardLayout&, int control);

    /** A profile's layout and map: { layout, controls: [...], pads: {...} }; with a second factory map
        also altControls: [...]; with learned maps learnedMaps: [{ name, controls }]; preset: "a" | "b" |
        "learned-<n>" when known; mapChoice: the same ids when the map choice is fixed (older versions read
        "controls" and ignore the rest). */
    juce::var toVar (int profile = 0) const;
    void fromVar (const juce::var&, int profile = 0);

    /** Track the pads play: the selected track if it holds a pads instrument, else the
        first track that does, else -1 (a pad hit then asks for a new pads track: the pads
        never play the keys' instrument unless every track is in use). */
    static int padsTrack (const KeyboardHost&) noexcept;
    /** Message thread: the pads-track request was handled (created or refused), so the next
        pad hit may ask again if there is still no pads track. */
    void padsTrackRequestDone() noexcept { padsRequestPending.store (false, std::memory_order_release); }
    bool isPadsTrackRequestPending() const noexcept { return padsRequestPending.load (std::memory_order_acquire); }
    /** Step the pads track's bank (wraps). Audio thread. */
    static void stepPadBank (KeyboardHost&, int step) noexcept;

private:
    struct Item { int64_t arrivalTicks = 0; uint32_t device = 0; uint32_t timeMs = 0; uint8_t data[3] {}; uint8_t size = 0; uint8_t port = 1; };

    struct Profile
    {
        std::atomic<uint32_t> device { 0 };
        std::atomic<int> layout { 0 };
        uint32_t attachOrder = 0;   // message thread

        using ControlMap = std::array<std::atomic<uint64_t>, kMaxKeyControls>;
        /** 0: the layout's defaults; 1 (KeyboardLayout::hasAltMap): its altBindings; then learned maps. */
        std::array<ControlMap, kMaxKeyMaps> maps {};
        std::atomic<int> numMaps { 1 }, factoryMaps { 1 };
        std::array<juce::String, kMaxKeyMaps> mapNames;   // learned maps' names (message thread)
        /** Which map the hardware is on: -1 not known yet, else a map index (a single map: 0). */
        std::atomic<int> preset { 0 };
        /** The player's map choice: -1 Auto (preset is found from what arrives), else that map always. */
        std::atomic<int> mapChoice { -1 };
        /** The map in use: the fixed choice, else the one found (-1 not known). */
        int presetIndex() const noexcept
        {
            const auto fixed = mapChoice.load (std::memory_order_relaxed);
            return fixed >= 0 ? fixed : preset.load (std::memory_order_relaxed);
        }
        int activeIndex() const noexcept
        {
            const auto m = presetIndex();
            return m > 0 && m < numMaps.load (std::memory_order_relaxed) ? m : 0;
        }
        ControlMap& active() noexcept { return maps[(size_t) activeIndex()]; }
        const ControlMap& active() const noexcept { return maps[(size_t) activeIndex()]; }
        std::atomic<bool> stray { false };          // the last control message was in no map
        /** Map not known, and the last control message is a fader / fader button of one map that another
            map binds too (the Oxygen's CC 33 / 34): it cannot say which map this is. */
        std::atomic<bool> sharedControl { false };
        std::atomic<bool> controlSeen { false };
        std::atomic<uint32_t> mapStatusVersion { 0 };
        std::array<std::atomic<int8_t>, 128> padOfNote {};
        std::array<std::atomic<int>, kMaxPads> padNotes {};
        std::atomic<int> padChannel { 10 }, padCount { 8 };
        std::atomic<bool> padsActive { true };

        std::atomic<int> learnControl { -1 };
        std::atomic<int> padLearnWanted { 0 }, padLearnGot { 0 };
        std::array<int, kMaxPads> learnNotes {};   // audio thread
        int learnChannel = 10;

        std::array<SoftTakeover, kMaxKeyControls> takeover {};   // audio thread
        std::atomic<bool> takeoverReset { false };
        // (CC, value) buttons: the press waiting for its doubled release message (audio thread)
        std::array<bool, kMaxKeyControls> awaitingRelease {};
        std::array<uint32_t, kMaxKeyControls> pressMs {};
        // tap-and-hold buttons: down, its hold already fired, press time (audio thread)
        std::array<bool, kMaxKeyControls> holdDown {}, holdFired {};
        std::array<uint32_t, kMaxKeyControls> holdStartMs {};

        std::array<std::atomic<uint32_t>, kMaxPads> padHits {};
        std::array<std::atomic<uint32_t>, kMaxKeyControls> controlHits {};
        std::array<std::atomic<int>, kMaxKeyControls> controlValues {};
        std::atomic<uint32_t> noteHits { 0 };
        std::atomic<int> lastNote { -1 }, pitchBend { 8192 }, modWheel { 0 };
    };

    Profile* profileFor (uint32_t device) noexcept;
    const Profile* get (int profile) const noexcept;
    Profile* get (int profile) noexcept;
    void applyLayout (Profile&, int layout) noexcept;
    static juce::var controlsToVar (const KeyboardLayout&, const Profile::ControlMap&);
    /** `staleMap` >= 0: the saved bindings give way to that factory map's (an older default map). */
    static void controlsFromVar (const KeyboardLayout&, const juce::var& controls, Profile::ControlMap&, int staleMap, bool migrateLoop);
    /** The factory binding of a control in factory map `map` (0 defaults, 1 altBinding). */
    static KeyBinding factoryBinding (const KeyboardLayout&, int map, int control) noexcept;
    static bool identifiesMap (const KeyboardLayout&, int control) noexcept;
    void setMapState (Profile&, int preset, bool stray, bool sharedControl = false) noexcept;
    /** "a", "b" (the factory maps), "learned-<n>"; and back (-1 if none of the profile's maps). */
    static juce::String mapId (int map, int factoryMaps);
    static int mapFromId (const juce::String&, int factoryMaps, int numMaps);
    /** The map learn's handling of one message (audio thread): true if it took or swallowed it. */
    bool mapLearnMessage (Profile&, int status, int channel, int d1, int d2, bool noteOn, bool noteOff) noexcept;
    int indexOf (const Profile& p) const noexcept { return (int) (&p - profiles.data()); }

    // "Learn this keyboard" (one at a time). The steps are written before mapLearnProfile is set.
    std::atomic<int> mapLearnProfile { -1 }, mapLearnStep { 0 };
    int mapLearnSteps = 0, mapLearnRequired = 0, mapLearnBase = 0;
    std::array<int, kMaxKeyControls> mapLearnControls {};
    std::array<std::atomic<uint64_t>, kMaxKeyControls> mapLearnCaptures {};   // packed binding, value = the value sent
    std::atomic<int> mapLearnLast { -1 };   // the step taken last (the live check)
    std::atomic<int> mapLearnRefused { -1 };   // the performance CC a step just refused (-1 none)
    // audio thread: the press just taken, whose release is swallowed
    struct PendingRelease { uint8_t type = 0, number = 0, value = 0, step = 0; };
    PendingRelease mapLearnRelease {};
    std::atomic<bool> mapLearnReleaseClear { false };
    void updateFocus (const KeyboardHost&) noexcept;
    bool applyControls (KeyboardHost&, Profile&, int status, int channel, int number, int value,
                        uint8_t port, uint32_t timeMs) noexcept;
    void handleMmc (KeyboardHost&, uint32_t device, int command, int port, uint32_t timeMs) noexcept;
    void sendToMask (KeyboardHost&, uint16_t mask, const uint8_t* data, int size) noexcept;
    uint16_t deviceTracks (const KeyboardHost&, uint32_t device) const noexcept;

    std::mutex producerLock;
    juce::AbstractFifo fifo { 1024 };
    std::array<Item, 1024> items {};
    int64_t lastPushedTicks = std::numeric_limits<int64_t>::min();   // producerLock: queued times never go back
    int queued = 0, blockDelay = 0, blockFrames = 0;
    int64_t blockTicks = 0;
    double framesPerTick = 0.0;

    std::array<Profile, kMaxKeyDevices> profiles;
    uint32_t attachCounter = 0;

    int focus = -1;
    int effectFocus = -1;   // KeyboardHost::effectTrack as the knobs last saw it
    std::atomic<int> focusPublished { -1 };
    std::array<std::array<uint16_t, 128>, 16> noteOwners {};
    std::array<std::array<int8_t, 128>, 16> padNoteOf {};   // pad note sent for a held pad (ch, note)
    std::atomic<uint32_t> configVersion { 0 };
    std::atomic<bool> padsRequestPending { false };
    int padsRequestBlocks = 0;   // audio thread: blocks since the request (gives up after ~4 s)
};
} // namespace lm
