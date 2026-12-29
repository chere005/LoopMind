#include "PluginInsertSet.h"
#include "../engine/Engine.h"

#include <algorithm>

namespace lm
{
PluginInsertSet::PluginInsertSet (std::vector<Entry> list) : entries (std::move (list))
{
    std::stable_sort (entries.begin(), entries.end(), [] (const Entry& a, const Entry& b)
                      { return (int) a.point < (int) b.point; });
}

void PluginInsertSet::prepare (double sampleRate, int maxBlock)
{
    latency = 0;
    for (auto& entry : entries)
    {
        entry.plugin->prepare (sampleRate, maxBlock);
        latency += entry.plugin->latencySamples();   // bypass keeps it: the sum never jumps
    }
}

void PluginInsertSet::restart (double sampleRate, int maxBlock, bool offline)
{
    latency = 0;
    for (auto& entry : entries)
    {
        entry.plugin->restart (sampleRate, maxBlock, offline);
        latency += entry.plugin->latencySamples();
    }
}

bool PluginInsertSet::failed() const noexcept
{
    return std::any_of (entries.begin(), entries.end(), [] (const Entry& entry)
                        { return entry.plugin->control().faulted.load (std::memory_order_relaxed); });
}

void PluginInsertSet::processPoint (int point, float* const* channels, int numChannels, int numSamples) noexcept
{
    for (auto& entry : entries)
        if ((int) entry.point == point)
            entry.plugin->process (channels, numChannels, numSamples, nullptr, point);
}

void PluginInsertSet::setHostTempo (double bpm) noexcept
{
    for (auto& entry : entries)
        entry.plugin->setHostTempo (bpm);
}

int PluginInsertSet::switchCode (int bank, int bankSlot) noexcept
{
    if (! Engine::isEffectsBank (bank) || bankSlot < 0 || bankSlot >= 4)
        return -1;
    return (bank - Engine::kFirstEffectsBank) * 4 + bankSlot;
}

const PluginInsertSet::Entry* PluginInsertSet::entryOnSwitch (int bank, int bankSlot) const noexcept
{
    const auto code = switchCode (bank, bankSlot);
    if (code < 0)
        return nullptr;
    for (const auto& entry : entries)
        if (entry.plugin->control().boardSwitch.load (std::memory_order_relaxed) == code)
            return &entry;
    return nullptr;
}

int PluginInsertSet::flip (const Entry& entry) noexcept
{
    auto& control = entry.plugin->control();
    // a press on a slot the guard switched off switches it back on (the user's call)
    const bool on = control.isOn();
    control.faulted.store (false, std::memory_order_relaxed);
    control.bypassed.store (on, std::memory_order_relaxed);
    return entry.slot;
}

int PluginInsertSet::toggleBoardSwitch (int bank, int bankSlot) noexcept
{
    const auto* entry = entryOnSwitch (bank, bankSlot);
    return entry == nullptr ? -1 : flip (*entry);
}

const PluginInsertSet::Entry* PluginInsertSet::entryInSlot (int slot) const noexcept
{
    for (const auto& entry : entries)
        if (entry.slot == slot)
            return &entry;
    return nullptr;
}

int PluginInsertSet::toggleSlot (int slot) noexcept
{
    const auto* entry = entryInSlot (slot);
    return entry == nullptr ? -1 : flip (*entry);
}

int PluginInsertSet::slotState (int slot) const noexcept
{
    const auto* entry = entryInSlot (slot);
    return entry == nullptr ? -1 : (entry->plugin->control().isOn() ? 1 : 0);
}

juce::String PluginInsertSet::slotName (int slot) const
{
    const auto* entry = entryInSlot (slot);
    return entry == nullptr ? juce::String() : entry->plugin->control().name;
}

int PluginInsertSet::boardSwitchState (int bank, int bankSlot) const noexcept
{
    const auto* entry = entryOnSwitch (bank, bankSlot);
    return entry == nullptr ? -1 : (entry->plugin->control().isOn() ? 1 : 0);
}

juce::String PluginInsertSet::boardSwitchName (int bank, int bankSlot) const
{
    const auto* entry = entryOnSwitch (bank, bankSlot);
    return entry == nullptr ? juce::String() : entry->plugin->control().name;
}
} // namespace lm
