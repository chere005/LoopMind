#pragma once

#include "../midi/MidiAction.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>

namespace lm
{
constexpr int kMaxKeyControls = 32;  // faders + knobs + encoders + buttons of one controller
constexpr int kMaxPads = 16;          // two hardware pad banks of 8
constexpr int kPadNoteBase = 36;      // pad k reaches the pads instrument as note 36 + k

enum class KeyControlKind : uint8_t { Fader, Knob, Button, Encoder };
enum class KeyTarget : uint8_t
{
    None,
    TrackVolume,           // param = track
    MasterVolume,
    InputMonitor,
    Macro,                 // param = macro of the keyboard's instrument track
    SelectedTrackVolume,
    SelectedTrackPan,
    Action,                // param = lm::Action
    PadBankNext,           // a button steps forward; an encoder steps both ways
    PadBankPrev,
    TrackSelect,           // a button selects the next track; an encoder steps both ways
    Count
};

struct KeyBinding
{
    enum Type : uint8_t { None, CC, Note, Mmc };   // Mmc: number = MMC command (SysEx F0 7F <dev> 06 <cmd> F7)
    enum Port : uint8_t { MainPort, DawPort };
    static constexpr uint8_t kAnyValue = 0xff;
    uint8_t type = None;
    uint8_t channel = 0;   // 0 = any, 1..16
    uint8_t number = 0;
    /** A button told apart by its CC value too (the Oxygen MKV fader buttons share CC 15 /
        24 and differ only in the value); kAnyValue for everything else. */
    uint8_t value = kAnyValue;
    /** Which port of the device: the main port, or the layout's DAW (transport) port. */
    uint8_t port = MainPort;
    bool operator== (const KeyBinding&) const = default;
};

struct KeyControlConfig
{
    KeyTarget target = KeyTarget::None;
    int param = 0;
    KeyBinding binding;
    bool operator== (const KeyControlConfig&) const = default;
};

const char* keyTargetId (KeyTarget) noexcept;

/** How the Keys view draws a controller. */
enum class KeyboardStyle : uint8_t { Oxygen, MiniLab, KeyStep37, KeyStep, Generic };

struct KeyLayoutControl
{
    const char* name = "";   // "F1", "K3", "Play", "Main"...
    KeyControlKind kind = KeyControlKind::Knob;
    KeyControlConfig defaults;
    bool underFaders = false;   // a button drawn in the row under the faders
    /** A momentary button with two actions: a tap (released before KeyboardHub::kHoldMs) fires its target
        action, a hold fires Undo at the threshold and the release then does nothing. */
    bool tapHold = false;
    bool neverSustain = false;  // learning never takes CC 64 (sustain stays the instrument's)
    /** The control's MIDI binding in the layout's second factory map (KeyboardLayout::hasAltMap); type
        None where that map is not known. Same target as `defaults`. */
    KeyBinding altBinding {};
    /** A fader or fader button: a learned map with the same ones as an earlier learned map replaces it,
        and one moved before the map is known whose message another map binds too makes KeyboardHub say
        so. (Which map the hardware is on comes from any control message only one map binds.) */
    bool identifiesMap = false;
};

/** One controller model: its controls in drawing order (faders, knobs, encoders, buttons),
    their default targets and MIDI bindings, the pads and the key range. Factory MIDI maps
    differ between firmware modes and generations, so every control can be re-learned; the
    learned map is kept per device. */
struct KeyboardLayout
{
    const char* id = "";
    const char* name = "";
    KeyboardStyle style = KeyboardStyle::Generic;
    std::array<const char*, 4> match {};   // lower-case pieces of the MIDI port name
    std::array<const char*, 4> exclude {}; // ... unless the name holds one of these (another model)
    int keys = 49, lowestNote = 36;
    int numControls = 0;
    std::array<KeyLayoutControl, kMaxKeyControls> controls {};
    int padChannel = 10, numPads = 8, padsPerBank = 8;
    std::array<int, kMaxPads> padNotes {};
    /** The pads send the same channel and notes as the keys (Oxygen MKV: channel 1, notes
        36-51), so a pad cannot be told from a key. The pads then start as keys (nothing is
        taken from the keyboard) until the player turns pad mode on in the Keys view. */
    bool padsShareKeys = false;
    bool padsTopRowFirst = false;   // pads 1-4 are the top row (else the bottom row)
    /** OS port number (2 = Windows "MIDIIN2 (...)") of the device's DAW port: its messages
        only drive controls bound to KeyBinding::DawPort and never reach an instrument, and
        the device's other extra ports are ignored. 0 = every port is the main port. */
    int dawPort = 0;
    /** Bumped when the default map changes: a saved map of an older version keeps its
        targets but takes the new default MIDI bindings and pads. */
    int mapVersion = 1;
    /** The hardware has two factory maps (presets) that LoopMind knows: map 0 = `defaults`, map 1 =
        each control's `altBinding`. KeyboardHub works out which one is active from what arrives. */
    bool hasAltMap = false;
    /** What the Keys view calls the factory maps ("full map (Dec 5 preset)"); used once a learned map
        is added or the layout has two. */
    std::array<const char*, 2> mapNames { "factory map", "second factory map" };
    /** How the player changes the hardware's preset ("press < or > on the keyboard"). */
    const char* presetHint = "switch the keyboard's preset";
    const char* notes = "";   // shown in the Keys view (what is a guess, what to set on the hardware)

    int find (const char* controlName) const noexcept;
    bool hasPads() const noexcept { return numPads > 0; }
};

namespace KeyboardLayouts
{
    constexpr int kOxygen49 = 0, kMiniLab37 = 1, kKeyStep37 = 2, kKeyStep = 3, kGeneric = 4;
    int count() noexcept;
    const KeyboardLayout& get (int index) noexcept;
    int indexOf (const juce::String& id) noexcept;
    /** The layout for a MIDI device name ("Oxygen 49", "Minilab37 MIDI"...); Generic if none. */
    int forDeviceName (const juce::String& name) noexcept;
    /** OS port number of a MIDI port name: "MIDIIN2 (Oxygen 49 MKV)" -> 2, "X Port 3" or
        "X MIDI 3" -> 3, anything else (a device's main port) -> 1. */
    int portNumber (const juce::String& portName) noexcept;
}
} // namespace lm
