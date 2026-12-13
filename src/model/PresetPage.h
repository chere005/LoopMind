#pragma once

#include "FxPresetData.h"
#include "../midi/BoardStomps.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <vector>

// The preset page the four preset switches recall (hold STOMP / MODULATION / DELAY / REVERB):
// the preset list (factory, then user) in pages of four. Header only, in the shared code
// (cmake/LoopMindShared.cmake): the app's BoardController and the Pedalboard plugin both use it,
// so the switches, their names and the marked switch agree everywhere.
namespace lm::PresetPage
{
constexpr int kSize = BoardStomps::kNumPresetSwitches;

/** Pages of `presetCount` presets (always at least one). */
inline int pageCount (int presetCount) noexcept
{
    return std::max (1, (presetCount + kSize - 1) / kSize);
}

/** The page a preset index is on, or -1 (no preset: a custom sound). */
inline int pageOf (int index) noexcept
{
    return index < 0 ? -1 : index / kSize;
}

/** The list index switch `slot` (0..3) recalls on `page`, or -1 (the page has fewer). */
inline int indexFor (int presetCount, int page, int slot) noexcept
{
    if (slot < 0 || slot >= kSize || page < 0)
        return -1;
    const auto index = page * kSize + slot;
    return index < presetCount ? index : -1;
}

/** What the four preset switches recall on a page, and which of them holds the current preset. */
struct Slots
{
    int page = 0;
    int pages = 1;
    int current = -1;                                   // list index of the current preset, -1: none
    std::array<int, kSize> index { -1, -1, -1, -1 };    // list index per switch, -1: empty slot
    std::array<juce::String, kSize> name;               // the preset's name per switch (empty: empty slot)
    int selected = -1;                                  // the switch (0..3) whose preset is the current one, -1: none here

    /** The page the current preset is on, or -1. */
    int currentPage() const noexcept { return pageOf (current); }
    /** The current preset is on another page than the one the switches recall. */
    bool currentElsewhere() const noexcept { return current >= 0 && selected < 0; }
    bool operator== (const Slots& other) const
    {
        return page == other.page && pages == other.pages && current == other.current && index == other.index
            && name == other.name && selected == other.selected;
    }
    bool operator!= (const Slots& other) const { return ! (*this == other); }
};

/** The switches of `page` (clamped to the list) given the list and the current preset's index. */
inline Slots slots (const std::vector<FxPreset>& presets, int page, int current)
{
    Slots s;
    const auto count = (int) presets.size();
    s.pages = pageCount (count);
    s.page = juce::jlimit (0, s.pages - 1, page);
    s.current = current >= 0 && current < count ? current : -1;
    for (int slot = 0; slot < kSize; ++slot)
    {
        const auto index = indexFor (count, s.page, slot);
        s.index[(size_t) slot] = index;
        s.name[(size_t) slot] = index >= 0 ? presets[(size_t) index].name : juce::String();
        if (index >= 0 && index == s.current)
            s.selected = slot;
    }
    return s;
}

/** The marker the switch holding the current preset wears in its hold line. */
inline juce::String marker() { return juce::String::fromUTF8 ("\xe2\x96\xb6 "); }   // "▶ "

/** A preset switch's hold line: "hold: Clean", "hold: ▶ Clean" (the current preset), or
    "hold: preset 3" when the page has no preset in that slot. */
inline juce::String holdText (const Slots& s, int slot)
{
    if (slot < 0 || slot >= kSize)
        return {};
    if (s.index[(size_t) slot] < 0)
        return "hold: preset " + juce::String (slot + 1);
    return "hold: " + (slot == s.selected ? marker() : juce::String()) + s.name[(size_t) slot];
}
} // namespace lm::PresetPage
