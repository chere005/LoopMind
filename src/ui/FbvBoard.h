#pragma once

#include "../engine/Engine.h"
#include <juce_gui_basics/juce_gui_basics.h>
#include <optional>

namespace lm
{
/** Shared physical layout and live indicators for the board overlay and setup wizard. */
class FbvBoardDiagram : public juce::Component, private juce::Timer
{
public:
    explicit FbvBoardDiagram (Engine& engine, bool editing = false);
    void setMode (BoardMode mode);
    void setHighlighted (BoardSlot slot);
    juce::Rectangle<int> slotBounds (BoardSlot slot) const;
    void paint (juce::Graphics&) override;

private:
    void timerCallback() override;
    juce::Rectangle<int> innerBounds() const;

    Engine& engine;
    bool editing;
    BoardMode mode = BoardMode::Loop;
    BoardSlot highlight = BoardSlot::None;
    std::array<uint32_t, kNumBoardSlots> lastPress {};
    std::array<double, kNumBoardSlots> flashUntil {};
};

class FbvBoardOverlay : public juce::Component, private juce::Timer
{
public:
    explicit FbvBoardOverlay (Engine& engine);
    void paint (juce::Graphics&) override;
    void resized() override;
    void visibilityChanged() override;
    bool keyPressed (const juce::KeyPress&) override;

    std::function<void()> onClose;

private:
    void timerCallback() override;
    void select (BoardMode mode);

    Engine& engine;
    FbvBoardDiagram diagram;
    std::optional<BoardMode> preview;
    juce::Label heading, status;
    juce::TextButton loop { "LOOP" }, fx { "FX" }, close { "Close" };
};
} // namespace lm
