#pragma once

#include "Instrument.h"

#include <algorithm>
#include <array>
#include <cstdint>

namespace lm
{
/** Shared fields of every instrument voice. */
struct VoiceBase
{
    int note = -1;
    bool active = false;
    bool keyDown = false;
    bool sustained = false;     // key up while the sustain pedal holds it
    bool dying = false;         // stolen / re-struck: fading out fast
    uint32_t age = 0;
    float fade = 1.0f, fadeStep = 0.0f;

    void beginFade (float seconds, double sampleRate) noexcept
    {
        dying = true;
        fadeStep = 1.0f / (float) std::max (1.0, (double) seconds * sampleRate);
    }
    /** Per-sample gain of a dying voice; the voice ends when it reaches 0. */
    float nextFade() noexcept
    {
        if (! dying)
            return 1.0f;
        fade = std::max (0.0f, fade - fadeStep);
        return fade;
    }
    void resetBase (int newNote, uint32_t newAge) noexcept
    {
        note = newNote;
        active = true;
        keyDown = true;
        sustained = false;
        dying = false;
        fade = 1.0f;
        age = newAge;
    }
};

/** Note allocation, sustain pedal and voice stealing over a fixed voice array.

    Voice must derive from VoiceBase and provide release() (key up: start the natural
    release) and loudness() (a rough current level, used to pick the quietest victim).
    At most `limit` voices sound at once; a note beyond that steals one (released notes
    first, quietest first, then the oldest held note), which fades out over kStealFade on
    one of the spare slots. Re-striking a sounding note fades the old voice too. */
template <typename Voice, int Slots = kInstrumentVoiceSlots>
class VoicePool
{
public:
    static constexpr float kStealFade = 0.004f;
    static constexpr float kRestrikeFade = 0.03f;

    std::array<Voice, (size_t) Slots> voices {};
    int limit = kInstrumentVoiceLimit;
    double sampleRate = 48000.0;

    Voice& allocate (int note) noexcept
    {
        for (auto& v : voices)
            if (v.active && ! v.dying && v.note == note)
                v.beginFade (kRestrikeFade, sampleRate);

        int sounding = 0;
        for (auto& v : voices)
            sounding += (v.active && ! v.dying) ? 1 : 0;

        if (sounding >= limit)
            if (auto* victim = pickVictim())
                victim->beginFade (kStealFade, sampleRate);

        Voice* free = nullptr;
        for (auto& v : voices)
            if (! v.active)
            {
                free = &v;
                break;
            }
        if (free == nullptr)
        {
            // every slot busy (a burst of steals): reuse the most faded voice
            for (auto& v : voices)
                if (free == nullptr || (v.dying && (! free->dying || v.fade < free->fade))
                     || (! free->dying && ! v.dying && v.age < free->age))
                    free = &v;
        }
        free->resetBase (note, ++clock);
        return *free;
    }

    void noteOff (int note, bool sustainDown) noexcept
    {
        for (auto& v : voices)
            if (v.active && v.keyDown && v.note == note)
            {
                v.keyDown = false;
                if (sustainDown)
                    v.sustained = true;
                else
                    v.release();
            }
    }

    void sustain (bool down) noexcept
    {
        if (down)
            return;
        for (auto& v : voices)
            if (v.active && v.sustained && ! v.keyDown)
            {
                v.sustained = false;
                v.release();
            }
    }

    int countSounding() const noexcept
    {
        int n = 0;
        for (const auto& v : voices)
            n += (v.active && ! v.dying) ? 1 : 0;
        return n;
    }

    bool anyKeyDown() const noexcept
    {
        for (const auto& v : voices)
            if (v.active && ! v.dying && v.keyDown)
                return true;
        return false;
    }

    void killAll() noexcept
    {
        for (auto& v : voices)
            v.active = false;
    }

    /** All sound off without a click: every voice fades out over kStealFade. */
    void fadeAll() noexcept
    {
        for (auto& v : voices)
            if (v.active && ! v.dying)
                v.beginFade (kStealFade, sampleRate);
    }

private:
    Voice* pickVictim() noexcept
    {
        Voice* best = nullptr;
        auto rank = [] (const Voice& v) { return v.keyDown ? 2 : (v.sustained ? 1 : 0); };
        for (auto& v : voices)
        {
            if (! v.active || v.dying)
                continue;
            if (best == nullptr)
            {
                best = &v;
                continue;
            }
            const auto rv = rank (v), rb = rank (*best);
            if (rv < rb)
                best = &v;
            else if (rv == rb)
            {
                if (rv == 2 ? v.age < best->age : v.loudness() < best->loudness())
                    best = &v;
            }
        }
        return best;
    }

    uint32_t clock = 0;
};
} // namespace lm
