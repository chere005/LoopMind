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
    /** A button that sends an MMC command (SysEx) by default. */
    void addMmc (const char* name, KeyTarget target, int param, int command)
    {
        add (name, KeyControlKind::Button, target, param, -1);
        auto& b = l.controls[(size_t) l.numControls - 1].defaults.binding;
        b.type = KeyBinding::Mmc;
        b.number = (uint8_t) command;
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
    // The second preset map, measured 2026-12-14 on the same keyboard after its Preset-mode preset
    // changed (< > select presets and send nothing): F1 = CC 33, F2 = CC 34 (0-127), B1 = CC 49,
    // B2 = CC 50 (momentary: 127 on press, 0 on release), channel 1, main port. The rest of that
    // preset is unmeasured and M-Audio's user guide (v1.2) publishes no per-preset CC tables, so
    // nothing else is bound in it: learn them in the Keys view. A message only one map binds tells the two
    // maps apart (KeyboardHub: the Dec 14 B1 / B2; any Dec 5 fader, fader button or knob but K2 / K3); CC 33 / 34
    // (map 1's F1 / F2, map 0's K2 / K3) never do, nor does what no map binds.
    l.hasAltMap = true;
    l.mapNames = { "full map (Dec 5 preset)", "Dec 14 preset (F1-F2, B1-B2 known)" };
    l.presetHint = "press < or > on the keyboard";
    const auto alt = [&l] (const char* name, int cc)
    {
        auto& c = l.controls[(size_t) l.find (name)];
        c.altBinding.type = KeyBinding::CC;
        c.altBinding.number = (uint8_t) cc;
    };
    alt ("F1", 33);
    alt ("F2", 34);
    alt ("B1", 49);
    alt ("B2", 50);
    for (int c = 0; c < l.numControls; ++c)
    {
        auto& control = l.controls[(size_t) c];
        control.identifiesMap = control.kind == KeyControlKind::Fader || control.underFaders;
    }
    b.addDawNote ("Loop", KeyTarget::Action, (int) Action::ToggleSongLoop, 86);
    b.addDawNote ("Stop", KeyTarget::Action, (int) Action::StopAll, 93);
    b.addDawNote ("Play", KeyTarget::Action, (int) Action::PlayStopAll, 94);
    b.addDawNote ("Rec", KeyTarget::Action, (int) Action::Cycle, 95);
    for (const auto* transport : { "Loop", "Stop", "Play", "Rec" })   // the DAW port is the same in both maps
        l.controls[(size_t) l.find (transport)].altBinding = l.controls[(size_t) l.find (transport)].defaults.binding;
    // pads on channel 1, velocity sensitive: bank 1 top row 40-43, bottom row 36-39; bank 2
    // top 48-51, bottom 44-47. The same notes as keys: see KeyboardLayout::padsShareKeys.
    b.padList (1, { 40, 41, 42, 43, 36, 37, 38, 39, 48, 49, 50, 51, 44, 45, 46, 47 }, 8);
    l.padsShareKeys = true;
    l.padsTopRowFirst = true;
    l.notes = "Preset mode (DAW light off). Press B1-B8 to cycle a track, hold for 600 ms to undo. "
              "Two of the Oxygen's presets are known: the measured map (Dec 5: faders CC 20-30, knobs, buttons "
              "CC 15 / 24) and a second preset (Dec 14) of which only F1 / F2 (CC 33 / 34) and B1 / B2 (CC 49 / 50) "
              "are measured. Its F1 / F2 send what the Dec 5 map's K2 / K3 send, so they cannot tell the two apart. "
              "On Auto (Pads & mapping > Keyboard preset) the map changes only on a control one map alone has: "
              "B1 or B2 for the Dec 14 preset; any fader, fader button or knob but K2 / K3 for the Dec 5 one. The map "
              "found is remembered. Or pick the preset there: it stays, and is remembered. For any other preset, "
              "use Learn this keyboard (Pads & mapping). The transport (DAW port) is assumed the same in both. "
              "The pads share channel 1 with the keys, so they play the keys' "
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

KeyboardLayout makeKeyStep37()
{
    // Arturia KeyStep 37 mk2: 37 Slimkeys, pitch / mod touch strips, 4 knobs that send CC while the
    // MIDI CC button is lit; that button steps 4 banks (the display shows which; the app cannot see
    // it). From Arturia's manual v1.1.0 (factory CCs), not measured on a unit; channel assumed 1.
    // Shift, octave, seq / arp / chord stay inside the unit; clock / start / stop are dropped.
    KeyboardLayout l;
    l.id = "keystep37";
    l.name = "KeyStep 37";
    l.style = KeyboardStyle::KeyStep37;
    l.match = { "keystep 37", "keystep37", nullptr, nullptr };
    l.keys = 37;
    l.lowestNote = 48;
    l.numPads = 0;
    l.padsPerBank = 1;
    l.padNotes.fill (-1);
    Builder b { l };
    static const char* names[16] { "A1", "A2", "A3", "A4", "B1", "B2", "B3", "B4", "C1", "C2", "C3", "C4", "D1", "D2", "D3", "D4" };
    static constexpr int cc[16] { 16, 17, 18, 19, 74, 71, 76, 77, 73, 75, 97, 72, 80, 81, 82, 83 };
    for (int i = 0; i < 16; ++i)
    {
        const auto bank = i / 4, k = i % 4;
        KeyTarget target = KeyTarget::None;
        int param = 0;
        if (bank == 0) { target = KeyTarget::TrackVolume; param = k; }
        else if (bank == 1) { target = KeyTarget::Macro; param = k; }
        else if (bank == 2)
        {
            static constexpr KeyTarget c[4] { KeyTarget::Macro, KeyTarget::SelectedTrackPan, KeyTarget::SelectedTrackVolume, KeyTarget::MasterVolume };
            target = c[k];
            param = k == 0 ? 4 : 0;
        }
        else { target = KeyTarget::TrackVolume; param = 4 + k; }
        b.add (names[i], KeyControlKind::Knob, target, param, cc[i]);
    }
    l.notes = "From Arturia's manual, not yet measured on a unit: the MIDI CC button steps knob banks A-D (the unit's display shows "
              "which; LoopMind cannot see it). A = track 1-4 volume, B = instrument knobs 1-4, C = knob 5, selected pan, selected "
              "volume, master, D = track 5-8 volume. Knobs pick up the current value before they move it. The touch strips play the instrument.";
    return l;
}

KeyboardLayout makeKeyStep()
{
    // The original Arturia KeyStep (32 keys), from Arturia's manual v1.1.2, not measured on a unit. Its three knobs
    // (Tempo / Rate, Time Div, Seq / Arp Mode) drive its own sequencer and send no MIDI. Pitch strip = pitch
    // bend, mod strip = CC 1: both play the instrument and are never re-purposed. Record / Play / Stop send MMC
    // SysEx by default (F0 7F <dev> 06 <cmd> F7: Stop 01, Play 02, Record 06; Deferred Play 03 and Record Exit 07
    // are accepted too); MIDI Control Center can switch them to CC, which MIDI learn then takes. The Hold button
    // is a fourth looper button when set to Sustain, Gate mode, on CC 102 (tap = next track, hold = undo); CC 64
    // stays the instrument's sustain.
    // Clock and start / stop from its sequencer are dropped.
    KeyboardLayout l;
    l.id = "keystep";
    l.name = "KeyStep";
    l.style = KeyboardStyle::KeyStep;
    l.match = { "keystep", nullptr, nullptr, nullptr };
    l.exclude = { "keystep 37", "keystep37", "keystep pro", "keysteppro" };
    l.keys = 32;
    l.lowestNote = 48;
    l.numPads = 0;
    l.padsPerBank = 1;
    l.padNotes.fill (-1);
    Builder b { l };
    b.addMmc ("Rec", KeyTarget::Action, (int) Action::Cycle, 0x06);
    b.addMmc ("Play", KeyTarget::Action, (int) Action::PlayStopAll, 0x02);
    b.addMmc ("Stop", KeyTarget::Action, (int) Action::StopAll, 0x01);
    b.add ("Hold", KeyControlKind::Button, KeyTarget::Action, (int) Action::NextTrackOrNew, 102);
    l.controls[(size_t) l.numControls - 1].neverSustain = true;
    l.controls[(size_t) l.numControls - 1].tapHold = true;
    l.notes = "This KeyStep has no assignable knobs. Rec / Play / Stop send MMC by default (or CC: Learn them). "
              "Hold button: set Hold Switch Function = Sustain, Mode = Gate, Sustain Message CC = 102 in MIDI Control Center; "
              "tap = next track (adds one empty track past the last), hold = undo. Sustain stays on CC 64.";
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

const std::array<KeyboardLayout, 5>& layouts() noexcept
{
    static const std::array<KeyboardLayout, 5> all { makeOxygen49(), makeMiniLab37(), makeKeyStep37(), makeKeyStep(), makeGeneric() };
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
    const auto squeezed = lower.removeCharacters (" -_");   // "KeyStep-37", "keystep_37"
    const auto has = [&] (const char* piece) { return lower.contains (piece) || squeezed.contains (juce::String (piece).removeCharacters (" ")); };
    for (int i = 0; i < count(); ++i)
    {
        bool excluded = false;
        for (const auto* x : get (i).exclude)
            excluded = excluded || (x != nullptr && has (x));
        if (excluded)
            continue;
        for (const auto* m : get (i).match)
            if (m != nullptr && has (m))
                return i;
    }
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
