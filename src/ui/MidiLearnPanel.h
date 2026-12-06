#pragma once

#include "../engine/Engine.h"
#include "../midi/FbvShortboard.h"

#include <juce_gui_basics/juce_gui_basics.h>
#include <array>
#include <memory>

namespace lm
{
class BoardView;
class ActionListView;

/** MIDI learn: an FBV Shortboard MkII view (laid out like the board, with a guided setup
    wizard) and a generic list of every action / continuous target. */
class MidiLearnPanel : public juce::Component,
                       private juce::Timer
{
public:
    explicit MidiLearnPanel (Engine& e);
    ~MidiLearnPanel() override;

    void resized() override;
    void paint (juce::Graphics&) override;

    /** Fired after every learn and edit (the owner saves the settings right away). */
    std::function<void()> onMappingChanged;

    /** Open the FBV tab and start the setup wizard (first run: `reason` explains why). */
    void startBoardWizard (const juce::String& reason = {});

    // shared helpers
    static void fillTargetCombo (juce::ComboBox& box, bool continuous);
    static juce::String bindingText (const MappingEntry& e);

private:
    void timerCallback() override;
    void mappingChanged();

    Engine& engine;
    juce::TabbedComponent tabs { juce::TabbedButtonBar::TabsAtTop };
    std::unique_ptr<BoardView> board;
    std::unique_ptr<ActionListView> list;
    juce::Label status;
    uint32_t lastBlocks = 0;
    int idleTicks = 0;

    friend class BoardView;
    friend class ActionListView;
};
} // namespace lm
