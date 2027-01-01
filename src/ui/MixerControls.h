#pragma once

#include <juce_audio_basics/juce_audio_basics.h>
#include "LoopMindLookAndFeel.h"
#include "../engine/MixerFx.h"
#include "../engine/VolumeLaw.h"

namespace lm::mixer
{
/** The scale uses the same taper as the slider. Track and master have unity in
    the middle, buses, hardware outputs and stream use a linear dB scale. */
struct FaderLook final : LoopMindLookAndFeel
{
    void drawLinearSlider (juce::Graphics& g, int x, int y, int w, int h, float pos, float, float,
                           juce::Slider::SliderStyle, juce::Slider& slider) override
    {
        const auto centre = (float) x + (float) w * 0.55f;
        const auto rail = juce::Rectangle<float> (centre - 3.0f, (float) y, 6.0f, (float) h);
        g.setColour (Palette::background);
        g.fillRoundedRectangle (rail, 3.0f);
        g.setColour (slider.findColour (juce::Slider::trackColourId));
        g.fillRoundedRectangle (rail.withTop (pos), 3.0f);

        g.setFont (monoFont (Type::caption));
        const bool track = slider.getMaximum() == 1.0;
        int previous = -100;
        for (const int db : { track ? 12 : 6, track ? 6 : 3, 0, -3, -6, -12, -18, -24, -36, -48 })
        {
            const auto value = track ? VolumeLaw::gainToFader (juce::Decibels::decibelsToGain ((float) db)) : (double) db;
            const auto tick = juce::roundToInt (slider.getPositionOfValue (value));
            if (tick - previous < 15 && db != 0)
                continue;
            if (db > 0 && slider.getPositionOfValue (track ? VolumeLaw::kUnityPosition : 0.0) - tick < 15.0f)
                continue;
            previous = tick;
            g.setColour (db == 0 ? Palette::text : Palette::textQuiet);
            drawFitted (g, (db > 0 ? "+" : "") + juce::String (db), 0, tick - 7, (int) centre - 18, 14,
                        juce::Justification::centredRight);
            g.drawHorizontalLine (tick, centre - 14.0f, centre - 6.0f);
            g.drawHorizontalLine (tick, centre + 6.0f, centre + (db == 0 ? 18.0f : 12.0f));
        }
        const juce::Rectangle<float> cap (centre - 15.0f, pos - 8.0f, 30.0f, 16.0f);
        g.setColour (juce::Colours::black.withAlpha (0.6f));
        g.fillRoundedRectangle (cap.expanded (1.0f).translated (0.0f, 1.0f), 4.0f);
        g.setColour (slider.isMouseOverOrDragging() ? Palette::selected : Palette::textDim.brighter (0.28f));
        g.fillRoundedRectangle (cap, 3.0f);
        g.setColour (Palette::background);
        g.fillRect (cap.withSizeKeepingCentre (26.0f, 2.0f));
    }
};

/** One target for inspecting a slot, another for changing its sound. */
class SlotButton final : public juce::TextButton
{
public:
    int number = 0;
    bool active = false, disclosure = true;

    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        auto area = getLocalBounds();
        const auto chosen = getToggleState();
        auto background = chosen ? Palette::accent.withAlpha (0.22f)
                                 : active ? Palette::playing.withAlpha (0.09f) : Palette::line.withAlpha (0.58f);
        g.setColour (over || down ? background.brighter (0.13f) : background);
        const auto box = area.toFloat().reduced (0.5f);
        g.fillRoundedRectangle (box, 5.0f);
        if (chosen || hasKeyboardFocus (false))
        {
            g.setColour (hasKeyboardFocus (false) ? Palette::selected : Palette::accent);
            g.drawRoundedRectangle (box, 5.0f, 1.2f);
        }
        if (disclosure)
        {
            const auto c = area.removeFromLeft (21).getCentre().toFloat();
            juce::Path arrow;
            arrow.startNewSubPath (c.x - 2, c.y - 4);
            arrow.lineTo (c.x + 2, c.y);
            arrow.lineTo (c.x - 2, c.y + 4);
            if (chosen) arrow.applyTransform (juce::AffineTransform::rotation (juce::MathConstants<float>::halfPi, c.x, c.y));
            g.setColour (Palette::textDim);
            g.strokePath (arrow, juce::PathStrokeType (1.5f));
        }
        g.setFont (monoFont (Type::caption));
        g.setColour (chosen ? Palette::text : Palette::textQuiet);
        drawFitted (g, juce::String (number).paddedLeft ('0', 2), area.removeFromLeft (30), juce::Justification::centred);
        g.setFont (uiFont (Type::small, true));
        g.setColour (chosen || active ? Palette::text : Palette::textDim);
        drawFitted (g, getButtonText(), area.withTrimmedRight (30), juce::Justification::centredLeft);
    }
};

class PowerButton final : public juce::TextButton
{
    void paintButton (juce::Graphics& g, bool over, bool down) override
    {
        const auto area = getLocalBounds().toFloat();
        const auto c = area.getCentre();
        const auto on = getToggleState();
        if (over || down || hasKeyboardFocus (false))
        {
            g.setColour (Palette::text.withAlpha (0.14f));
            g.fillRoundedRectangle (area.reduced (2.0f), 4.0f);
        }
        juce::Path symbol;
        symbol.addCentredArc (c.x, c.y, 6.0f, 6.0f, 0.0f, 0.65f, juce::MathConstants<float>::twoPi - 0.65f, true);
        symbol.startNewSubPath (c.x, c.y - 7.0f);
        symbol.lineTo (c.x, c.y);
        g.setColour (on ? Palette::playing : over ? Palette::text : Palette::textQuiet);
        g.strokePath (symbol, juce::PathStrokeType (on ? 2.1f : 1.6f, juce::PathStrokeType::curved, juce::PathStrokeType::rounded));
    }
};

class Chain final : public juce::Component
{
public:
    std::function<void (int)> onSelect, onPower;

    Chain()
    {
        for (int i = 0; i < kMaxFxSlots; ++i)
        {
            auto& slot = slots[(size_t) i];
            slot.name.number = i + 1;
            slot.name.onClick = [this, i] { onSelect (i); };
            slot.power.onClick = [this, i] { onPower (i); };
            addChildComponent (slot.name);
            addChildComponent (slot.power);
        }
    }

    void retainBypassed (int index) { retained = index; }

    void update (const FxStackConfig& stack, int selected, bool fixed, bool browse)
    {
        library = browse;
        filter = fixed && ! browse;
        current = selected;
        count = std::min ((int) stack.size(), kMaxFxSlots);
        for (int i = 0; i < kMaxFxSlots; ++i)
        {
            auto& slot = slots[(size_t) i];
            slot.name.setVisible (i < count);
            slot.power.setVisible (i < count);
            if (i >= count)
                continue;
            const auto name = juce::String (fxSlotLabel (stack, (size_t) i));
            slot.name.setButtonText (name);
            slot.name.setTitle ("Edit " + name);
            slot.name.disclosure = ! browse;
            slot.name.setTooltip (juce::String (! browse && i == selected ? "Collapse " : "Inspect ") + name);
            slot.name.setToggleState (! browse && i == selected, juce::dontSendNotification);
            slot.power.setTitle ("Enable " + name);
            slot.power.setTooltip ({});
        }
        syncPower (stack);
        resized();
    }

    bool syncPower (const FxStackConfig& stack)
    {
        const auto previous = shown;
        bool moved = false;
        shown = 0;
        for (size_t i = 0; i < std::min (stack.size(), slots.size()); ++i)
        {
            auto& slot = slots[i];
            const bool active = ! stack[i].bypassed;
            const bool visible = ! filter || active || (int) i == current || (int) i == retained;
            slot.name.setVisible (visible);
            slot.power.setVisible (visible);
            if (visible)
            {
                moved = moved || order[(size_t) shown] != (int) i;
                order[(size_t) shown++] = (int) i;
                if (slot.name.number != shown)
                {
                    slot.name.number = shown;
                    slot.name.repaint();
                }
            }
            if (slot.name.active != active || slot.power.getTooltip().isEmpty())
            {
                slot.name.active = active;
                slot.name.repaint();
                slot.power.setToggleState (active, juce::dontSendNotification);
                slot.power.setTooltip (juce::String (active ? "Bypass " : "Enable ") + slot.name.getButtonText());
            }
        }
        if (moved || shown != previous) resized();
        return shown != previous;
    }

    bool hasRows() const { return shown > 0; }
    int editorOffset() const
    {
        for (int i = 0; i < shown; ++i)
            if (order[(size_t) i] == current) return (i + 1) * 34;
        return 0;
    }

    int preferredHeight (int detail)
    {
        detailHeight = detail;
        resized();
        return library ? ((shown + 1) / 2) * 32 : shown * 34 + detailHeight;
    }

    void resized() override
    {
        const int columns = library ? 2 : 1;
        const int stride = (getWidth() + 6) / columns;
        const int line = library ? 32 : 34;
        int gap = 0;
        for (int i = 0; i < shown; ++i)
        {
            auto& slot = slots[(size_t) order[(size_t) i]];
            const juce::Rectangle<int> cell ((i % columns) * stride, (i / columns) * line + gap, stride - 6, line - 4);
            if (! library && order[(size_t) i] == current) gap = detailHeight;
            slot.name.setBounds (cell);
            slot.power.setBounds (cell.withLeft (cell.getRight() - 29));
        }
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        const int columns = library ? 2 : 1;
        const int step = key == juce::KeyPress::leftKey ? -1 : key == juce::KeyPress::rightKey ? 1
                 : key == juce::KeyPress::upKey ? -columns : key == juce::KeyPress::downKey ? columns : 0;
        if (step == 0) return false;
        for (int i = 0; i < shown; ++i)
        {
            auto& slot = slots[(size_t) order[(size_t) i]];
            if (slot.name.hasKeyboardFocus (false) || slot.power.hasKeyboardFocus (false))
            {
                const auto next = order[(size_t) juce::jlimit (0, shown - 1, i + step)];
                slots[(size_t) next].name.grabKeyboardFocus();
                onSelect (next);
                return true;
            }
        }
        return false;
    }

private:
    struct Slot { SlotButton name; PowerButton power; };
    std::array<Slot, kMaxFxSlots> slots;
    std::array<int, kMaxFxSlots> order {};
    int count = 0, shown = 0, current = -1, retained = -1, detailHeight = 0;
    bool library = false, filter = false;
};

/** Buses and hardware outputs have freely ordered inserts. All types are
    visible at once, grouped by intent rather than the engine enum order. */
class Library final : public juce::Component
{
public:
    std::function<void (FxType)> onAdd;

    Library()
    {
        for (size_t i = 0; i < buttons.size(); ++i)
        {
            auto& button = buttons[i];
            button.setButtonText (fxTypeInfo (order[i]).name);
            button.setTitle ("Add " + button.getButtonText());
            button.setTooltip ("Add " + button.getButtonText() + " to the end of the chain");
            button.setColour (juce::TextButton::buttonColourId, Palette::line);
            button.onClick = [this, i] { onAdd (order[i]); };
            addAndMakeVisible (button);
        }
    }

    static constexpr int height = 8 * 38 + 5 * 36;

    void paint (juce::Graphics& g) override
    {
        g.setFont (uiFont (Type::small, true));
        for (size_t i = 0; i < std::size (groups); ++i)
        {
            g.setColour (Palette::track ((int) i));
            drawFitted (g, groups[i].name, 2, headingY[i], getWidth(), 28, juce::Justification::centredLeft);
        }
    }

    void resized() override
    {
        int y = 0;
        size_t button = 0;
        for (size_t i = 0; i < std::size (groups); ++i)
        {
            headingY[i] = y;
            y += 28;
            const auto columns = groups[i].columns;
            const auto step = (getWidth() + 4) / columns;
            for (int row = 0; row < groups[i].rows; ++row)
            {
                for (int column = 0; column < columns; ++column)
                    buttons[button++].setBounds (column * step, y, step - 4, 36);
                y += 38;
            }
            y += 8;
        }
    }

private:
    struct Group { const char* name; int rows, columns; };
    static constexpr Group groups[] {
        { "Level & EQ", 2, 2 }, { "Amp & drive", 1, 3 },
        { "Modulation, filters & pitch", 3, 2 }, { "Delay & space", 1, 3 }, { "Voice", 1, 1 }
    };
    std::array<int, std::size (groups)> headingY {};
    static constexpr FxType order[] {
        FxType::Gain, FxType::Compressor, FxType::HighPass, FxType::Eq,
        FxType::Drive, FxType::Amp, FxType::Cab,
        FxType::Chorus, FxType::Phaser, FxType::Tremolo, FxType::Whammy, FxType::Wah, FxType::AutoFunk,
        FxType::Delay, FxType::Room, FxType::Reverb,
        FxType::Vocoder
    };
    static_assert (std::size (order) == (size_t) FxType::Count);
    std::array<juce::TextButton, std::size (order)> buttons;
};
} // namespace lm::mixer
