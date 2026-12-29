#pragma once

#include <cstdint>

namespace lm::MidiGap
{
/** What a loop holds that its notes do not say (Engine::MidiCaptureEvent::gaps, MidiClip::gaps): an edit
    renders the loop from its notes, so the player is asked first (docs/DESIGN.md "MIDI editing"). */
constexpr uint8_t kOtherAudio = 1;     // sound of no note of the loop: a chord struck before Record, a guitar's overdub
constexpr uint8_t kFadedLayers = 2;    // feedback below 100 % faded what an overdub went over
constexpr uint8_t kMaybeOther = 4;     // overdubs from before these were kept: they may hold other audio
constexpr int kCount = 3;
} // namespace lm::MidiGap
