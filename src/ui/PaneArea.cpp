#include "PaneArea.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
constexpr int kDividerSize = 8;
}

//==============================================================================
class PaneArea::Holder final : public juce::Component
{
public:
    void set (juce::Component& c, juce::Point<int> scrollMinimum)
    {
        content = &c;
        minimum = scrollMinimum;
        scrolls = minimum.x > 0 || minimum.y > 0;
        if (scrolls)
        {
            viewport.setViewedComponent (&c, false);
            viewport.setScrollBarsShown (true, true);   // only when the pane is smaller than its minimum
            viewport.setWantsKeyboardFocus (false);
            addAndMakeVisible (viewport);
        }
        else
            addAndMakeVisible (c);
        resized();
    }

    void resized() override
    {
        if (content == nullptr)
            return;
        const auto r = getLocalBounds();
        if (! scrolls)
        {
            content->setBounds (r);
            return;
        }
        viewport.setBounds (r);
        const auto bar = viewport.getScrollBarThickness();
        auto w = r.getWidth(), h = r.getHeight();
        const bool across = minimum.x > w;   // a horizontal scrollbar takes height
        if (across) h -= bar;
        if (minimum.y > h)
        {
            w -= bar;                         // a vertical one takes width...
            if (! across && minimum.x > w)
                h -= bar;                     // ...which may need the horizontal one after all
        }
        content->setSize (juce::jmax (minimum.x, w), juce::jmax (minimum.y, h));
    }

    juce::Component* content = nullptr;

private:
    juce::Viewport viewport;
    juce::Point<int> minimum;
    bool scrolls = false;
};

//==============================================================================
class PaneArea::Divider final : public juce::Component, public juce::SettableTooltipClient
{
public:
    Divider (PaneArea& o, int i) : owner (o), index (i)
    {
        setRepaintsOnMouseActivity (true);
        setTitle ("Pane divider");
        setTooltip ("Drag to resize the views; double-click to centre");
    }

    void setHorizontal (bool h)
    {
        horizontal = h;
        setMouseCursor (h ? juce::MouseCursor::LeftRightResizeCursor : juce::MouseCursor::UpDownResizeCursor);
    }

    void paint (juce::Graphics& g) override
    {
        const auto r = getLocalBounds().toFloat();
        const auto active = isMouseOverOrDragging();
        g.setColour (active ? Palette::accent.withAlpha (0.7f) : Palette::line);
        if (horizontal)
            g.fillRoundedRectangle (r.withSizeKeepingCentre (active ? 3.0f : 2.0f, r.getHeight() - 8.0f), 1.0f);
        else
            g.fillRoundedRectangle (r.withSizeKeepingCentre (r.getWidth() - 8.0f, active ? 3.0f : 2.0f), 1.0f);
        // grip
        g.setColour (active ? Palette::text : Palette::textQuiet);
        for (int i = -1; i <= 1; ++i)
        {
            const auto c = r.getCentre() + (horizontal ? juce::Point<float> (0.0f, (float) i * 7.0f)
                                                       : juce::Point<float> ((float) i * 7.0f, 0.0f));
            g.fillEllipse (juce::Rectangle<float> (3.0f, 3.0f).withCentre (c));
        }
    }

    void mouseDrag (const juce::MouseEvent& e) override
    {
        owner.dragDivider (index, e.getEventRelativeTo (&owner).getPosition(), false);
    }
    void mouseDoubleClick (const juce::MouseEvent& e) override
    {
        owner.dragDivider (index, e.getEventRelativeTo (&owner).getPosition(), true);
    }

private:
    PaneArea& owner;
    const int index;
    bool horizontal = true;
};

//==============================================================================
PaneArea::PaneArea()
{
    for (auto& holder : holders)
    {
        holder = std::make_unique<Holder>();
        addChildComponent (*holder);
    }
    for (int i = 0; i < 2; ++i)
    {
        dividers[(size_t) i] = std::make_unique<Divider> (*this, i);
        addChildComponent (*dividers[(size_t) i]);
    }
    setOpaque (true);
}

PaneArea::~PaneArea() = default;

void PaneArea::setContent (Pane pane, juce::Component& content, juce::Point<int> scrollMinimum, juce::Point<int> splitMinimum)
{
    if (pane >= Pane::Count)
        return;
    holders[(size_t) pane]->set (content, scrollMinimum);
    splitMinimums[(size_t) pane] = splitMinimum;
    content.setVisible (layout.isVisible (pane));
}

void PaneArea::setLayout (const PaneLayout& l)
{
    layout = l;
    for (int p = 0; p < kPaneCount; ++p)
    {
        const bool show = layout.isVisible ((Pane) p);
        auto& holder = *holders[(size_t) p];
        holder.setVisible (show);
        if (holder.content != nullptr)
            holder.content->setVisible (show);   // its timers stop while it is hidden
    }
    resized();
}

void PaneArea::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void PaneArea::resized()
{
    const bool looper = layout.isVisible (Pane::Looper);
    const bool keys = layout.isVisible (Pane::Keys);
    const bool pedalboard = layout.isVisible (Pane::Pedalboard);
    for (auto& divider : dividers)
        divider->setVisible (false);

    // Columns: the Looper left, Pedalboard over Keys right; Row: all side by side; Stack: all stacked
    const bool firstHorizontal = layout.arrangement != PaneArrangement::Stack;
    const bool secondHorizontal = layout.arrangement == PaneArrangement::Row;
    const auto minimum = [this] (Pane p) { return splitMinimums[(size_t) p]; };

    const auto split = [this] (juce::Rectangle<int> area, int which, bool horizontal, double fraction,
                               juce::Point<int> minFirst, juce::Point<int> minSecond,
                               juce::Rectangle<int>& first, juce::Rectangle<int>& second)
    {
        groups[(size_t) which] = area;
        groupHorizontal[(size_t) which] = horizontal;
        const auto total = (horizontal ? area.getWidth() : area.getHeight()) - kDividerSize;
        const auto size = paneSplitPixels (total, fraction, horizontal ? minFirst.x : minFirst.y,
                                           horizontal ? minSecond.x : minSecond.y);
        first = horizontal ? area.removeFromLeft (size) : area.removeFromTop (size);
        auto& divider = *dividers[(size_t) which];
        divider.setHorizontal (horizontal);
        divider.setBounds (horizontal ? area.removeFromLeft (kDividerSize) : area.removeFromTop (kDividerSize));
        divider.setVisible (true);
        second = area;
    };

    juce::Rectangle<int> looperArea, rest = getLocalBounds(), keysArea, pedalArea;
    if (looper && (keys || pedalboard))
    {
        juce::Point<int> restMinimum;
        if (keys && pedalboard)
        {
            const auto a = minimum (Pane::Pedalboard), b = minimum (Pane::Keys);
            restMinimum = secondHorizontal ? juce::Point<int> (a.x + b.x + kDividerSize, juce::jmax (a.y, b.y))
                                           : juce::Point<int> (juce::jmax (a.x, b.x), a.y + b.y + kDividerSize);
        }
        else
            restMinimum = minimum (keys ? Pane::Keys : Pane::Pedalboard);
        split (getLocalBounds(), 0, firstHorizontal, layout.mainSplit, minimum (Pane::Looper), restMinimum, looperArea, rest);
    }
    else if (looper)
        looperArea = getLocalBounds();

    if (keys && pedalboard)
        split (rest, 1, secondHorizontal, layout.stackSplit, minimum (Pane::Pedalboard), minimum (Pane::Keys), pedalArea, keysArea);
    else if (keys)
        keysArea = rest;
    else if (pedalboard)
        pedalArea = rest;

    holders[(size_t) Pane::Looper]->setBounds (looperArea);
    holders[(size_t) Pane::Keys]->setBounds (keysArea);
    holders[(size_t) Pane::Pedalboard]->setBounds (pedalArea);
}

void PaneArea::dragDivider (int which, juce::Point<int> at, bool reset)
{
    if (which < 0 || which > 1)
        return;
    const auto group = groups[(size_t) which];
    const bool horizontal = groupHorizontal[(size_t) which];
    const auto extent = (horizontal ? group.getWidth() : group.getHeight()) - kDividerSize;
    if (extent <= 0)
        return;
    const auto offset = (horizontal ? at.x - group.getX() : at.y - group.getY()) - kDividerSize / 2;
    const auto fraction = reset ? (which == 0 ? PaneLayout().mainSplit : 0.5) : (double) offset / (double) extent;
    if (which == 0)
        layout.setSplits (fraction, layout.stackSplit);
    else
        layout.setSplits (layout.mainSplit, fraction);
    resized();
    if (onLayoutChanged) onLayoutChanged();
}
} // namespace lm
