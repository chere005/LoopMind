#pragma once

#include <juce_core/juce_core.h>
#include <array>

namespace lm
{
/** Lock-free single-producer / single-consumer FIFO of trivially copyable items,
    built on juce::AbstractFifo. Storage is a fixed array: push/pop never allocate. */
template <typename T, int Capacity>
class SpscFifo
{
public:
    bool push (const T& item) noexcept
    {
        const auto scope = fifo.write (1);
        if (scope.blockSize1 > 0)
        {
            items[(size_t) scope.startIndex1] = item;
            return true;
        }
        return false;
    }

    bool pop (T& item) noexcept
    {
        const auto scope = fifo.read (1);
        if (scope.blockSize1 > 0)
        {
            item = items[(size_t) scope.startIndex1];
            return true;
        }
        return false;
    }

    int getNumReady() const noexcept   { return fifo.getNumReady(); }
    int getFreeSpace() const noexcept  { return fifo.getFreeSpace(); }

private:
    juce::AbstractFifo fifo { Capacity };
    std::array<T, (size_t) Capacity> items {};
};
} // namespace lm
