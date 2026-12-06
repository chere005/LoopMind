#pragma once

#include "../midi/MidiAction.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>

namespace lm
{
constexpr int kMaxKeyControls = 24;   // faders + knobs + encoders + buttons of one controller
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
    enum Type : uint8_t { None, CC, Note };
    uint8_t type = None;
    uint8_t channel = 0;   // 0 = any, 1..16
    uint8_t number = 0;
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
enum class KeyboardStyle : uint8_t { Oxygen, MiniLab, Generic };

struct KeyLayoutControl
{
    const char* name = "";   // "F1", "K3", "Play", "Main"...
    KeyControlKind kind = KeyControlKind::Knob;
    KeyControlConfig defaults;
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
    int keys = 49, lowestNote = 36;
    int numControls = 0;
    std::array<KeyLayoutControl, kMaxKeyControls> controls {};
    int padChannel = 10, numPads = 8, padsPerBank = 8;
    std::array<int, kMaxPads> padNotes {};
    const char* notes = "";   // shown in the Keys view (what is a guess, what to set on the hardware)

    int find (const char* controlName) const noexcept;
};

namespace KeyboardLayouts
{
    constexpr int kOxygen49 = 0, kMiniLab37 = 1, kGeneric = 2;
    int count() noexcept;
    const KeyboardLayout& get (int index) noexcept;
    int indexOf (const juce::String& id) noexcept;
    /** The layout for a MIDI device name ("Oxygen 49", "Minilab37 MIDI"...); Generic if none. */
    int forDeviceName (const juce::String& name) noexcept;
}
} // namespace lm
