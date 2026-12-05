#pragma once

#include "../engine/Engine.h"

#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class TunerOverlay : public juce::Component, private juce::Timer
{
public:
    explicit TunerOverlay (Engine&);
    ~TunerOverlay() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;

    std::function<void()> onClose;

private:
    class Worker;
    void timerCallback() override;

    juce::TextButton close { "Close tuner" };
    std::unique_ptr<Worker> worker;
    float pitch = 0.0f;
};
} // namespace lm
