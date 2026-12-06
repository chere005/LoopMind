#pragma once

#include "../engine/Metronome.h"
#include <cmath>
#include <cstdint>
#include <optional>

namespace lm
{
inline bool sameMetronomeRoute (const MetronomeRoute& a, const MetronomeRoute& b) noexcept
{
    return a.channel == b.channel && a.channels == b.channels && a.enabled == b.enabled
           && std::abs (a.levelDb - b.levelDb) < 0.05f;
}

/** One click-destination row of the metronome panel. The panel refreshes from the engine's
    published routes at 15 Hz, but the engine applies a posted route only at its next audio
    block (never while the device is stopped). Showing the engine's older route in that gap
    put it back into the row's controls, and the row's next edit (enable, level) then posted
    and saved that older output over the one just picked. The row keeps showing the route it
    posted until the engine has processed two blocks since, so the controls never go back. */
struct MetronomeRouteRow
{
    MetronomeRoute shown {};
    std::optional<MetronomeRoute> pending;
    uint32_t pendingBlock = 0;

    void posted (const MetronomeRoute& route, uint32_t blocksProcessed) noexcept
    {
        shown = route;
        pending = route;
        pendingBlock = blocksProcessed;
    }

    /** The engine's route and block counter from this refresh. Returns whether the row
        should show `engineRoute` (false: keep showing the posted route). */
    bool refresh (const MetronomeRoute& engineRoute, uint32_t blocksProcessed) noexcept
    {
        if (pending)
        {
            if (! sameMetronomeRoute (engineRoute, *pending) && blocksProcessed - pendingBlock < 2u)
                return false;
            pending.reset();
        }
        shown = engineRoute;
        return true;
    }
};
} // namespace lm
