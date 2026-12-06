#include "PerformancePanels.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"

namespace lm
{
BoardStrip::BoardStrip (Engine& e, const BoardController& c) : engine (e), controller (c), diagram (e, false, &c)
{
    diagram.setCompact (true);
    addAndMakeVisible (diagram);
    tuner.setTooltip ("Open the guitar tuner (or hold TAP)");
    tuner.onClick = [this] { if (onTuner) onTuner(); };
    // the press mode (MUTE / OVERDUB, also hold BANK DOWN in LOOPER), the full-screen board
    // and the footer choice
    more.setTooltip ("Press mode (MUTE / OVERDUB), the board full screen (B), the footer board");
    more.onClick = [this] { showMoreMenu(); };
    for (auto* button : std::initializer_list<juce::Button*> { &tuner, &more })
    {
        button->setWantsKeyboardFocus (false);
        button->setMouseClickGrabsKeyboardFocus (false);
        addAndMakeVisible (button);
    }
}

void BoardStrip::setCompact (bool shouldBeCompact)
{
    if (compact == shouldBeCompact)
        return;
    compact = shouldBeCompact;
    diagram.setVisible (! compact);
    resized();
    repaint();
}

juce::PopupMenu BoardStrip::moreMenu() const
{
    juce::PopupMenu menu;
    const bool mute = engine.pressMode() == PressMode::Mute;
    menu.addSectionHeader ("A track press on a playing loop (hold BANK DOWN switches)");
    menu.addItem (1, "MUTE: mute it, the next press unmutes it in phase", true, mute);
    menu.addItem (2, "OVERDUB: overdub it, the next press plays it", true, ! mute);
    menu.addSeparator();
    juce::PopupMenu::Item board ("Show the board full screen");
    board.itemID = 3;
    board.shortcutKeyDescription = "B";
    menu.addItem (board);
    menu.addSectionHeader ("Footer board");
    for (int f = 0; f < (int) FooterBoard::Count; ++f)
        menu.addItem (10 + f, footerBoardName ((FooterBoard) f), true, footerChoice == (FooterBoard) f);
    return menu;
}

void BoardStrip::showMoreMenu()
{
    moreMenu().showMenuAsync (juce::PopupMenu::Options().withTargetComponent (more),
                              [safe = juce::Component::SafePointer<BoardStrip> (this)] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        if (result == 1 || result == 2)
            safe->engine.setPressMode (result == 1 ? PressMode::Mute : PressMode::Overdub);
        if (result == 3 && safe->onBoard)
            safe->onBoard();
        if (result >= 10 && result < 10 + (int) FooterBoard::Count && safe->onFooterChoice)
            safe->onFooterChoice ((FooterBoard) (result - 10));
        if (safe != nullptr)
            safe->refresh();
    });
}

void BoardStrip::mouseUp (const juce::MouseEvent& e)
{
    // the mode badge switches the board mode, like Tab or a FUNCTION 2 tap
    if (modeBadge.contains (e.getPosition()) && ! e.mouseWasDraggedSinceMouseDown() && onToggleBoardMode)
        onToggleBoardMode();
}

void BoardStrip::refresh()
{
    repaint();
}

void BoardStrip::paintPedal (juce::Graphics& g, juce::Rectangle<int> area) const
{
    // the expression pedal, as big as the line allows: what it plays now, its value, its position
    const auto pedal = controller.pedalReadout();
    const auto colour = pedal.target == "VOL" ? Palette::playing
                      : pedal.target == "WAH" ? Palette::overdubbing
                      : pedal.target == "WHAMMY" ? Palette::recording : Palette::selected;
    const auto body = area.toFloat().reduced (0.0f, 2.0f);
    g.setColour (Palette::panelLight);
    g.fillRoundedRectangle (body, 8.0f);
    g.setColour (colour.withAlpha (0.7f));
    g.drawRoundedRectangle (body, 8.0f, 1.5f);
    auto inner = area.reduced (12, 6);
    auto bar = inner.removeFromBottom (6).toFloat();
    g.setColour (Palette::background);
    g.fillRoundedRectangle (bar, 3.0f);
    g.setColour (colour);
    g.fillRoundedRectangle (bar.withWidth (bar.getWidth() * juce::jlimit (0.0f, 1.0f, pedal.position)), 3.0f);
    inner.removeFromBottom (2);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small, true));
    const auto label = inner.removeFromLeft (58);
    drawFitted (g, "PEDAL", label, juce::Justification::centredLeft, 1);
    g.setColour (colour);
    g.setFont (uiFont (juce::jlimit (16.0f, 30.0f, (float) inner.getHeight() * 0.85f), true));
    drawFitted (g, juce::String::fromUTF8 ("\xe2\x86\x92 ") + pedal.target + "  " + pedal.value, inner, juce::Justification::centredLeft, 1);
}

void BoardStrip::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());

    // the board mode (tap FUNCTION 2) and, in LOOPER, what A-D act on (hold BANK UP switches
    // tracks / scenes, tap BANK pages), boxed at the right of the headline
    auto line = headline;
    const auto font = uiFont ((float) headline.getHeight() * (compact ? 0.62f : 0.8f), true);
    auto modeText = boardModeText (engine);
    {
        // never squeezed: a long mode line gives up its trailing parts (LOOPER · A-D: TRACKS 1-4 · MUTE -> LOOPER)
        const auto separator = juce::String::fromUTF8 (" \xc2\xb7 ");
        const auto room = (float) (line.getWidth() * 3 / 5 - 36);
        while (modeText.contains (separator) && juce::GlyphArrangement::getStringWidth (font, modeText) > room)
            modeText = modeText.upToLastOccurrenceOf (separator, false, false);
    }
    const bool pedalboard = engine.fbv().mode() == BoardMode::Pedalboard;
    const auto modeColour = pedalboard ? Palette::accent : engine.boardSwitches().scenes ? Palette::overdubbing : Palette::playing;
    const auto modeWidth = juce::roundToInt (juce::GlyphArrangement::getStringWidth (font, modeText)) + 24;
    auto modeArea = line.removeFromRight (juce::jmin (modeWidth, line.getWidth() * 3 / 5));
    modeBadge = modeArea;
    line.removeFromRight (8);
    g.setColour (modeColour.withAlpha (0.18f));
    g.fillRoundedRectangle (modeArea.toFloat().reduced (0.0f, 2.0f), 6.0f);
    g.setColour (modeColour);
    g.setFont (font);
    drawFitted (g, modeText, modeArea.reduced (6, 0), juce::Justification::centred, 1);

    const auto live = controller.liveTrack();
    g.setColour (engine.appMode() == AppMode::Song ? Palette::recording : Palette::track (live));
    drawFitted (g, liveHeadline (engine, controller), line, juce::Justification::centredLeft, 1);

    if (compact && ! pedalArea.isEmpty())
        paintPedal (g, pedalArea);
}

void BoardStrip::resized()
{
    auto r = getLocalBounds().reduced (10, compact ? 8 : 6);
    auto top = compact ? r : r.removeFromTop (juce::jlimit (30, 46, getHeight() / 7));
    more.setBounds (top.removeFromRight (compact ? 52 : 56).reduced (0, 3));
    top.removeFromRight (6);
    tuner.setBounds (top.removeFromRight (96).reduced (0, 3));
    top.removeFromRight (10);
    pedalArea = {};
    if (compact)
    {
        // the pedal readout (the full board draws its pedal)
        pedalArea = top.removeFromRight (juce::jlimit (200, 300, top.getWidth() / 4));
        top.removeFromRight (10);
    }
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
    g.setFont (uiFont (Type::caption, true));
    g.drawText (sceneOverride ? "SCENE FX" : "SHARED TRACK FX", area.removeFromTop (21), juce::Justification::centredLeft);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::title, true));
    drawFitted (g, project.trackNames[(size_t) track], area.removeFromTop (41), juce::Justification::centredLeft, 1);

    const auto* chain = sceneOverride ? engine.getSceneTrackChain (track, scene) : engine.getTrackChain (track);
    const auto latency = chain != nullptr ? chain->latencySamples() : 0;
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small));
    drawFitted (g, "Chain latency  " + juce::String (latency) + " samples", area.removeFromTop (21), juce::Justification::centredLeft, 1);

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
    g.setFont (uiFont (Type::body, true));
    if (on.empty())
        g.drawText ("All effects off (dry)", card.removeFromTop (23), juce::Justification::centredLeft);
    for (const auto i : on)
        drawFitted (g, fxSlotLabel (effects, (size_t) i), card.removeFromTop (28), juce::Justification::centredLeft, 1);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::body));
    drawFitted (g, engine.trackParams (track).replayFx.load() ? "Replay FX on" : "Dry playback", card, juce::Justification::centredLeft, 1);
}
} // namespace lm
