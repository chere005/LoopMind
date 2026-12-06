#pragma once

#include "midi/MidiMapping.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace lm
{
/** The Pedalboard instances of one process and which one is LIVE.

    Exactly one instance is live: it answers the FBV's direct port; the others still process
    their audio with their own sound. A new instance becomes live only when none is. Clicking
    an instance's Live button, a switch in its editor, or host MIDI arriving at it makes it
    live (`makeLive`); when the live one goes away, the most recently live of the rest takes over.
    `makeLive` is lock-free (the audio thread calls it); adding and removing take a lock and
    run on the message thread. `shared()` is the process-wide registry (the way Stack's groups
    link instances), tests make their own. */
class PedalboardLive
{
public:
    /** One registered instance. Hold it for as long as the instance lives. */
    struct Handle
    {
        int id = 0;
        mutable std::atomic<uint64_t> lastLive { 0 };   // the order of going live: larger = more recent
        MidiInputQueue inbox;                   // what the direct FBV port sends this instance (when live)
    };
    using HandlePtr = std::shared_ptr<Handle>;

    static PedalboardLive& shared();

    HandlePtr add();
    void remove (const HandlePtr&);

    /** Lock-free: `handle` becomes the live instance. */
    void makeLive (const Handle& handle) noexcept;
    /** Host MIDI that a board control sent reached `handle`: pressing a switch from a track means
        that track is played. Lock-free; true when this moved live. */
    bool hostMidiArrived (const Handle& handle) noexcept;

    int liveId() const noexcept { return live.load (std::memory_order_acquire); }
    bool isLive (const Handle& handle) const noexcept { return liveId() == handle.id; }
    int count() const;
    /** Changes with every add / remove / move of live (editors repaint on it). */
    uint32_t revision() const noexcept { return rev.load (std::memory_order_acquire); }

    /** A message from the FBV's direct port: queued to the live instance only. False when there
        is no instance. Called from MIDI device threads. */
    bool deliverDirect (const uint8_t* data, int size);

private:
    mutable std::mutex lock;
    std::vector<HandlePtr> instances;
    std::atomic<int> live { 0 };
    std::atomic<uint64_t> clock { 0 };
    std::atomic<uint32_t> rev { 0 };
    int nextId = 1;
};
} // namespace lm
