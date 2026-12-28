#pragma once

#include "LoopMindLookAndFeel.h"

namespace lm
{
/** What a track is, as an icon in a 20 x 16 box centred on the origin: a waveform (audio), piano
    keys (instrument) or a metronome (click). One set for the track headers and the add buttons. */
enum class TrackIcon { Audio, Instrument, Click };

inline juce::Path trackIconPath (TrackIcon icon)
{
    juce::Path p;
    switch (icon)
    {
        case TrackIcon::Audio:
        {
            constexpr float heights[] { 6.0f, 16.0f, 8.0f, 12.0f, 4.0f };
            for (int i = 0; i < 5; ++i)
                p.addRoundedRectangle ((float) (i * 4 - 9), -0.5f * heights[i], 2.0f, heights[i], 1.0f);
            break;
        }
        case TrackIcon::Instrument:
        {
            // four piano keys and the two raised keys between C, D and E
            juce::Path frame;
            frame.addRoundedRectangle (-8.25f, -5.75f, 16.5f, 11.5f, 1.5f);
            juce::PathStrokeType (1.5f).createStrokedPath (p, frame);
            for (const float x : { -5.0f, 0.0f, 4.0f })
                p.addRectangle (x, 1.5f, 1.0f, 4.0f);
            for (const float x : { -6.0f, -1.0f })
                p.addRectangle (x, -5.5f, 3.0f, 7.0f);
            break;
        }
        case TrackIcon::Click:
        {
            juce::Path body, arm;
            body.startNewSubPath (-3.0f, -7.0f);
            body.lineTo (3.0f, -7.0f);
            body.lineTo (6.25f, 7.0f);
            body.lineTo (-6.25f, 7.0f);
            body.closeSubPath();
            juce::PathStrokeType (1.5f, juce::PathStrokeType::curved).createStrokedPath (p, body);
            arm.startNewSubPath (0.0f, 3.5f);
            arm.lineTo (6.0f, -5.0f);
            juce::Path stroked;
            juce::PathStrokeType (1.5f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded).createStrokedPath (stroked, arm);
            p.addPath (stroked);
            p.addRectangle (-4.6f, 3.0f, 9.2f, 1.5f);
            break;
        }
    }
    p.setUsingNonZeroWinding (true);
    return p;
}

inline void drawTrackIcon (juce::Graphics& g, TrackIcon icon, juce::Point<float> centre)
{
    g.fillPath (trackIconPath (icon), juce::AffineTransform::translation (centre));
}

/** A plus sign with the icon of what it adds, on the button the look and feel draws. */
class AddIconButton final : public juce::Button
{
public:
    AddIconButton (TrackIcon i, const juce::String& description) : juce::Button (description), icon (i)
    {
        setTitle (description);
        setTooltip (description);
        setComponentID ("compact-control");
        setWantsKeyboardFocus (false);
    }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        getLookAndFeel().drawButtonBackground (g, *this, findColour (juce::TextButton::buttonColourId), over, down);
        g.setColour (findColour (juce::TextButton::textColourOffId).withMultipliedAlpha (isEnabled() ? 1.0f : 0.35f));
        // plus (8), gap (5), icon (18): centred as one, on whole pixels so both axes stay sharp
        const auto left = (float) ((getWidth() - 31) / 2), y = (float) (getHeight() / 2);
        g.fillRect (left, y - 0.75f, 8.0f, 1.5f);
        g.fillRect (left + 3.25f, y - 4.0f, 1.5f, 8.0f);
        drawTrackIcon (g, icon, { left + 22.0f, y });
    }

private:
    const TrackIcon icon;
};

/** An on / off switch that shows an icon: lit while it is on. */
class IconSwitch final : public juce::Button
{
public:
    IconSwitch (TrackIcon i, const juce::String& description) : juce::Button (description), icon (i)
    {
        setTitle (description);
        setTooltip (description);
        setComponentID ("compact-control");
        setClickingTogglesState (true);
        setWantsKeyboardFocus (false);
    }

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const bool on = getToggleState();
        getLookAndFeel().drawButtonBackground (g, *this, on ? Palette::accent : findColour (juce::TextButton::buttonColourId), over, down);
        g.setColour (on ? Palette::background : Palette::textDim);
        drawTrackIcon (g, icon, getLocalBounds().toFloat().getCentre());
    }

private:
    const TrackIcon icon;
};
} // namespace lm
