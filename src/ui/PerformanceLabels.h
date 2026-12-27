#pragma once

#include "../engine/Engine.h"

namespace lm
{
/** What the click button does next: for the song while the Multitrack is what Play controls. */
inline const char* clickCommandLabel (const Engine& engine)
{
    if (engine.appMode() == AppMode::Song)
        return engine.songClickOn() ? "Mute Click" : "Start Click";
    const auto& transport = engine.transport();
    return transport.running.load() && transport.metronomeOn.load() ? "Mute Click" : "Start Click";
}

/** What a press of the track's switch does to a playing loop next (press mode MUTE). */
enum class MutePress { Mute, Unmute, Cancel };

inline MutePress nextMutePress (const Engine& engine, int track)
{
    if (track < 0 || track >= kMaxTracks)
        return MutePress::Mute;
    if (engine.transport().mutePending[(size_t) track].load() != 0)
        return MutePress::Cancel;
    return engine.trackParams (track).mute.load() ? MutePress::Unmute : MutePress::Mute;
}

/** The record button / Space: what the press does to the selected cell. */
inline const char* loopCommandLabel (const Engine& engine, int track, int scene)
{
    const auto& slot = engine.slotStatus (track, scene);
    switch (slot.getState())
    {
        case ClipState::Empty:       return "Record Loop";
        case ClipState::ArmedRecord: return "Cancel Record";
        case ClipState::Recording:   return slot.getPending() == Pending::EndRecord ? "Finishing" : "Finish Loop";
        case ClipState::Playing:
            if (slot.getPending() == Pending::Stop)
                return "Keep Playing";
            if (engine.pressMode() == PressMode::Overdub)
                return "Overdub";
            switch (nextMutePress (engine, track))
            {
                case MutePress::Mute:   return "Mute Loop";
                case MutePress::Unmute: return "Unmute Loop";
                case MutePress::Cancel: return "Cancel Mute";
            }
            return "Mute Loop";
        case ClipState::Overdubbing: return "Finish Overdub";
        case ClipState::Stopped:     return "Play Loop";
    }
    return "Record Loop";
}

/** The track press mode, as the board strip and the screen switch name it. */
inline const char* pressModeName (PressMode mode) { return mode == PressMode::Mute ? "MUTE" : "OVERDUB"; }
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
