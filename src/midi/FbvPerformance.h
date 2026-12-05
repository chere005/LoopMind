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
    void setPedalPosition (float position) noexcept { pedal.store (position); }

    bool pressed (BoardSlot slot) const noexcept { return buttons[(size_t) slot].down.load(); }
    uint32_t presses (BoardSlot slot) const noexcept { return buttons[(size_t) slot].hits.load(); }

    /** Returns false for repeated high CC values before the physical switch is released. */
    bool press (const MidiMatch& hit, Action hold, int64_t deadline, int scene) noexcept
    {
        auto& button = buttons[(size_t) hit.mapping.boardSlot];
        if (hit.mapping.supportsHold())
        {
            if (button.down.load() && button.binding == hit.mapping.binding.pack())
                return false;

            button.binding = hit.mapping.binding.pack();
            button.down.store (true);
            button.held = hold != Action::Count ? Hold { deadline, hit.entry, hold, scene } : Hold {};
        }

        button.hits.fetch_add (1);
        return true;
    }

    void release (BoardSlot slot, MidiBinding binding) noexcept
    {
        auto& button = buttons[(size_t) slot];
        if (button.binding == binding.pack())
        {
            button.down.store (false);
            button.held = {};
        }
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
                fire (event.action, event.scene);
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
    std::atomic<float> pedal { 0.0f };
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
