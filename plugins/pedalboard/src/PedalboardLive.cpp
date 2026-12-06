#include "PedalboardLive.h"

#include <algorithm>

namespace lm
{
PedalboardLive& PedalboardLive::shared()
{
    static PedalboardLive registry;
    return registry;
}

PedalboardLive::HandlePtr PedalboardLive::add()
{
    const std::lock_guard guard (lock);
    auto handle = std::make_shared<Handle>();
    handle->id = nextId++;
    instances.push_back (handle);
    if (live.load() == 0)   // only the first one goes live by itself
    {
        handle->lastLive.store (clock.fetch_add (1) + 1);
        live.store (handle->id, std::memory_order_release);
    }
    rev.fetch_add (1);
    return handle;
}

void PedalboardLive::remove (const HandlePtr& handle)
{
    if (handle == nullptr)
        return;
    const std::lock_guard guard (lock);
    instances.erase (std::remove (instances.begin(), instances.end(), handle), instances.end());
    if (live.load() == handle->id)
    {
        // the most recently live of the rest takes over
        HandlePtr best;
        for (const auto& other : instances)
            if (best == nullptr || other->lastLive.load() > best->lastLive.load())
                best = other;
        if (best != nullptr)
            best->lastLive.store (clock.fetch_add (1) + 1);
        live.store (best != nullptr ? best->id : 0, std::memory_order_release);
    }
    rev.fetch_add (1);
}

void PedalboardLive::makeLive (const Handle& handle) noexcept
{
    if (live.load (std::memory_order_acquire) == handle.id)
        return;
    handle.lastLive.store (clock.fetch_add (1) + 1);
    live.store (handle.id, std::memory_order_release);
    rev.fetch_add (1);
}

bool PedalboardLive::hostMidiArrived (const Handle& handle) noexcept
{
    if (isLive (handle))
        return false;
    makeLive (handle);
    return true;
}

int PedalboardLive::count() const
{
    const std::lock_guard guard (lock);
    return (int) instances.size();
}

bool PedalboardLive::deliverDirect (const uint8_t* data, int size)
{
    const std::lock_guard guard (lock);
    const auto id = live.load (std::memory_order_acquire);
    for (const auto& handle : instances)
        if (handle->id == id)
        {
            handle->inbox.push (data, size);
            return true;
        }
    return false;
}
} // namespace lm
