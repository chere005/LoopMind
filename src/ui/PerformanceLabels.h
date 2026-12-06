#pragma once

#include "../engine/Engine.h"

namespace lm
{
inline const char* clickCommandLabel (const TransportStatus& transport)
{
    return transport.running.load() && transport.metronomeOn.load() ? "Mute Click" : "Start Click";
}

inline const char* loopCommandLabel (const SlotStatus& slot)
{
    switch (slot.getState())
    {
        case ClipState::Empty:       return "Record Loop";
        case ClipState::ArmedRecord: return "Cancel Record";
        case ClipState::Recording:   return slot.getPending() == Pending::EndRecord ? "Finishing" : "Finish Loop";
        case ClipState::Playing:     return "Overdub";
        case ClipState::Overdubbing: return "Finish Overdub";
        case ClipState::Stopped:     return "Play Loop";
    }
    return "Record Loop";
}
/** "Scene 2 · Loop 4.25 s · 113 BPM", or "Scene 2 · free — first loop sets length". */
inline juce::String sceneLoopText (const TransportStatus& transport, int scene, double sampleRate)
{
    if (scene < 0 || scene >= kMaxScenes)
        return {};
    const auto dot = juce::String::fromUTF8 (" \xc2\xb7 ");
    const auto length = transport.sceneLength[(size_t) scene].load();
    auto text = "Scene " + juce::String (scene + 1) + dot;
    if (length <= 0 || sampleRate <= 0.0)
        return text + juce::String::fromUTF8 ("free \xe2\x80\x94 first loop sets length");
    return text + "Loop " + juce::String ((double) length / sampleRate, 2) + " s" + dot
           + juce::String (juce::roundToInt (transport.sceneBpm[(size_t) scene].load())) + " BPM";
}
} // namespace lm
