#pragma once

#include "MidiAction.h"

#include <cstddef>
#include <cstdint>

namespace lm
{
/** The built-in Behringer FCB1010 (EurekaPROM firmware) profile, the second foot controller
    next to the FBV Shortboard MkII (FbvLoopMindProfile.h). Set the FCB to MIDI channel 2 (the
    FBV owns channel 1). In bank 0 its ten switches send Program Change 0-9 (the display shows
    1-10) and its pedals the factory CCs: pedal A CC 27, pedal B CC 7, both on channel 2. Like
    the FBV profile these bindings are active until a learned binding replaces them.

        Switch      Program   Does
        1-4         0-3       tracks 1-4 (5-8 on FCB page 2): record / play / mute, as FBV A-D in TRACKS
        5           4         FCB track page 1-4 <-> 5-8
        6-9         5-8       scenes 1-4 (5-8 on FCB page 2): as FBV A-D in SCENES
        10          9         FCB scene page 1-4 <-> 5-8
        Pedal A     CC 27     live track volume (fader law: heel off, halfway 0 dB, toe +12 dB)
        Pedal B     CC 7      master volume (the same law)

    Program Change has no release, so the switches are press-only (no holds). The FCB's two
    pages are its own and independent of the FBV's A-D paging. */
namespace Fcb1010Profile
{
    constexpr uint8_t kChannel = 2;
    constexpr int kNumSwitches = 10;
    constexpr int kNumPedals = 2;
    constexpr int kNumRows = kNumSwitches + kNumPedals;
    constexpr uint8_t kPedalACc = 27;
    constexpr uint8_t kPedalBCc = 7;
    constexpr int kNumPages = 2;
    constexpr int kPageSize = 4;

    struct Row
    {
        bool program;          // Program Change (a switch) or CC (a pedal)
        uint8_t number;        // program 0..9 / CC
        Target target;
        const char* control;   // "SWITCH 1", "PEDAL A"
    };

    inline const Row kRows[kNumRows] {
        { true, 0, Target::action (Action::FcbTrack1),          "SWITCH 1" },
        { true, 1, Target::action (Action::FcbTrack2),          "SWITCH 2" },
        { true, 2, Target::action (Action::FcbTrack3),          "SWITCH 3" },
        { true, 3, Target::action (Action::FcbTrack4),          "SWITCH 4" },
        { true, 4, Target::action (Action::ToggleFcbTrackPage), "SWITCH 5" },
        { true, 5, Target::action (Action::FcbScene1),          "SWITCH 6" },
        { true, 6, Target::action (Action::FcbScene2),          "SWITCH 7" },
        { true, 7, Target::action (Action::FcbScene3),          "SWITCH 8" },
        { true, 8, Target::action (Action::FcbScene4),          "SWITCH 9" },
        { true, 9, Target::action (Action::ToggleFcbScenePage), "SWITCH 10" },
        { false, kPedalACc, Target::continuous (Continuous::LiveTrackFader), "PEDAL A" },
        { false, kPedalBCc, Target::continuous (Continuous::MasterFader),    "PEDAL B" },
    };

    /** The row a Program Change (`program`) or CC on `channel` (1..16) belongs to, or -1. */
    inline int rowFor (int channel, bool program, int number) noexcept
    {
        if (channel != kChannel)
            return -1;
        for (int i = 0; i < kNumRows; ++i)
            if (kRows[i].program == program && kRows[i].number == number)
                return i;
        return -1;
    }

    /** Is this one of the targets the FCB's controls play (learned bindings of them count as the FCB)? */
    inline bool isFcbTarget (Target t) noexcept
    {
        if (t.isContinuous())
            return t.getContinuous() == Continuous::LiveTrackFader || t.getContinuous() == Continuous::MasterFader;
        const auto a = t.getAction();
        return isFcbTrackAction (a) || isFcbSceneAction (a) || a == Action::ToggleFcbTrackPage || a == Action::ToggleFcbScenePage;
    }
} // namespace Fcb1010Profile
} // namespace lm
