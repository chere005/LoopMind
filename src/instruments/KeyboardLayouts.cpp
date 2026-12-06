#include "KeyboardLayouts.h"
#include "Instrument.h"

#include <cstring>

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
    void pads (int channel, int firstNote, int count, int perBank)
    {
        l.padChannel = channel;
        l.numPads = count;
        l.padsPerBank = perBank;
        for (int i = 0; i < kMaxPads; ++i)
            l.padNotes[(size_t) i] = i < count ? firstNote + i : -1;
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
    // M-Audio Oxygen 49 (MK IV era): 9 faders, 8 knobs, 6 transport buttons, 8 pads, 49 keys.
    // CC numbers are a guess at the factory preset: learn any that differ.
    KeyboardLayout l;
    l.id = "oxygen49";
    l.name = "Oxygen 49";
    l.style = KeyboardStyle::Oxygen;
    l.match = { "oxygen", nullptr, nullptr, nullptr };
    l.keys = 49;
    l.lowestNote = 36;
    Builder b { l };
    static const char* faders[9] { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9" };
    static const char* knobs[8] { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" };
    for (int f = 0; f < 8; ++f)
        b.add (faders[f], KeyControlKind::Fader, KeyTarget::TrackVolume, f, 12 + f);
    b.add (faders[8], KeyControlKind::Fader, KeyTarget::MasterVolume, 0, 7);
    for (int k = 0; k < 8; ++k)
    {
        int param = 0;
        const auto target = Builder::knobTarget (k, param);
        b.add (knobs[k], KeyControlKind::Knob, target, param, 70 + k);
    }
    b.add ("Loop", KeyControlKind::Button, KeyTarget::PadBankNext, 0, 113);
    b.add ("Rewind", KeyControlKind::Button, KeyTarget::Action, (int) Action::PrevScene, 114);
    b.add ("Fwd", KeyControlKind::Button, KeyTarget::Action, (int) Action::NextScene, 115);
    b.add ("Stop", KeyControlKind::Button, KeyTarget::Action, (int) Action::StopAll, 116);
    b.add ("Play", KeyControlKind::Button, KeyTarget::Action, (int) Action::PlayStopAll, 117);
    b.add ("Rec", KeyControlKind::Button, KeyTarget::Action, (int) Action::Cycle, 118);
    b.pads (10, 36, 16, 8);
    l.notes = "Faders, knobs and transport assume the factory preset: learn any control that does not respond.";
    return l;
}

KeyboardLayout makeMiniLab37()
{
    // Arturia MiniLab 37 (same controller map as MiniLab 3), Arturia mode: 8 encoders, 4 faders,
    // a clickable main encoder (Shift + turn sends its own CC), pitch / mod touch strips,
    // 8 pads with a Pad A / B bank (notes 36-43 / 44-51 on channel 10), 37 keys.
    // Shift + pads send transport in DAW mode (Stop 106, Play 107, Rec 108).
    KeyboardLayout l;
    l.id = "minilab37";
    l.name = "MiniLab 37";
    l.style = KeyboardStyle::MiniLab;
    l.match = { "minilab", nullptr, nullptr, nullptr };
    l.keys = 37;
    l.lowestNote = 48;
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
    b.add ("Stop", KeyControlKind::Button, KeyTarget::Action, (int) Action::StopAll, 106);
    b.add ("Play", KeyControlKind::Button, KeyTarget::Action, (int) Action::PlayStopAll, 107);
    b.add ("Rec", KeyControlKind::Button, KeyTarget::Action, (int) Action::Cycle, 108);
    b.pads (10, 36, 16, 8);
    l.notes = "Main encoder: select track; Shift + Main: pad sounds; click: record / play the slot. "
              "Pad A / B on the hardware switches pads 1-8 / 9-16.";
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
} // namespace KeyboardLayouts
} // namespace lm
