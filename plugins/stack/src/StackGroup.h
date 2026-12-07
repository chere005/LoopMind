#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <memory>

namespace lm
{
enum class StackRole { Loop = 0, Live = 1, Bus = 2 };

constexpr int kStackGroups = 8;
constexpr int kStackRoles = 3;

/** The values every instance in a group shares. */
struct StackValues
{
    float loopTrimDb = -1.5f;
    float liveTrimDb = 1.0f;
    float busTrimDb = 0.0f;
    float ceilingDb = -1.0f;
    bool limiterOn = true;
};

/** The editor's host notice. Shown only while `linkedCount` is 1 (this instance is alone in its
    group). A host known to run plugins out of process (AUHostingService) gets a statement; any
    other host the plugin cannot name gets a hint, because some hosts (Audacity) are unknown but
    run every plugin in one process and link fine. A known in-process host gets no notice. */
inline juce::String stackHostNotice (const juce::String& hostPath, bool hostUnknown, int linkedCount)
{
    if (linkedCount != 1)
        return {};
    if (hostPath.containsIgnoreCase ("AUHostingService"))
        return "Only this instance is linked. This host runs plugins in separate processes (AUHostingService), "
               "so Stack instances cannot link: set each instance by hand.";
    if (hostUnknown)
        return "Only this instance is linked. If other LoopMind Stack instances don't show up, your host may run "
               "each plugin in its own process; then each one works alone.";
    return {};
}

/** One group of linked Stack instances. All state is atomic: the audio thread never locks. */
class StackGroup
{
public:
    static constexpr int kSlots = 64;

    // Shared settings (read on the audio thread, written by any instance's editor).
    float loopTrimDb() const noexcept { return loopTrim.load (std::memory_order_relaxed); }
    float liveTrimDb() const noexcept { return liveTrim.load (std::memory_order_relaxed); }
    float busTrimDb() const noexcept { return busTrim.load (std::memory_order_relaxed); }
    float ceilingDb() const noexcept { return ceiling.load (std::memory_order_relaxed); }
    bool limiterOn() const noexcept { return limiter.load (std::memory_order_relaxed); }
    float trimDbFor (StackRole role) const noexcept;
    StackValues values() const noexcept;

    void setLoopTrimDb (float db) noexcept;
    void setLiveTrimDb (float db) noexcept;
    void setBusTrimDb (float db) noexcept;
    void setCeilingDb (float db) noexcept;
    void setLimiterOn (bool on) noexcept;

    /** Applies saved values only if nothing has set this group yet (first instance wins).
        A group whose last instance goes away is unseeded again (the next project's values apply). */
    bool seed (const StackValues& saved) noexcept;
    bool isSeeded() const noexcept { return seeded.load(); }
    uint32_t revision() const noexcept { return rev.load(); }

    // Instances. Lock-free; returns a slot index, or -1 when all slots are taken.
    int addInstance (StackRole role) noexcept;
    void removeInstance (int slot) noexcept;
    void setInstanceRole (int slot, StackRole role) noexcept;

    // Metering. publish* is audio-thread safe (relaxed atomic stores).
    void publishPeak (int slot, float peak) noexcept;
    void publishReduction (int slot, float reductionDb) noexcept;

    int count (StackRole role) const noexcept;
    int totalCount() const noexcept;
    float maxPeak (StackRole role) const noexcept;
    float busReductionDb() const noexcept;

    /** Defaults, unseeded, no instances. For tests. */
    void reset() noexcept;

private:
    struct Slot
    {
        std::atomic<int> role { -1 };   // -1 = free
        std::atomic<float> peak { 0.0f };
        std::atomic<float> reduction { 0.0f };
    };

    void changed() noexcept;

    std::atomic<float> loopTrim { StackValues{}.loopTrimDb };
    std::atomic<float> liveTrim { StackValues{}.liveTrimDb };
    std::atomic<float> busTrim { StackValues{}.busTrimDb };
    std::atomic<float> ceiling { StackValues{}.ceilingDb };
    std::atomic<bool> limiter { true };
    std::atomic<bool> seeded { false };
    std::atomic<uint32_t> rev { 0 };
    std::array<Slot, kSlots> slots;
};

/** The process-wide registry of the 8 groups (index 0..7, shown as 1..8). */
struct StackGroups
{
    static StackGroup& get (int index) noexcept;
};

/** What one instance saves: its group and role plus the group's values at that time. */
struct StackSettings
{
    int group = 0;
    StackRole role = StackRole::Loop;
    StackValues values;
};

std::unique_ptr<juce::XmlElement> stackSettingsToXml (const StackSettings& settings);
bool stackSettingsFromXml (const juce::XmlElement& xml, StackSettings& settings);
} // namespace lm
