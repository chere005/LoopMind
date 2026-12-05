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
} // namespace lm
