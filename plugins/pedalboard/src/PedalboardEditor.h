#pragma once

#include "PedalboardProcessor.h"

#include "ui/LoopMindLookAndFeel.h"
#include "model/PedalboardLayout.h"
#include "model/PresetPage.h"

namespace lm
{
/** The plugin's window: the app's PEDALBOARD screen (the same layout, tiles and colours: twelve
    footswitches in the board's three rows, the display, the expression pedal and the rack of
    effects on no switch) with, above it, what only a plugin needs: whether this instance is LIVE,
    the FBV's direct port, and the NAM capture. Click a switch to switch the effect (and make this
    instance live), its name badge chooses what it does, EDIT (or right-click) opens the effect's
    settings; the header holds the preset list, Import / Export (the app's preset files) and the
    FBV mapping. */
class PedalboardEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit PedalboardEditor (PedalboardProcessor&);
    ~PedalboardEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    void mouseDown (const juce::MouseEvent&) override;
    void mouseDrag (const juce::MouseEvent&) override;
    void mouseUp (const juce::MouseEvent&) override;

    static constexpr int kWidth = 1000, kHeight = 690, kBarHeight = 46;

private:
    class Tile;
    class RackChip;
    class EffectPanel;
    friend class Tile;
    friend class RackChip;

    void timerCallback() override;
    void layoutChildren();
    void rebuildRack();
    void showPresetMenu();
    void showNamMenu();
    void showMappingMenu();
    void showAssignMenu (BoardSlot, juce::Component& target);
    void showEffectPanel (int effectCode, juce::Component& target);
    void importPreset();
    void exportPreset();
    void say (const juce::String& message);
    void goLive();
    void paintDisplay (juce::Graphics&) const;
    void paintPedal (juce::Graphics&) const;
    void movePedalTo (juce::Point<int>);
    juce::String statusLine() const;
    juce::String pedalValueText() const;

    PedalboardProcessor& owner;
    LoopMindLookAndFeel look;
    PedalboardLayout::Layout layout;
    juce::Rectangle<int> barArea, titleBox, pedalBox, wahBox, displayBox, stripBox, stripHeading, function2Box;

    juce::TextButton liveButton { "LIVE" };
    juce::ToggleButton listenToggle { "Listen to the FBV directly" };
    MenuButton namMenu { "NAM", MenuButton::Glyph::Chevron };
    MenuButton presetMenu { "Preset", MenuButton::Glyph::Chevron };
    juce::TextButton importButton { "Import preset..." }, exportButton { "Export preset..." };
    MenuButton mappingMenu { "FBV mapping", MenuButton::Glyph::Chevron };

    std::array<std::unique_ptr<Tile>, BoardStomps::kPedalboardSlots.size()> tiles;
    std::vector<std::unique_ptr<RackChip>> rack;
    std::vector<int> rackCodes;
    /** The page the preset holds (STOMP-REVERB) recall, by name, and the one holding the current
        preset: the processor's page math (PedalboardProcessor::timerCallback), made per tick. */
    PresetPage::Slots presetSlots;

    std::unique_ptr<juce::FileChooser> chooser;
    uint32_t shownRevision = 0, shownLive = 0;
    juce::String notice;
    juce::int64 noticeUntil = 0;
    bool draggingPedal = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PedalboardEditor)
};
} // namespace lm
