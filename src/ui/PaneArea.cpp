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
        setTooltip ("Drag to resize the views; double-click to share the space equally");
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
        holder->addMouseListener (this, true);   // every child counts
    }
    for (int i = 0; i < kMaxDividers; ++i)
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

void PaneArea::setActiveEdge (Pane pane, juce::Colour colour)
{
    if (pane == activeEdge && colour == edgeColour)
        return;
    activeEdge = pane;
    edgeColour = colour;
    repaint();
}

void PaneArea::paintOverChildren (juce::Graphics& g)
{
    if (activeEdge >= Pane::Count || ! layout.isVisible (Pane::Looper) || ! layout.isVisible (Pane::Song))
        return;
    const auto bounds = holders[(size_t) activeEdge]->getBounds().toFloat();
    if (bounds.isEmpty())
        return;
    g.setColour (edgeColour);
    g.drawRoundedRectangle (bounds.reduced (1.0f), 8.0f, 2.0f);
}

void PaneArea::mouseDown (const juce::MouseEvent& e)
{
    if (! onPaneMouseDown)
        return;
    for (int p = 0; p < kPaneCount; ++p)
        if (holders[(size_t) p].get() == e.originalComponent || holders[(size_t) p]->isParentOf (e.originalComponent))
        {
            onPaneMouseDown ((Pane) p);
            return;
        }
}

juce::Point<int> PaneArea::groupMinimum (const std::vector<Pane>& panes, bool horizontal) const
{
    juce::Point<int> total;
    for (size_t i = 0; i < panes.size(); ++i)
    {
        const auto m = splitMinimums[(size_t) panes[i]];
        const auto gap = i == 0 ? 0 : kDividerSize;
        total = horizontal ? juce::Point<int> (total.x + m.x + gap, juce::jmax (total.y, m.y))
                           : juce::Point<int> (juce::jmax (total.x, m.x), total.y + m.y + gap);
    }
    return total;
}

// one run of panes along x or y, a divider between each neighbouring pair
void PaneArea::layoutGroup (juce::Rectangle<int> area, const std::vector<Pane>& panes, bool horizontal, int& dividerIndex)
{
    if (panes.empty())
        return;
    const auto count = (int) panes.size();
    std::vector<double> weights;
    std::vector<int> minimums;
    for (auto p : panes)
    {
        weights.push_back (layout.weights[(size_t) p]);
        const auto m = splitMinimums[(size_t) p];
        minimums.push_back (horizontal ? m.x : m.y);
    }
    const auto total = (horizontal ? area.getWidth() : area.getHeight()) - kDividerSize * (count - 1);
    const auto sizes = paneRunPixels (total, weights, minimums);
    for (int i = 0; i < count; ++i)
    {
        const auto size = sizes[(size_t) i];
        const auto pane = horizontal ? area.removeFromLeft (size) : area.removeFromTop (size);
        holders[(size_t) panes[(size_t) i]]->setBounds (pane);
        if (i + 1 == count)
            break;
        auto& link = links[(size_t) dividerIndex];
        auto& divider = *dividers[(size_t) dividerIndex++];
        const auto bar = horizontal ? area.removeFromLeft (kDividerSize) : area.removeFromTop (kDividerSize);
        link = { panes[(size_t) i], panes[(size_t) i + 1], pane.getUnion (bar).getUnion (horizontal ? area.withWidth (sizes[(size_t) i + 1])
                                                                                                    : area.withHeight (sizes[(size_t) i + 1])), horizontal };
        divider.setHorizontal (horizontal);
        divider.setBounds (bar);
        divider.setVisible (true);
    }
}

void PaneArea::resized()
{
    for (auto& divider : dividers)
        divider->setVisible (false);
    for (auto& holder : holders)
        holder->setBounds ({});

    // Columns: main group left, tool group right (tools stacked); Row: all side by side; Stack: all stacked
    const bool outerHorizontal = layout.arrangement != PaneArrangement::Stack;
    const bool mainHorizontal = layout.arrangement != PaneArrangement::Stack;
    const bool toolHorizontal = layout.arrangement == PaneArrangement::Row;

    std::vector<Pane> mainPanes, toolPanes;
    for (auto p : PaneLayout::kMainGroup)
        if (layout.isVisible (p)) mainPanes.push_back (p);
    for (auto p : PaneLayout::kToolGroup)
        if (layout.isVisible (p)) toolPanes.push_back (p);

    int next = 0;
    auto area = getLocalBounds();
    if (! mainPanes.empty() && ! toolPanes.empty())
    {
        const auto mainMin = groupMinimum (mainPanes, mainHorizontal), toolMin = groupMinimum (toolPanes, toolHorizontal);
        const auto total = (outerHorizontal ? area.getWidth() : area.getHeight()) - kDividerSize;
        const auto size = paneSplitPixels (total, layout.mainSplit, outerHorizontal ? mainMin.x : mainMin.y,
                                           outerHorizontal ? toolMin.x : toolMin.y);
        const auto whole = area;
        const auto first = outerHorizontal ? area.removeFromLeft (size) : area.removeFromTop (size);
        const auto bar = outerHorizontal ? area.removeFromLeft (kDividerSize) : area.removeFromTop (kDividerSize);
        links[(size_t) next] = { mainPanes.back(), Pane::Count, whole, outerHorizontal };
        auto& divider = *dividers[(size_t) next++];
        divider.setHorizontal (outerHorizontal);
        divider.setBounds (bar);
        divider.setVisible (true);
        layoutGroup (first, mainPanes, mainHorizontal, next);
        layoutGroup (area, toolPanes, toolHorizontal, next);
    }
    else if (! mainPanes.empty())
        layoutGroup (area, mainPanes, mainHorizontal, next);
    else
        layoutGroup (area, toolPanes, toolHorizontal, next);
}

void PaneArea::dragDivider (int which, juce::Point<int> at, bool reset)
{
    if (which < 0 || which >= kMaxDividers)
        return;
    const auto link = links[(size_t) which];
    const auto extent = (link.horizontal ? link.region.getWidth() : link.region.getHeight()) - kDividerSize;
    if (extent <= 0 || link.a >= Pane::Count)
        return;
    const auto offset = (link.horizontal ? at.x - link.region.getX() : at.y - link.region.getY()) - kDividerSize / 2;
    const auto fraction = (double) offset / (double) extent;
    if (link.b == Pane::Count)
        layout.setMainSplit (reset ? PaneLayout().mainSplit : fraction);
    else if (reset)
        layout.resetPair (link.a, link.b);
    else
        layout.setPairSplit (link.a, link.b, fraction);
    resized();
    if (onLayoutChanged) onLayoutChanged();
}
} // namespace lm
