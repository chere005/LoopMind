#include "PerformancePanels.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"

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
    if (action == Action::ToggleMetronome)
        return clickCommandLabel (engine.transport());
    if (action == Action::PrevScene) return "Prev Scene";
    if (action == Action::NextScene) return "Next Scene";
    if (action == Action::LaunchScene) return "Launch Scene";
    if (action == Action::StopTrack) return "Stop Track";
    if (action < Action::CycleTrack1 || action > Action::CycleTrack4)
        return targetName (target);

    const auto track = (int) action - (int) Action::CycleTrack1;
    const auto& transport = engine.transport();
    if (track >= transport.numTracks.load())
        return "No track";
    return loopCommandLabel (engine.slotStatus (track, transport.selectedScene.load()));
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
        BoardSlot::A, BoardSlot::B, BoardSlot::C, BoardSlot::D, BoardSlot::Reverb, BoardSlot::Tap,
        BoardSlot::Function1, BoardSlot::Function2, BoardSlot::BankUp, BoardSlot::BankDown,
        BoardSlot::Stomp, BoardSlot::Modulation, BoardSlot::Delay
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
        g.setFont (monoFont (12.0f));
        g.drawFittedText (juce::String::fromUTF8 (boardSlotInfo (slot).label), text.removeFromTop (16),
                          juce::Justification::centred, 1);
        g.setColour (Palette::text);
        g.setFont (uiFont (14.0f, true));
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

TrackInspector::TrackInspector (Engine& e, ProjectInfo& p) : engine (e), project (p)
{
    edit.setWantsKeyboardFocus (false);
    edit.onClick = [this] { if (onEdit) onEdit(); };
    addAndMakeVisible (edit);
}

void TrackInspector::resized()
{
    edit.setBounds (getLocalBounds().reduced (16, 14).withTrimmedTop (93).removeFromTop (35));
}

void TrackInspector::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawVerticalLine (0, 0.0f, (float) getHeight());
    auto area = getLocalBounds().reduced (16, 14);

    const auto track = engine.transport().selectedTrack.load();
    const auto scene = engine.transport().selectedScene.load();
    const bool sceneOverride = project.sceneTrackFx[(size_t) track][(size_t) scene].has_value();
    g.setColour (Palette::track (track));
    g.setFont (monoFont (12.0f));
    g.drawText (sceneOverride ? "SCENE FX" : "SHARED TRACK FX", area.removeFromTop (21), juce::Justification::centredLeft);
    g.setColour (Palette::text);
    g.setFont (uiFont (22.0f, true));
    g.drawFittedText (project.trackNames[(size_t) track], area.removeFromTop (41), juce::Justification::centredLeft, 1);

    const auto* chain = sceneOverride ? engine.getSceneTrackChain (track, scene) : engine.getTrackChain (track);
    const auto latency = chain != nullptr ? chain->latencySamples() : 0;
    g.setColour (Palette::textDim);
    g.setFont (monoFont (13.0f));
    g.drawFittedText ("Chain latency  " + juce::String (latency) + " samples", area.removeFromTop (21),
                      juce::Justification::centredLeft, 1);

    area.removeFromTop (56);
    const auto& effects = project.trackFxForScene (track, scene);
    auto card = area.removeFromTop (effects.empty() ? 76 : 30 * (int) effects.size() + 30);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (card.toFloat(), 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (card.toFloat(), 8.0f, 1.0f);
    card.reduce (12, 10);
    g.setColour (Palette::text);
    g.setFont (uiFont (15.0f, true));
    if (effects.empty())
        g.drawText ("No effects loaded", card.removeFromTop (23), juce::Justification::centredLeft);
    const auto* live = dynamic_cast<const MixerFxStack*> (chain);
    for (int i = 0; i < (int) effects.size(); ++i)
    {
        const auto& stored = effects[(size_t) i];
        const auto effect = live != nullptr ? live->readSlot (i).value_or (stored) : stored;
        g.setColour (effect.bypassed ? Palette::textDim : Palette::text);
        g.drawFittedText (fxTypeInfo (effect.type).name, card.removeFromTop (28), juce::Justification::centredLeft, 1);
    }
    g.setColour (Palette::textDim);
    g.setFont (uiFont (14.0f));
    g.drawFittedText (engine.trackParams (track).replayFx.load() ? "Replay FX on" : "Dry playback", card,
                      juce::Justification::centredLeft, 1);
}
} // namespace lm
