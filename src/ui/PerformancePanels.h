#pragma once

#include "../engine/Engine.h"
#include "../model/Project.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class FootswitchStrip : public juce::Component
{
public:
    explicit FootswitchStrip (Engine&);
    void paint (juce::Graphics&) override;
    void resized() override;

    std::function<void()> onBoard, onTuner;

private:
    juce::String description (BoardSlot, BoardMode) const;

    Engine& engine;
    juce::TextButton board { "Board" }, tuner { "Tuner" };
};

class TrackInspector : public juce::Component
{
public:
    TrackInspector (Engine& e, ProjectInfo& p);
    void paint (juce::Graphics&) override;
    void resized() override;
    std::function<void()> onEdit;

private:
    Engine& engine;
    ProjectInfo& project;
    juce::TextButton edit { "Edit FX Stack" };
};
} // namespace lm
