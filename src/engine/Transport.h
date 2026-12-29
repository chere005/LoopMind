#pragma once

#include "Types.h"
#include <cstdint>

namespace lm
{
/** Tempo grid maths. Pure functions of (sample rate, tempo, time signature, grid origin)
    so they can be unit tested and used identically by the audio thread and the UI. */
struct TempoGrid
{
    double sampleRate = 48000.0;
    double bpm = 120.0;          // quarter notes per minute
    int numerator = 4;
    int denominator = 4;
    int64_t origin = 0;          // transport sample where beat 0 of bar 0 sits

    double beatLength() const noexcept;   // samples per beat (beat = 1/denominator note)
    double barLength() const noexcept;    // samples per bar

    /** First grid point >= pos for a grid of the given unit length (in samples). */
    int64_t ceilToGrid (int64_t pos, double unit) const noexcept;

    /** Index of the grid point at or after pos and its position. */
    int64_t beatIndexAtOrAfter (int64_t pos, int64_t& beatPos) const noexcept;
    int64_t beatPosition (int64_t beatIndex) const noexcept;

    /** Tempo that makes `bars` bars last exactly `lengthSamples`. */
    static double bpmForLength (double sampleRate, int64_t lengthSamples, int bars,
                                int numerator, int denominator) noexcept;

    /** Bar count used to derive the tempo from the first free-mode loop when the user chose
        "auto": the smallest power of two giving a tempo >= 70 BPM. */
    static int autoBarsForLength (double sampleRate, int64_t lengthSamples,
                                  int numerator, int denominator) noexcept;

    /** The tempo free mode plays a loop of this length at: the one nearest `wanted` that gives it
        whole bars. `wanted` 0 (a scene whose tempo is not known yet): the automatic bar count. */
    static double freeTempo (double sampleRate, int64_t lengthSamples, double wanted,
                             int numerator, int denominator) noexcept;
};
} // namespace lm
