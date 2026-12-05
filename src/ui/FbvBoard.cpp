#include "FbvBoard.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
juce::Rectangle<int> place (juce::Rectangle<int> rect, BoardRect relative)
{
    return { rect.getX() + juce::roundToInt (relative.x * (float) rect.getWidth()),
             rect.getY() + juce::roundToInt (relative.y * (float) rect.getHeight()),
             juce::roundToInt (relative.w * (float) rect.getWidth()),
             juce::roundToInt (relative.h * (float) rect.getHeight()) };
}

juce::Colour modeColour (BoardMode mode)
{
    return mode == BoardMode::Loop ? Palette::playing : Palette::overdubbing;
}
}

FbvBoardDiagram::FbvBoardDiagram (Engine& e, bool forEditing) : engine (e), editing (forEditing)
{
    for (int i = 0; i < kNumBoardSlots; ++i)
        lastPress[(size_t) i] = engine.fbv().presses ((BoardSlot) i);
    setInterceptsMouseClicks (false, false);
    startTimerHz (30);
}

void FbvBoardDiagram::setMode (BoardMode value)
{
    if (mode != value)
    {
        mode = value;
        repaint();
    }
}

void FbvBoardDiagram::setHighlighted (BoardSlot slot)
{
    if (highlight != slot)
    {
        highlight = slot;
        repaint();
    }
}

juce::Rectangle<int> FbvBoardDiagram::innerBounds() const
{
    return getLocalBounds().reduced (12, 12).withTrimmedBottom (24);
}

juce::Rectangle<int> FbvBoardDiagram::slotBounds (BoardSlot slot) const
{
    const auto& info = boardSlotInfo (slot);
    return place (innerBounds(), { info.x, info.y, info.w, info.h });
}

void FbvBoardDiagram::timerCallback()
{
    const bool showing = isShowing();
    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < kNumBoardSlots; ++i)
    {
        const auto count = engine.fbv().presses ((BoardSlot) i);
        if (count != lastPress[(size_t) i])
        {
            lastPress[(size_t) i] = count;
            flashUntil[(size_t) i] = showing ? now + 240.0 : 0.0;
        }
    }
    if (showing)
        repaint();
}

void FbvBoardDiagram::paint (juce::Graphics& g)
{
    const auto housing = getLocalBounds().toFloat().reduced (1.0f);
    g.setColour (Palette::background);
    g.fillRoundedRectangle (housing, 16.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (housing, 16.0f, 1.5f);

    auto display = place (innerBounds(), boardDisplayArea()).reduced (5, 3);
    g.setColour (modeColour (mode).withAlpha (0.13f));
    g.fillRoundedRectangle (display.toFloat(), 8.0f);
    auto displayText = display.reduced (8, 5);
    const auto live = engine.fbv().mode();
    const auto statusColour = modeColour (mode);
    g.setColour (statusColour);
    g.setFont (monoFont (juce::jlimit (22.0f, 38.0f, (float) display.getHeight() / 3.0f)));
    const auto isPreview = mode != live;
    g.drawText (mode == BoardMode::Loop ? "LOOP" : "FX", isPreview ? displayText.removeFromTop (displayText.getHeight() * 2 / 3)
                                                                 : displayText,
                juce::Justification::centred);
    if (isPreview)
    {
        g.setColour (Palette::textDim);
        g.setFont (uiFont (13.0f));
        g.drawFittedText (live == BoardMode::Loop ? "Preview | board is in LOOP" : "Preview | board is in FX",
                          displayText, juce::Justification::centredTop, 1);
    }

    const auto now = juce::Time::getMillisecondCounterHiRes();
    for (int i = 0; i < kNumBoardSlots; ++i)
    {
        const auto slot = (BoardSlot) i;
        if (! editing && slot == BoardSlot::ExpressionPedal2)
            continue;

        const auto& info = boardSlotInfo (slot);
        const auto entryIndex = engine.mapping().findBoardEntry (slot);
        const auto entry = entryIndex >= 0 ? engine.mapping().getEntry (entryIndex) : MappingEntry {};
        const auto action = entry.used ? entry.targetFor (mode) : defaultBoardTarget (slot, mode);
        const auto hold = entry.used ? entry.holdFor (mode) : defaultBoardHold (slot, mode);
        const bool holdDisabled = entry.valid && ! entry.supportsHold();
        const bool lit = engine.fbv().pressed (slot) || flashUntil[(size_t) i] > now;
        const bool showPedal = ! editing && slot == BoardSlot::ExpressionPedal;
        auto bounds = slotBounds (slot);
        if (showPedal)
            bounds = bounds.getUnion (slotBounds (BoardSlot::ExpressionPedal2));
        bounds.reduce (4, 3);
        const auto shape = bounds.toFloat();
        g.setColour (lit ? statusColour.withAlpha (0.23f) : Palette::panelLight);
        g.fillRoundedRectangle (shape, 9.0f);
        g.setColour (slot == highlight ? Palette::selected : (lit ? statusColour : Palette::line));
        g.drawRoundedRectangle (shape, 9.0f, slot == highlight ? 2.0f : 1.0f);

        bounds.reduce (6, 5);
        const auto switchTitle = juce::String (juce::CharPointer_UTF8 (info.label));
        g.setColour (Palette::text);
        g.setFont (monoFont (juce::jlimit (12.0f, 18.0f, (float) bounds.getWidth() / 8.0f)));
        g.drawFittedText (switchTitle, bounds.removeFromTop (editing ? 21 : 25),
                          juce::Justification::centred, 1);
        if (editing)
            continue;

        g.setColour (statusColour);
        g.setFont (uiFont (15.0f, true));
        auto actionBounds = bounds.removeFromTop (juce::jmin (33, bounds.getHeight() / 2));
        auto actionLabel = juce::String (targetName (action));
        if (showPedal && action == Target::continuous (Continuous::Expression))
            actionLabel = engine.fbv().toeActive (mode) ? "Overdub feedback" : "Track volume";
        else if (showPedal && action == Target::continuous (Continuous::FxExpression))
            actionLabel = engine.fbv().toeActive (mode) ? "Volume" : "Wah";
        g.drawFittedText (actionLabel, actionBounds, juce::Justification::centred, 2);

        g.setColour (Palette::textDim);
        g.setFont (uiFont (13.0f));
        if (hold != Action::Count)
        {
            const auto label = holdDisabled ? juce::String ("Hold unavailable")
                                            : "Hold: " + juce::String (actionName (hold));
            g.drawFittedText (label, bounds, juce::Justification::centred, 2);
        }
        else if (info.continuous)
        {
            const float position = engine.fbv().pedalPosition();
            auto meter = bounds.reduced (4, 5).toFloat();
            meter = meter.withSizeKeepingCentre (meter.getWidth(), juce::jmin (6.0f, meter.getHeight()));
            g.setColour (Palette::line);
            g.fillRoundedRectangle (meter, 3.0f);
            g.setColour (statusColour);
            g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * position), 3.0f);
        }
        else if (slot == BoardSlot::ToeSwitch)
        {
            g.drawFittedText (engine.fbv().toeActive (live) ? "Toe on" : "Toe off",
                              bounds, juce::Justification::centred, 1);
        }
    }

    g.setColour (Palette::textQuiet);
    g.setFont (monoFont (12.0f));
    g.drawText ("LINE 6  FBV SHORTBOARD MKII", getLocalBounds().reduced (14, 4).removeFromBottom (18),
                juce::Justification::centredLeft);
}

FbvBoardOverlay::FbvBoardOverlay (Engine& e) : engine (e), diagram (e)
{
    for (auto* component : std::array<juce::Component*, 6> { &heading, &status, &loop, &fx, &close, &diagram })
        addAndMakeVisible (*component);

    heading.setText ("FBV Shortboard MkII", juce::dontSendNotification);
    heading.setFont (uiFont (26.0f, true));
    status.setFont (uiFont (14.0f));
    loop.setClickingTogglesState (false);
    fx.setClickingTogglesState (false);
    loop.onClick = [this] { select (BoardMode::Loop); };
    fx.onClick = [this] { select (BoardMode::Fx); };
    close.onClick = [this] { if (onClose) onClose(); };
    setWantsKeyboardFocus (true);
    setOpaque (true);
}

void FbvBoardOverlay::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void FbvBoardOverlay::resized()
{
    auto bounds = getLocalBounds().reduced (24, 18);
    auto header = bounds.removeFromTop (46);
    close.setBounds (header.removeFromRight (92).reduced (2, 5));
    header.removeFromRight (12);
    fx.setBounds (header.removeFromRight (72).reduced (2, 5));
    loop.setBounds (header.removeFromRight (82).reduced (2, 5));
    heading.setBounds (header);
    status.setBounds (bounds.removeFromTop (26));
    bounds.removeFromTop (6);
    diagram.setBounds (bounds);
}

void FbvBoardOverlay::visibilityChanged()
{
    if (isVisible())
    {
        preview.reset();
        timerCallback();
        startTimerHz (15);
    }
    else
    {
        stopTimer();
    }
}

bool FbvBoardOverlay::keyPressed (const juce::KeyPress& key)
{
    if (key.getKeyCode() != juce::KeyPress::escapeKey && key.getKeyCode() != 'B' && key.getKeyCode() != 'b')
        return false;

    if (onClose) onClose();
    return true;
}

void FbvBoardOverlay::timerCallback()
{
    const auto live = engine.fbv().mode();
    const auto visibleMode = preview.value_or (live);
    diagram.setMode (visibleMode);
    loop.setToggleState (visibleMode == BoardMode::Loop, juce::dontSendNotification);
    fx.setToggleState (visibleMode == BoardMode::Fx, juce::dontSendNotification);
    status.setText (live == BoardMode::Loop ? "Board is in LOOP" : "Board is in FX", juce::dontSendNotification);
    status.setColour (juce::Label::textColourId, modeColour (live));
}

void FbvBoardOverlay::select (BoardMode mode)
{
    if (mode == engine.fbv().mode())
        preview.reset();
    else
        preview = mode;
    timerCallback();
}
} // namespace lm
