#include "PerformancePanels.h"
#include "../model/PedalboardLayout.h"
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
    tuner.setWantsKeyboardFocus (false);
    tuner.setMouseClickGrabsKeyboardFocus (false);
    addAndMakeVisible (tuner);
}

juce::PopupMenu BoardStrip::boardMenu() const
{
    // the press mode (MUTE / OVERDUB; also any control mapped to TogglePressMode), the full-screen board,
    // the tuner and the footer choice
    juce::PopupMenu menu;
    const bool mute = engine.pressMode() == PressMode::Mute;
    const auto item = [] (int id, const juce::String& text, const juce::String& keys = {}, bool ticked = false)
    {
        juce::PopupMenu::Item i (text);
        i.itemID = kBoardMenuBase + id;
        i.shortcutKeyDescription = keys;
        i.isTicked = ticked;
        return i;
    };
    menu.addItem (item (3, "Show the board full screen", "B"));
    menu.addItem (item (4, "Tuner", "H: TAP"));
    menu.addSectionHeader ("A track press on a playing loop");
    menu.addItem (item (1, "MUTE: mute it, the next press unmutes it in phase", {}, mute));
    menu.addItem (item (2, "OVERDUB: overdub it, the next press plays it", {}, ! mute));
    menu.addSectionHeader ("Footer board");
    for (int f = 0; f < (int) FooterBoard::Count; ++f)
        menu.addItem (item (10 + f, footerBoardName ((FooterBoard) f), {}, footerChoice == (FooterBoard) f));
    return menu;
}

void BoardStrip::boardMenuChosen (int result)
{
    result -= kBoardMenuBase;
    if (result == 1 || result == 2)
        engine.setPressMode (result == 1 ? PressMode::Mute : PressMode::Overdub);
    if (result == 3 && onBoard)
        onBoard();
    if (result == 4 && onTuner)
        onTuner();
    if (result >= 10 && result < 10 + (int) FooterBoard::Count && onFooterChoice)
        onFooterChoice ((FooterBoard) (result - 10));
    refresh();
}

juce::Rectangle<int> BoardStrip::switchBounds (BoardSlot slot) const
{
    return getLocalArea (&diagram, diagram.slotBounds (slot).reduced (2));
}

BoardSlot BoardStrip::switchAt (juce::Point<int> point) const
{
    if (onBoardSlot)
        for (int i = 0; i < kNumBoardSlots; ++i)
        {
            const auto slot = (BoardSlot) i;
            if (! boardSlotInfo (slot).continuous && switchBounds (slot).contains (point))
                return slot;
        }
    return BoardSlot::None;
}

void BoardStrip::mouseMove (const juce::MouseEvent& e)
{
    const auto slot = switchAt (e.getPosition());
    diagram.setHighlighted (slot);
    const bool clickable = slot != BoardSlot::None || (onToggleBoardMode && modeBadge.contains (e.getPosition()));
    setMouseCursor (clickable ? juce::MouseCursor::PointingHandCursor : juce::MouseCursor::NormalCursor);
}

void BoardStrip::mouseExit (const juce::MouseEvent&)
{
    diagram.setHighlighted (BoardSlot::None);
    setMouseCursor (juce::MouseCursor::NormalCursor);
}

void BoardStrip::mouseDown (const juce::MouseEvent& e)
{
    if (! e.mods.isLeftButtonDown() || e.mods.isPopupMenu() || heldSlot != BoardSlot::None)
        return;
    heldSlot = switchAt (e.getPosition());
    if (heldSlot != BoardSlot::None)
        onBoardSlot (heldSlot, true);
}

void BoardStrip::releaseSwitch()
{
    const auto slot = heldSlot;
    heldSlot = BoardSlot::None;
    if (slot != BoardSlot::None && onBoardSlot)
        onBoardSlot (slot, false);
}

void BoardStrip::visibilityChanged()
{
    if (! isShowing())
        releaseSwitch();
}

void BoardStrip::mouseUp (const juce::MouseEvent& e)
{
    // Release the original switch even after dragging outside its bounds.
    if (heldSlot != BoardSlot::None)
        releaseSwitch();
    else if (modeBadge.contains (e.getPosition()) && e.mouseWasClicked() && ! e.mods.isPopupMenu() && onToggleBoardMode)
        onToggleBoardMode();
}

void BoardStrip::refresh()
{
    repaint();
}

void BoardStrip::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::line);
    g.drawHorizontalLine (0, 0.0f, (float) getWidth());

    // The board mode and current A-D page are boxed at the right of the headline.
    auto line = headline;
    const auto font = uiFont ((float) headline.getHeight() * 0.8f, true);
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

    g.setColour (engine.appMode() == AppMode::Song ? Palette::recording : Palette::accent);
    drawFitted (g, liveHeadline (engine, controller), line, juce::Justification::centredLeft, 1);

}

void BoardStrip::resized()
{
    auto r = getLocalBounds().reduced (10, 6);
    auto top = r.removeFromTop (juce::jlimit (30, 46, getHeight() / 7));
    if (performHeight > 0)
    {
        const auto h = PedalboardLayout::compute (getWidth(), performHeight).header;
        top = { h.x, h.y, h.w, h.h };
    }
    tuner.setBounds (top.removeFromRight (96).reduced (0, 3));
    top.removeFromRight (10);
    headline = top;
    r.removeFromTop (4);
    diagram.setBounds (performHeight > 0 ? getLocalBounds() : r);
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

    // An instrument track has effects of its own. An audio track has none: the looper's one
    // chain sits on the board's input, and the loops recorded from it carry its sound.
    const auto track = engine.transport().selectedTrack.load();
    const bool instrument = engine.getTrackInstrument (track) != nullptr;
    const auto board = engine.boardInput();
    auto inputName = "In " + juce::String (board.channel + 1);
    if (board.stereo)
        inputName << "/" << juce::String (board.channel + 2);
    g.setColour (instrument ? Palette::track (track) : Palette::accent);
    g.setFont (uiFont (Type::caption, true));
    g.drawText (instrument ? "INSTRUMENT FX" : "INPUT FX", area.removeFromTop (21), juce::Justification::centredLeft);
    g.setColour (Palette::text);
    g.setFont (uiFont (Type::title, true));
    drawFitted (g, instrument ? project.trackNames[(size_t) track] : "Pedalboard on " + inputName, area.removeFromTop (41),
                juce::Justification::centredLeft, 1);

    const auto* chain = instrument ? engine.getTrackChain (track) : engine.getInputChain();
    const auto latency = instrument ? (chain != nullptr ? chain->latencySamples() : 0) : engine.boardLatencySamples();
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small));
    drawFitted (g, "Chain latency  " + juce::String (latency) + " samples", area.removeFromTop (21), juce::Justification::centredLeft, 1);

    area.removeFromTop (56);
    // the chain in order, the effects that are on (live: board switches included)
    const auto& effects = instrument ? project.trackFx[(size_t) track] : project.inputFx;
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
    const auto note = instrument ? juce::String (engine.trackParams (track).replayFx.load() ? "Replay FX on" : "Dry playback")
                    : engine.recordsBoardInput (track) ? "Loops record this sound"
                                                       : "Track " + juce::String (track + 1) + " records another input, dry";
    drawFitted (g, note, card, juce::Justification::centredLeft, 1);
}
} // namespace lm
