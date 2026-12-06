#include "PerformancePanels.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"

namespace lm
{
BoardStrip::BoardStrip (Engine& e, const BoardController& c) : engine (e), controller (c), diagram (e, false, &c)
{
    diagram.setCompact (true);
    addAndMakeVisible (diagram);
    board.setTooltip ("Show the board full screen (B)");
    board.onClick = [this] { if (onBoard) onBoard(); };
    tuner.setTooltip ("Open the guitar tuner (or hold TAP)");
    tuner.onClick = [this] { if (onTuner) onTuner(); };
    keys.setTooltip ("Show the MIDI keyboard: pads, knobs and faders and what they do (F8)");
    keys.onClick = [this] { if (onKeys) onKeys(); };
    for (auto* button : { &board, &tuner, &keys })
    {
        button->setWantsKeyboardFocus (false);
        addAndMakeVisible (button);
    }

    // Press: MUTE | OVERDUB (also hold BANK DOWN in LOOPER)
    pressMute.setTooltip ("A track press on a playing loop mutes it; the next press unmutes it in phase "
                          "(hold BANK DOWN switches; the clip's right-click menu still overdubs)");
    pressOverdub.setTooltip ("A track press on a playing loop overdubs; the next press plays it (hold BANK DOWN switches)");
    pressMute.setConnectedEdges (juce::Button::ConnectedOnRight);
    pressOverdub.setConnectedEdges (juce::Button::ConnectedOnLeft);
    pressMute.onClick = [this] { engine.setPressMode (PressMode::Mute); repaint(); };
    pressOverdub.onClick = [this] { engine.setPressMode (PressMode::Overdub); repaint(); };
    pressLabel.setJustificationType (juce::Justification::centredRight);
    pressLabel.setColour (juce::Label::textColourId, Palette::textDim);
    pressMute.setColour (juce::TextButton::buttonOnColourId, Palette::muted.darker (0.45f));
    pressOverdub.setColour (juce::TextButton::buttonOnColourId, Palette::overdubbing.darker (0.45f));
    for (juce::Component* child : std::initializer_list<juce::Component*> { &pressLabel, &pressMute, &pressOverdub })
    {
        child->setWantsKeyboardFocus (false);
        child->setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (child);
    }
}

void BoardStrip::mouseUp (const juce::MouseEvent& e)
{
    // the mode badge switches the board mode, like Tab or a FUNCTION 2 tap
    if (modeBadge.contains (e.getPosition()) && ! e.mouseWasDraggedSinceMouseDown() && onToggleBoardMode)
        onToggleBoardMode();
}

void BoardStrip::refresh()
{
    const bool mute = engine.pressMode() == PressMode::Mute;
    pressMute.setToggleState (mute, juce::dontSendNotification);
    pressOverdub.setToggleState (! mute, juce::dontSendNotification);
    repaint();
}

void BoardStrip::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());

    // the board mode (tap FUNCTION 2) and, in LOOPER, what A-D act on (hold BANK UP switches
    // tracks / scenes, tap BANK pages), boxed at the right of the headline
    auto line = headline;
    const auto font = uiFont ((float) headline.getHeight() * 0.8f, true);
    const auto modeText = boardModeText (engine);
    const bool pedalboard = engine.fbv().mode() == BoardMode::Pedalboard;
    const auto modeColour = pedalboard ? Palette::accent : engine.boardSwitches().scenes ? Palette::overdubbing : Palette::playing;
    auto modeArea = line.removeFromRight (juce::roundToInt (juce::GlyphArrangement::getStringWidth (font, modeText)) + 24);
    modeBadge = modeArea;
    line.removeFromRight (8);
    g.setColour (modeColour.withAlpha (0.18f));
    g.fillRoundedRectangle (modeArea.toFloat().reduced (0.0f, 2.0f), 6.0f);
    g.setColour (modeColour);
    g.setFont (font);
    g.drawFittedText (modeText, modeArea, juce::Justification::centred, 1);

    const auto live = controller.liveTrack();
    g.setColour (Palette::track (live));
    g.drawFittedText (liveHeadline (engine, controller), line, juce::Justification::centredLeft, 1);
}

void BoardStrip::resized()
{
    auto r = getLocalBounds().reduced (10, 6);
    auto top = r.removeFromTop (juce::jlimit (30, 46, getHeight() / 7));
    tuner.setBounds (top.removeFromRight (80).reduced (0, 3));
    top.removeFromRight (6);
    board.setBounds (top.removeFromRight (80).reduced (0, 3));
    top.removeFromRight (6);
    keys.setBounds (top.removeFromRight (80).reduced (0, 3));
    top.removeFromRight (10);
    pressOverdub.setBounds (top.removeFromRight (90).reduced (0, 3));
    pressMute.setBounds (top.removeFromRight (70).reduced (0, 3));
    pressLabel.setBounds (top.removeFromRight (56));
    headline = top;
    r.removeFromTop (4);
    diagram.setBounds (r);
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
    // the chain in order, the effects that are on (live: board switches included)
    const auto& effects = project.trackFxForScene (track, scene);
    const auto* live = dynamic_cast<const MixerFxStack*> (chain);
    std::vector<int> on;
    for (int i = 0; i < (int) effects.size(); ++i)
        if (! (live != nullptr ? live->readSlot (i).value_or (effects[(size_t) i]) : effects[(size_t) i]).bypassed)
            on.push_back (i);
    auto card = area.removeFromTop (on.empty() ? 76 : 30 * (int) on.size() + 30);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (card.toFloat(), 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (card.toFloat(), 8.0f, 1.0f);
    card.reduce (12, 10);
    g.setColour (Palette::text);
    g.setFont (uiFont (15.0f, true));
    if (on.empty())
        g.drawText ("All effects off (dry)", card.removeFromTop (23), juce::Justification::centredLeft);
    for (const auto i : on)
        g.drawFittedText (fxSlotLabel (effects, (size_t) i), card.removeFromTop (28), juce::Justification::centredLeft, 1);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (14.0f));
    g.drawFittedText (engine.trackParams (track).replayFx.load() ? "Replay FX on" : "Dry playback", card,
                      juce::Justification::centredLeft, 1);
}
} // namespace lm
