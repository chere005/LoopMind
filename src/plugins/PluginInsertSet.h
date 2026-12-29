#pragma once

#include "HostedPlugin.h"
#include "../engine/FxInserts.h"

#include <memory>
#include <vector>

namespace lm
{
/** The user plugins of one audio path, in insert-point order (src/engine/FxInserts.h). An
    immutable set: PluginRack builds a new one for every change and swaps it into the engine;
    the HostedPlugin instances are shared with the previous set (prepare is idempotent). */
class PluginInsertSet final : public FxInserts
{
public:
    struct Entry
    {
        std::shared_ptr<HostedPlugin> plugin;
        InsertPoint point = InsertPoint::End;
        int slot = 0;   // index in the strip's slot list (reported by FBV presses)
    };

    explicit PluginInsertSet (std::vector<Entry> entries);

    void prepare (double sampleRate, int maxBlock) override;
    void restart (double sampleRate, int maxBlock, bool offline) override;
    bool failed() const noexcept override;
    void processPoint (int point, float* const* channels, int numChannels, int numSamples) noexcept override;
    int latencySamples() const noexcept override { return latency; }
    void setHostTempo (double bpm) noexcept override;

    int toggleBoardSwitch (int bank, int bankSlot) noexcept override;
    int boardSwitchState (int bank, int bankSlot) const noexcept override;
    juce::String boardSwitchName (int bank, int bankSlot) const override;
    int toggleSlot (int slot) noexcept override;
    int slotState (int slot) const noexcept override;
    juce::String slotName (int slot) const override;

    const std::vector<Entry>& getEntries() const noexcept { return entries; }

    /** The switch number a PluginSlotControl stores for an effects-bank press, or -1. */
    static int switchCode (int bank, int bankSlot) noexcept;

private:
    const Entry* entryOnSwitch (int bank, int bankSlot) const noexcept;
    const Entry* entryInSlot (int slot) const noexcept;
    static int flip (const Entry&) noexcept;

    std::vector<Entry> entries;
    int latency = 0;
};
} // namespace lm
