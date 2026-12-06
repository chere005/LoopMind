#pragma once

#include <juce_events/juce_events.h>

#include <functional>

namespace lm
{
/** How stem jobs and downloads hand results to the message thread. The default is
    juce::MessageManager::callAsync; tests (which run no message loop) pass their own queue. */
using StemPoster = std::function<void (std::function<void()>)>;

inline StemPoster defaultStemPoster()
{
    return [] (std::function<void()> f) { juce::MessageManager::callAsync (std::move (f)); };
}
} // namespace lm
