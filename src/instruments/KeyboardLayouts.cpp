#include "KeyboardLayouts.h"
#include "Instrument.h"

#include <algorithm>
#include <cstring>
#include <initializer_list>

namespace lm
{
const char* keyTargetId (KeyTarget t) noexcept
{
    switch (t)
    {
        case KeyTarget::None:                return "none";
        case KeyTarget::TrackVolume:         return "trackVolume";
        case KeyTarget::MasterVolume:        return "masterVolume";
        case KeyTarget::InputMonitor:        return "inputMonitor";
        case KeyTarget::Macro:               return "macro";
        case KeyTarget::SelectedTrackVolume: return "selectedTrackVolume";
        case KeyTarget::SelectedTrackPan:    return "selectedTrackPan";
        case KeyTarget::Action:              return "action";
        case KeyTarget::PadBankNext:         return "padBankNext";
        case KeyTarget::PadBankPrev:         return "padBankPrev";
        case KeyTarget::TrackSelect:         return "trackSelect";
        case KeyTarget::Count:               break;
    }
    return "none";
}

int KeyboardLayout::find (const char* controlName) const noexcept
{
    for (int c = 0; c < numControls; ++c)
        if (std::strcmp (controls[(size_t) c].name, controlName) == 0)
            return c;
    return -1;
}

namespace
{
struct Builder
{
    KeyboardLayout& l;
    void add (const char* name, KeyControlKind kind, KeyTarget target, int param, int cc, int channel = 0)
    {
        auto& c = l.controls[(size_t) l.numControls++];
        c.name = name;
        c.kind = kind;
        c.defaults.target = target;
        c.defaults.param = param;
        if (cc >= 0)
        {
            c.defaults.binding.type = KeyBinding::CC;
            c.defaults.binding.channel = (uint8_t) channel;
            c.defaults.binding.number = (uint8_t) cc;
        }
    }
    /** A button told apart by (CC, value). */
    void addValueButton (const char* name, KeyTarget target, int param, int cc, int value, bool underFaders)
    {
        add (name, KeyControlKind::Button, target, param, cc);
        auto& c = l.controls[(size_t) l.numControls - 1];
        c.defaults.binding.value = (uint8_t) value;
        c.underFaders = underFaders;
    }
    /** A button on the DAW port that sends note-on (Mackie Control style). */
    void addDawNote (const char* name, KeyTarget target, int param, int note)
    {
        add (name, KeyControlKind::Button, target, param, -1);
        auto& b = l.controls[(size_t) l.numControls - 1].defaults.binding;
        b.type = KeyBinding::Note;
        b.number = (uint8_t) note;
        b.port = KeyBinding::DawPort;
    }
    void pads (int channel, int firstNote, int count, int perBank)
    {
        l.padChannel = channel;
        l.numPads = count;
        l.padsPerBank = perBank;
        for (int i = 0; i < kMaxPads; ++i)
            l.padNotes[(size_t) i] = i < count ? firstNote + i : -1;
    }
    void padList (int channel, std::initializer_list<int> notes, int perBank)
    {
        l.padChannel = channel;
        l.numPads = std::min ((int) notes.size(), kMaxPads);
        l.padsPerBank = perBank;
        l.padNotes.fill (-1);
        int i = 0;
        for (auto n : notes)
            if (i < kMaxPads)
                l.padNotes[(size_t) i++] = n;
    }
    // knobs 1-5: the instrument's macros; 6-8: selected track pan / input monitor / selected volume
    static KeyTarget knobTarget (int k, int& param)
    {
        param = k < kInstrumentMacros ? k : 0;
        if (k < kInstrumentMacros) return KeyTarget::Macro;
        if (k == 5) return KeyTarget::SelectedTrackPan;
        if (k == 6) return KeyTarget::InputMonitor;
        return KeyTarget::SelectedTrackVolume;
    }
};

KeyboardLayout makeOxygen49()
{
    // M-Audio Oxygen 49 MKV, measured in Preset mode (DAW light off), MIDI channel 1:
    // 9 faders, 8 knobs, 9 fader buttons, 16 pads (2 banks of 8), 49 keys on the main port;
    // the transport buttons on the second port ("MIDIIN2 (Oxygen 49 MKV)") as Mackie notes.
    // Mode < >, Octave - / + act inside the keyboard and send nothing. The main port also
    // sends clock / start / stop / system reset on Play / Stop: KeyboardHub drops them.
    KeyboardLayout l;
    l.id = "oxygen49";
    l.name = "Oxygen 49";
    l.style = KeyboardStyle::Oxygen;
    l.match = { "oxygen", nullptr, nullptr, nullptr };
    l.keys = 49;
    l.lowestNote = 36;
    l.dawPort = 2;      // MIDIIN2: transport; MIDIIN3 (the editor port) is ignored
    l.mapVersion = 2;   // 1 = the MK IV guess (faders CC 12-19 + 7, knobs 70-77, transport 113-118)
    Builder b { l };
    static const char* faders[9] { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9" };
    static constexpr int faderCC[9] { 20, 21, 22, 23, 25, 26, 27, 28, 30 };
    static const char* knobs[8] { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" };
    static constexpr int knobCC[8] { 31, 33, 34, 56, 41, 42, 43, 45 };
    for (int f = 0; f < 8; ++f)
        b.add (faders[f], KeyControlKind::Fader, KeyTarget::TrackVolume, f, faderCC[f]);
    b.add (faders[8], KeyControlKind::Fader, KeyTarget::MasterVolume, 0, faderCC[8]);
    for (int k = 0; k < 8; ++k)
    {
        int param = 0;
        const auto target = Builder::knobTarget (k, param);
        b.add (knobs[k], KeyControlKind::Knob, target, param, knobCC[k]);
    }
    // fader buttons: momentary, one (CC, value) each, sent twice per press (KeyboardHub
    // pairs the two). 1-8 cycle tracks 1-8, 9 (under the master fader) plays / stops all.
    static const char* buttons[9] { "B1", "B2", "B3", "B4", "B5", "B6", "B7", "B8", "B9" };
    static constexpr int buttonCC[9] { 15, 15, 15, 15, 15, 15, 15, 24, 24 };
    static constexpr int buttonValue[9] { 0, 14, 32, 39, 49, 62, 127, 0, 14 };
    for (int i = 0; i < 8; ++i)
        b.addValueButton (buttons[i], KeyTarget::Action, (int) Action::CycleTrack1 + i, buttonCC[i], buttonValue[i], true);
    b.addValueButton (buttons[8], KeyTarget::Action, (int) Action::PlayStopAll, buttonCC[8], buttonValue[8], true);
    b.addDawNote ("Loop", KeyTarget::PadBankNext, 0, 86);
    b.addDawNote ("Stop", KeyTarget::Action, (int) Action::StopAll, 93);
    b.addDawNote ("Play", KeyTarget::Action, (int) Action::PlayStopAll, 94);
    b.addDawNote ("Rec", KeyTarget::Action, (int) Action::Cycle, 95);
    // pads on channel 1, velocity sensitive: bank 1 top row 40-43, bottom row 36-39; bank 2
    // top 48-51, bottom 44-47. The same notes as keys: see KeyboardLayout::padsShareKeys.
    b.padList (1, { 40, 41, 42, 43, 36, 37, 38, 39, 48, 49, 50, 51, 44, 45, 46, 47 }, 8);
    l.padsShareKeys = true;
    l.padsTopRowFirst = true;
    l.notes = "Preset mode (DAW light off). The pads share channel 1 with the keys, so they play the keys' "
              "instrument until you turn pad mode on (pads menu): keys 36-51 then play the pads too.";
    return l;
}

KeyboardLayout makeMiniLab37()
{
    // Arturia MiniLab 37 (same controller map as MiniLab 3), Arturia mode: 8 encoders, 4 faders,
    // a clickable main encoder (Shift + turn sends its own CC), pitch / mod touch strips,
    // 8 pads with a Pad A / B bank (notes 36-43 / 44-51 on channel 10), 37 keys.
    // Measured on hardware: nothing yet. From Arturia's manual (MiniLab 3 & MiniLab 37 v1.0): the
    // ARTURIA-mode CCs and pad notes below, the port names ("MiniLab37 MIDI" = keys, pads, knobs,
    // faders, strips; "MiniLab37 DAW" = Mackie Control), and Shift + pads 4-8 = Loop, Stop, Play,
    // Record, Tap tempo, which a DAW without a script receives as Mackie notes on the DAW port
    // (Cycle 86, Stop 93, Play 94, Record 95), like the Oxygen's measured DAW port.
    KeyboardLayout l;
    l.id = "minilab37";
    l.name = "MiniLab 37";
    l.style = KeyboardStyle::MiniLab;
    l.match = { "minilab", nullptr, nullptr, nullptr };
    l.keys = 37;
    l.lowestNote = 48;
    l.dawPort = 2;      // "MiniLab37 DAW" (Windows MIDIIN2); other extra ports are ignored
    l.mapVersion = 2;   // 1 = the guess: transport as CC 106 / 107 / 108 on the main port
    l.padsTopRowFirst = true;   // pads 1-4 are the top (far) row, 5-8 the row nearest the keys
    Builder b { l };
    static const char* knobs[8] { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" };
    static constexpr int knobCC[8] { 74, 71, 76, 77, 93, 18, 19, 16 };
    static const char* faders[4] { "F1", "F2", "F3", "F4" };
    static constexpr int faderCC[4] { 82, 83, 85, 17 };
    for (int f = 0; f < 4; ++f)
        b.add (faders[f], KeyControlKind::Fader, KeyTarget::TrackVolume, f, faderCC[f]);
    for (int k = 0; k < 8; ++k)
    {
        int param = 0;
        const auto target = Builder::knobTarget (k, param);
        b.add (knobs[k], KeyControlKind::Knob, target, param, knobCC[k]);
    }
    b.add ("Main", KeyControlKind::Encoder, KeyTarget::TrackSelect, 0, 114);
    b.add ("Shift+Main", KeyControlKind::Encoder, KeyTarget::PadBankNext, 0, 112);
    b.add ("Main click", KeyControlKind::Button, KeyTarget::Action, (int) Action::Cycle, 118);
    b.addDawNote ("Loop", KeyTarget::PadBankNext, 0, 86);
    b.addDawNote ("Stop", KeyTarget::Action, (int) Action::StopAll, 93);
    b.addDawNote ("Play", KeyTarget::Action, (int) Action::PlayStopAll, 94);
    b.addDawNote ("Rec", KeyTarget::Action, (int) Action::Cycle, 95);
    b.pads (10, 36, 16, 8);
    l.notes = "From Arturia's manual, not yet measured on hardware: Shift + pads 4-7 send Loop, Stop, Play, "
              "Record on the DAW port. The main encoder is undocumented, so Main, Shift + Main and its click "
              "are guesses and may need Learn. Shift + pad 2 switches pad bank A / B.";
    return l;
}

KeyboardLayout makeGeneric()
{
    KeyboardLayout l;
    l.id = "generic";
    l.name = "Generic keyboard";
    l.style = KeyboardStyle::Generic;
    l.keys = 61;
    l.lowestNote = 36;
    Builder b { l };
    static const char* faders[9] { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "Volume" };
    static const char* knobs[8] { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" };
    for (int f = 0; f < 8; ++f)
        b.add (faders[f], KeyControlKind::Fader, KeyTarget::TrackVolume, f, -1);   // learn to use
    b.add (faders[8], KeyControlKind::Fader, KeyTarget::SelectedTrackVolume, 0, 7);
    for (int k = 0; k < 8; ++k)
    {
        int param = 0;
        const auto target = Builder::knobTarget (k, param);
        b.add (knobs[k], KeyControlKind::Knob, target, param, 70 + k);
    }
    b.add ("Stop", KeyControlKind::Button, KeyTarget::Action, (int) Action::StopAll, -1);
    b.add ("Play", KeyControlKind::Button, KeyTarget::Action, (int) Action::PlayStopAll, -1);
    b.add ("Rec", KeyControlKind::Button, KeyTarget::Action, (int) Action::Cycle, -1);
    b.pads (10, 36, 8, 8);
    l.notes = "Click a control, choose Learn and move the knob or slider on your keyboard.";
    return l;
}

const std::array<KeyboardLayout, 3>& layouts() noexcept
{
    static const std::array<KeyboardLayout, 3> all { makeOxygen49(), makeMiniLab37(), makeGeneric() };
    return all;
}
} // namespace

namespace KeyboardLayouts
{
int count() noexcept { return (int) layouts().size(); }

const KeyboardLayout& get (int index) noexcept
{
    return layouts()[(size_t) juce::jlimit (0, count() - 1, index)];
}

int indexOf (const juce::String& id) noexcept
{
    for (int i = 0; i < count(); ++i)
        if (id == get (i).id)
            return i;
    return -1;
}

int forDeviceName (const juce::String& name) noexcept
{
    const auto lower = name.toLowerCase();
    for (int i = 0; i < count(); ++i)
        for (const auto* m : get (i).match)
            if (m != nullptr && lower.contains (m))
                return i;
    return kGeneric;
}

int portNumber (const juce::String& portName) noexcept
{
    const auto name = portName.trim();
    if (name.startsWithIgnoreCase ("MIDIIN"))
    {
        const auto open = name.indexOfChar ('(');
        const auto number = open > 6 ? name.substring (6, open).trim() : juce::String();
        if (number.isNotEmpty() && number.containsOnly ("0123456789") && name.endsWithChar (')'))
            return std::max (1, number.getIntValue());
    }
    // role-named ports: a DAW / Mackie port is the layout's second port, the Analog Lab screen
    // port (ALV) and the DIN THRU port are extra ports a layout ignores
    for (const auto* role : { " DAW", " MCU/HUI", " MCU", " HUI" })
        if (name.endsWithIgnoreCase (role))
            return 2;
    for (const auto* role : { " ALV", " DIN THRU" })
        if (name.endsWithIgnoreCase (role))
            return 3;
    for (const auto* suffix : { " Port", " MIDI" })
    {
        const auto at = name.lastIndexOfIgnoreCase (suffix);
        if (at > 0)
        {
            const auto number = name.substring (at + (int) std::strlen (suffix)).trim();
            if (number.isNotEmpty() && number.containsOnly ("0123456789"))
                return std::max (1, number.getIntValue());
        }
    }
    return 1;
}
} // namespace KeyboardLayouts
} // namespace lm
