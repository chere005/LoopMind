#include "FbvBoard.h"
#include "LoopMindLookAndFeel.h"
#include "PerformanceLabels.h"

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

juce::Rectangle<int> verticalBand (juce::Rectangle<int> bounds, float start, float end)
{
    const auto top = juce::roundToInt ((float) bounds.getHeight() * start);
    const auto bottom = juce::roundToInt ((float) bounds.getHeight() * end);
    return bounds.withY (bounds.getY() + top).withHeight (bottom - top);
}

juce::String boardActionText (const Engine& engine, Target target, BoardMode mode, bool pedal)
{
    if (target.isContinuous())
    {
        if (pedal && target == Target::continuous (Continuous::Expression))
            return engine.fbv().toeActive (mode) ? "Overdub feedback" : "Track volume";
        if (pedal && target == Target::continuous (Continuous::FxExpression))
            return engine.fbv().toeActive (mode) ? "Volume" : "Wah";
        return targetName (target);
    }

    const auto& status = engine.transport();
    const auto action = target.getAction();
    if (action == Action::ToggleMetronome)
        return clickCommandLabel (status);
    if (action == Action::ToggleBoardMode)
        return mode == BoardMode::Loop ? "Switch to FX" : "Switch to LOOP";

    const auto scene = status.selectedScene.load();
    if (action == Action::Cycle)
        return loopCommandLabel (engine.slotStatus (status.selectedTrack.load(), scene));
    if (action >= Action::CycleTrack1 && action <= Action::CycleTrack8)
    {
        const auto track = (int) action - (int) Action::CycleTrack1;
        if (track < status.numTracks.load())
            return loopCommandLabel (engine.slotStatus (track, scene));
    }
    return targetName (target);
}

float overlayScale (juce::Rectangle<int> bounds)
{
    return juce::jlimit (0.80f, 1.65f, std::min ((float) bounds.getWidth() / 1000.0f,
                                              (float) bounds.getHeight() / 640.0f));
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
    const auto bounds = getLocalBounds();
    if (editing)
        return bounds.reduced (12, 12).withTrimmedBottom (24);

    const auto padding = juce::jlimit (12, 24, bounds.getWidth() / 74);
    const auto footer = juce::jlimit (23, 39, bounds.getHeight() / 20);
    return bounds.reduced (padding, 12).withTrimmedBottom (footer);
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
    const auto displayText = display.reduced (8, 5);
    const auto live = engine.fbv().mode();
    const auto statusColour = modeColour (mode);
    g.setColour (statusColour);
    g.setFont (monoFont (juce::jlimit (24.0f, editing ? 42.0f : 78.0f, (float) display.getHeight() * 0.39f)));
    const auto isPreview = mode != live;
    g.drawFittedText (mode == BoardMode::Loop ? "LOOP" : "FX", isPreview ? verticalBand (displayText, 0.06f, 0.70f)
                                                                      : displayText,
                      juce::Justification::centred, 1);
    if (isPreview)
    {
        g.setColour (Palette::textDim);
        g.setFont (uiFont (juce::jlimit (13.0f, editing ? 16.0f : 24.0f, (float) display.getHeight() * 0.16f)));
        g.drawFittedText (live == BoardMode::Loop ? "Preview | board is in LOOP" : "Preview | board is in FX",
                          verticalBand (displayText, 0.70f, 0.94f), juce::Justification::centred, 1);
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
        if (editing)
        {
            g.setFont (monoFont (juce::jlimit (13.0f, 21.0f, (float) bounds.getWidth() / 7.8f)));
            g.drawFittedText (switchTitle, bounds.removeFromTop (26), juce::Justification::centred, 1);
            continue;
        }

        const auto scale = std::min ((float) bounds.getWidth() / 128.0f, (float) bounds.getHeight() / 110.0f);
        const bool hasFooter = hold != Action::Count || info.continuous || slot == BoardSlot::ToeSwitch;
        g.setFont (monoFont (juce::jlimit (14.0f, 35.0f, 20.0f * scale)));
        g.drawFittedText (switchTitle, verticalBand (bounds, hasFooter ? 0.08f : 0.16f, hasFooter ? 0.32f : 0.43f),
                          juce::Justification::centred, 1);
        g.setColour (statusColour);
        g.setFont (uiFont (juce::jlimit (17.0f, 44.0f, 26.0f * scale), true));
        g.drawFittedText (boardActionText (engine, action, mode, showPedal),
                          verticalBand (bounds, hasFooter ? 0.32f : 0.44f, hasFooter ? 0.70f : 0.84f),
                          juce::Justification::centred, 2);

        g.setColour (Palette::textDim);
        g.setFont (uiFont (juce::jlimit (13.0f, 29.0f, 17.0f * scale), true));
        const auto footer = verticalBand (bounds, 0.71f, 0.95f);
        if (hold != Action::Count)
        {
            const auto label = holdDisabled ? juce::String ("Hold unavailable")
                                            : juce::String::fromUTF8 ("Hold · ") + actionName (hold);
            g.drawFittedText (label, footer, juce::Justification::centred, 2);
        }
        else if (info.continuous)
        {
            const float position = engine.fbv().pedalPosition();
            auto meter = footer.toFloat().reduced (4.0f, 0.0f);
            meter = meter.withSizeKeepingCentre (meter.getWidth(), juce::jmin (12.0f * scale, meter.getHeight()));
            g.setColour (Palette::line);
            g.fillRoundedRectangle (meter, 3.0f);
            g.setColour (statusColour);
            g.fillRoundedRectangle (meter.withWidth (meter.getWidth() * position), 3.0f);
        }
        else if (slot == BoardSlot::ToeSwitch)
        {
            g.drawFittedText (engine.fbv().toeActive (live) ? "Toe on" : "Toe off",
                              footer, juce::Justification::centred, 1);
        }
    }

    g.setColour (Palette::textQuiet);
    g.setFont (monoFont (editing ? 12.0f : juce::jlimit (13.0f, 21.0f, (float) getWidth() / 65.0f)));
    g.drawText ("LINE 6  FBV SHORTBOARD MKII", getLocalBounds().reduced (14, 4).removeFromBottom (editing ? 18 : 28),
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
    const auto scale = overlayScale (getLocalBounds());
    const auto scaled = [scale] (int size) { return juce::roundToInt (scale * (float) size); };
    heading.setFont (uiFont (30.0f * scale, true));
    status.setFont (uiFont (17.0f * scale));
    auto bounds = getLocalBounds().reduced (scaled (22), scaled (15));
    auto header = bounds.removeFromTop (scaled (49));
    close.setBounds (header.removeFromRight (scaled (92)).reduced (2, 5));
    header.removeFromRight (scaled (12));
    fx.setBounds (header.removeFromRight (scaled (72)).reduced (2, 5));
    loop.setBounds (header.removeFromRight (scaled (82)).reduced (2, 5));
    heading.setBounds (header);
    status.setBounds (bounds.removeFromTop (scaled (27)));
    bounds.removeFromTop (scaled (6));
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
