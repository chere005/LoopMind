#include "PerformancePanels.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
FootswitchStrip::FootswitchStrip (Engine& e) : engine (e)
{
    board.setTooltip ("Show the footswitch diagram (B)");
    board.onClick = [this] { if (onBoard) onBoard(); };
    tuner.setTooltip ("Open the guitar tuner");
    tuner.onClick = [this] { if (onTuner) onTuner(); };
    for (auto* button : { &board, &tuner })
    {
        button->setWantsKeyboardFocus (false);
        addAndMakeVisible (button);
    }
}

juce::String FootswitchStrip::description (BoardSlot slot, BoardMode mode) const
{
    const auto& mapping = engine.mapping();
    const auto index = mapping.findBoardEntry (slot);
    const auto target = index < 0 ? defaultBoardTarget (slot, mode) : mapping.getEntry (index).targetFor (mode);
    if (target.isContinuous()) return targetName (target);

    const auto action = target.getAction();
    if (action < Action::CycleTrack1 || action > Action::CycleTrack4)
        return targetName (target);

    const auto track = (int) action - (int) Action::CycleTrack1;
    const auto& transport = engine.transport();
    if (track >= transport.numTracks.load())
        return "No track";
    const auto& clip = engine.slotStatus (track, transport.selectedScene.load());
    switch (clip.getState())
    {
        case ClipState::Recording:
        case ClipState::Overdubbing:
        case ClipState::Stopped:     return "Play";
        case ClipState::Playing:     return "Overdub";
        case ClipState::ArmedRecord: return "Cancel";
        case ClipState::Empty:       return "Record";
    }
    return {};
}

void FootswitchStrip::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());
    auto row = getLocalBounds().reduced (12, 9);
    row.removeFromRight (146);

    const auto mode = engine.fbv().mode();
    auto pill = row.removeFromLeft (62).reduced (1, 5);
    const auto colour = mode == BoardMode::Loop ? Palette::playing : Palette::overdubbing;
    g.setColour (colour.withAlpha (0.15f));
    g.fillRoundedRectangle (pill.toFloat(), 7.0f);
    g.setColour (colour);
    g.setFont (monoFont (17.0f));
    g.drawText (mode == BoardMode::Loop ? "LOOP" : "FX", pill, juce::Justification::centred);

    row.removeFromLeft (5);
    constexpr BoardSlot slots[] {
        BoardSlot::A, BoardSlot::B, BoardSlot::C, BoardSlot::D, BoardSlot::BankUp, BoardSlot::BankDown,
        BoardSlot::Function1, BoardSlot::Function2, BoardSlot::Stomp, BoardSlot::Modulation,
        BoardSlot::Delay, BoardSlot::Reverb, BoardSlot::Tap
    };
    const int columns = row.getWidth() >= 920 ? (int) std::size (slots) : 8;
    for (int i = 0; i < columns; ++i)
    {
        const auto slot = slots[i];
        const auto box = row.removeFromLeft (row.getWidth() / (columns - i)).reduced (2, 0);
        auto text = box.reduced (4, 3);
        g.setColour (Palette::panelLight);
        g.fillRoundedRectangle (box.toFloat(), 6.0f);
        g.setColour (i < 4 ? Palette::track (i) : Palette::textQuiet);
        g.setFont (monoFont (11.0f));
        g.drawFittedText (juce::String::fromUTF8 (boardSlotInfo (slot).label), text.removeFromTop (16),
                          juce::Justification::centred, 1);
        g.setColour (Palette::text);
        g.setFont (uiFont (12.0f, true));
        g.drawFittedText (description (slot, mode), text, juce::Justification::centred, 1);
    }
}

void FootswitchStrip::resized()
{
    auto row = getLocalBounds().reduced (12, 13);
    tuner.setBounds (row.removeFromRight (67));
    row.removeFromRight (5);
    board.setBounds (row.removeFromRight (67));
}

void TrackInspector::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawVerticalLine (0, 0.0f, (float) getHeight());
    auto area = getLocalBounds().reduced (16, 14);

    const auto track = engine.transport().selectedTrack.load();
    g.setColour (Palette::track (track));
    g.setFont (monoFont (12.0f));
    g.drawText ("FX CHAIN", area.removeFromTop (21), juce::Justification::centredLeft);
    g.setColour (Palette::text);
    g.setFont (uiFont (22.0f, true));
    g.drawFittedText (project.trackNames[(size_t) track], area.removeFromTop (41), juce::Justification::centredLeft, 1);

    auto* chain = engine.getTrackChain (track);
    const auto latency = chain != nullptr ? chain->latencySamples() : 0;
    g.setColour (Palette::textDim);
    g.setFont (monoFont (13.0f));
    g.drawFittedText ("Chain latency  " + juce::String (latency) + " samples", area.removeFromTop (21),
                      juce::Justification::centredLeft, 1);

    area.removeFromTop (13);
    auto card = area.removeFromTop (83);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (card.toFloat(), 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (card.toFloat(), 8.0f, 1.0f);
    card.reduce (12, 10);
    g.setColour (Palette::text);
    g.setFont (uiFont (15.0f, true));
    g.drawText (chain != nullptr ? "Input FX" : "No effects loaded", card.removeFromTop (25),
                juce::Justification::centredLeft);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (13.0f));
    g.drawFittedText (engine.trackParams (track).printFx.load() ? "Print FX on" : "Print FX off", card,
                      juce::Justification::centredLeft, 1);
}
} // namespace lm
