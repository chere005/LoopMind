#pragma once

#include "MidiMapping.h"
#include "../engine/Fifo.h"
#include <algorithm>

namespace lm
{
/** Audio thread owns scheduling. The GUI reads the atomic board indicators. */
class FbvPerformance
{
public:
    BoardMode mode() const noexcept { return activeMode.load(); }
    void toggleMode() noexcept { activeMode.store (otherBoardMode (mode())); }
    void setMode (BoardMode m) noexcept { activeMode.store (m); }

    uint32_t overlayRequests() const noexcept { return overlayCount.load(); }
    void requestOverlay() noexcept { overlayCount.fetch_add (1); }

    uint32_t fxRequests() const noexcept { return fxCount.load(); }
    void requestFx() noexcept { fxCount.fetch_add (1); }

    uint32_t tunerRevision() const noexcept { return tunerVersion.load(); }
    bool tunerActive() const noexcept { return (tunerRevision() & 1u) != 0; }
    void setTunerActive (bool active) noexcept
    {
        if (active != tunerActive())
            tunerVersion.fetch_add (1);
    }

    bool toeActive() const noexcept { return toeActive (mode()); }
    bool toeActive (BoardMode m) const noexcept { return toe[(size_t) m].load(); }
    void setToeActive (BoardMode m, bool active) noexcept { toe[(size_t) m].store (active); }
    float pedalPosition() const noexcept { return pedal.load(); }
    /** The pedal's mode: false = VOL (the board's volume LED, CC35, power-up), true = WAH (CC34). */
    bool pedalWah() const noexcept { return wah.load(); }
    void setPedalWah (bool isWah) noexcept { wah.store (isWah); }
    /** What the pedal's WAH position plays (PedalAim::Wah unless a GAIN / WHAMMY / DLY TIME
        switch aimed it elsewhere). The audio thread sets it; the screen reads it. */
    PedalAim pedalAim() const noexcept { return aim.load(); }
    void setPedalAim (PedalAim target) noexcept { aim.store (target); }
    void setPedalPosition (float position) noexcept { pedal.store (position); }

    bool pressed (BoardSlot slot) const noexcept { return buttons[(size_t) slot].down.load(); }
    uint32_t presses (BoardSlot slot) const noexcept { return buttons[(size_t) slot].hits.load(); }

    /** Returns false for repeated high CC values before the physical switch is released.
        `track` is handed to the hold (the track a paged A-D switch acted on); `tap` (not
        Count) is a tap that waits for the release (tapWaitsForRelease). */
    bool press (const MidiMatch& hit, Action hold, int64_t deadline, int scene,
                int track = -1, Action tap = Action::Count) noexcept
    {
        auto& button = buttons[(size_t) hit.mapping.boardSlot];
        if (hit.mapping.supportsHold())
        {
            if (button.down.load() && button.binding == hit.mapping.binding.pack())
                return false;

            button.binding = hit.mapping.binding.pack();
            button.down.store (true);
            button.held = hold != Action::Count ? Hold { deadline, hit.entry, hold, scene, track, tap } : Hold {};
        }

        button.hits.fetch_add (1);
        return true;
    }

    /** The pending hold of `slot` fires no earlier than `deadline` (a press that started a
        recording: Engine::kRecordHoldSeconds). Nothing when no hold is pending. */
    void delayHold (BoardSlot slot, int64_t deadline) noexcept
    {
        if (slot == BoardSlot::None)
            return;
        auto& held = buttons[(size_t) slot].held;
        if (held.action != Action::Count && held.deadline != noDeadline)
            held.deadline = std::max (held.deadline, deadline);
    }

    /** Returns the tap that waited for this release (Action::Count: none, or its hold fired). */
    Action release (BoardSlot slot, MidiBinding binding) noexcept
    {
        if (slot == BoardSlot::None)
            return Action::Count;
        auto& button = buttons[(size_t) slot];
        auto tap = Action::Count;
        if (button.binding == binding.pack())
        {
            tap = button.held.tap;
            button.down.store (false);
            button.held = {};
        }
        return tap;
    }

    void resetButtons() noexcept
    {
        for (auto& button : buttons)
        {
            button.down.store (false);
            button.held = {};
        }
    }

    int64_t nextHold() const noexcept
    {
        int64_t next = noDeadline;
        for (const auto& button : buttons)
            if (button.held.deadline < next)
                next = button.held.deadline;
        return next;
    }

    template <typename Fire>
    void fireDue (int64_t sample, const MidiMapping& mapping, Fire&& fire) noexcept
    {
        for (auto& button : buttons)
        {
            if (button.held.deadline > sample)
                continue;

            const auto event = button.held;
            button.held = {};
            const auto current = mapping.getEntry (event.entry);
            if (current.used && current.valid && current.supportsHold()
                 && (int) current.boardSlot == &button - buttons.data()
                 && current.binding.pack() == button.binding)
                fire (event.action, event.scene, event.track);
        }
    }

private:
    static constexpr int64_t noDeadline = INT64_MAX;

    struct Hold
    {
        int64_t deadline = noDeadline;
        int entry = -1;
        Action action = Action::Count;
        int scene = 0;
        int track = -1;
        Action tap = Action::Count;
    };

    struct Button
    {
        std::atomic<bool> down { false };
        std::atomic<uint32_t> hits { 0 };
        uint32_t binding = 0;
        Hold held;
    };

    std::array<Button, kNumBoardSlots> buttons {};
    std::atomic<BoardMode> activeMode { BoardMode::Loop };
    std::atomic<uint32_t> overlayCount { 0 }, fxCount { 0 }, tunerVersion { 0 };
    std::array<std::atomic<bool>, 2> toe {};
    std::atomic<float> pedal { 1.0f };
    std::atomic<bool> wah { false };
    std::atomic<PedalAim> aim { PedalAim::Wah };
};

/** Selected raw input samples for the tuner worker, captured before monitoring is muted. */
class PitchTap
{
public:
    struct Chunk
    {
        std::array<float, 512> samples;
        int count = 0;
        uint32_t revision = 0;
        double sampleRate = 0;
    };

    void capture (const float* samples, int count, uint32_t revision, double sampleRate) noexcept
    {
        if (samples == nullptr || count <= 0 || chunks.getFreeSpace() == 0)
            return;

        Chunk chunk {};
        chunk.count = std::min (count, (int) chunk.samples.size());
        chunk.revision = revision;
        chunk.sampleRate = sampleRate;
        std::copy_n (samples, chunk.count, chunk.samples.begin());
        chunks.push (chunk);
    }

    bool pop (Chunk& chunk) noexcept { return chunks.pop (chunk); }

private:
    SpscFifo<Chunk, 48> chunks;
};
} // namespace lm
