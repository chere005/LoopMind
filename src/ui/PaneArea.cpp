#include "PaneArea.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
constexpr int kDividerSize = 10;
constexpr int kPaneHeader = 32;
}

//==============================================================================
class PaneArea::Holder final : public juce::Component
{
public:
    void setup (Pane p, PaneArea& owner)
    {
        pane = p;
        area = &owner;
        for (auto* button : { &focus, &action })
        {
            button->setWantsKeyboardFocus (false);
            button->setMouseClickGrabsKeyboardFocus (false);
            button->setColour (juce::TextButton::textColourOffId, Palette::textDim);
            addChildComponent (*button);
        }
        focus.onClick = [this, &owner]
        {
            if (owner.onFocus) owner.onFocus (pane);
        };
    }

    void updateHeader (bool canFocus, bool isFocused, bool showActions)
    {
        fullSize = isFocused;
        focus.setVisible (canFocus && ! fullSize);
        focus.setButtonText ("Focus");
        focus.setTitle ("Focus " + juce::String (paneName (pane)));
        focus.setTooltip ("Show just this pane in Focus. Restore layout brings the others back.");
        action.setVisible (showActions && action.onClick != nullptr);
        resized();
    }

    void paint (juce::Graphics& g) override
    {
        if (fullSize)
            return;
        auto header = getLocalBounds().removeFromTop (kPaneHeader);
        g.setColour (Palette::panel);
        g.fillRect (header);
        g.setColour (Palette::text);
        g.setFont (uiFont (Type::body, true));
        g.drawText (paneName (pane), header.reduced (13, 0),
                    juce::Justification::centredLeft);
    }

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
        auto r = getLocalBounds();
        auto header = r.removeFromTop (fullSize ? 0 : kPaneHeader).reduced (6, 2);
        if (focus.isVisible())
            focus.setBounds (header.removeFromRight (80));
        header.removeFromRight (5);
        if (action.isVisible())
        {
            const int width = pane == Pane::Looper ? 150 : 105;
            action.setBounds (header.getWidth() >= width + 96 ? header.removeFromRight (width) : juce::Rectangle<int>());
        }
        if (! scrolls)
        {
            if (toolbarInTitle)
            {
                // the title row's name shows through the content, its buttons stay on top
                const bool corner = getY() == 0 && getRight() == area->getWidth();
                const auto right = juce::jmax (getWidth() - header.getRight(), corner ? area->topRightCover : 0);
                const bool shared = ! fullSize && getWidth() >= toolbarWidth && getWidth() - kNameRoom - right >= kToolbarRoom;
                toolbarInTitle (shared ? kNameRoom : 0, shared ? right : fullSize && corner ? area->topRightCover : 0);
                if (shared) r = getLocalBounds();
                content->toBack();
            }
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
    Pane pane = Pane::Count;
    juce::TextButton focus, action;
    int toolbarWidth = 0;
    std::function<void (int, int)> toolbarInTitle;

private:
    static constexpr int kNameRoom = 104, kToolbarRoom = 460;
    PaneArea* area = nullptr;
    juce::Viewport viewport;
    juce::Point<int> minimum;
    bool scrolls = false, fullSize = false;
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
    void mouseUp (const juce::MouseEvent& e) override
    {
        if (e.mouseWasDraggedSinceMouseDown() && owner.onLayoutChanged)
            owner.onLayoutChanged();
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
    for (int i = 0; i < kPaneCount; ++i)
    {
        auto& holder = holders[(size_t) i];
        holder = std::make_unique<Holder>();
        holder->setup ((Pane) i, *this);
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
    splitMinimums[(size_t) pane] = splitMinimum.translated (0, kPaneHeader);
    content.setVisible (isPaneShown (pane));
}

void PaneArea::setRoomyWidth (Pane pane, int width)
{
    roomyWidths[(size_t) pane] = width;
    resized();
}

void PaneArea::setTitleRowToolbar (Pane pane, int fromWidth, std::function<void (int, int)> tell)
{
    auto& holder = *holders[(size_t) pane];
    holder.toolbarWidth = fromWidth;
    holder.toolbarInTitle = std::move (tell);
    holder.resized();
}

void PaneArea::setTopRightCover (int width)
{
    if (topRightCover == width)
        return;
    topRightCover = width;
    for (auto& holder : holders)
        holder->resized();
}

void PaneArea::setAction (Pane pane, const juce::String& label, const juce::String& hint, std::function<void()> callback)
{
    auto& button = holders[(size_t) pane]->action;
    button.setButtonText (label);
    button.setTooltip (hint);
    button.onClick = std::move (callback);
}

void PaneArea::setActionEnabled (Pane pane, bool enabled)
{
    holders[(size_t) pane]->action.setEnabled (enabled);
}

void PaneArea::setLayout (const PaneLayout& next)
{
    layout = next;
    const bool arrange = isPaneShown (Pane::Looper) && isPaneShown (Pane::Song);
    for (int p = 0; p < kPaneCount; ++p)
    {
        const bool show = isPaneShown ((Pane) p);
        auto& holder = *holders[(size_t) p];
        holder.setVisible (show);
        if (show)
            holder.updateHeader (layout.visibleCount() > 1, layout.focused == (Pane) p, arrange);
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
    if (activeEdge >= Pane::Count || ! isPaneShown (Pane::Looper) || ! isPaneShown (Pane::Song))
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
            // A header command changes the view, not the transport target.
            const auto& holder = *holders[(size_t) p];
            if (e.originalComponent != &holder.focus && e.originalComponent != &holder.action)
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

std::pair<std::vector<Pane>, std::vector<Pane>> PaneArea::visibleGroups() const
{
    std::pair<std::vector<Pane>, std::vector<Pane>> groups;
    for (auto p : PaneLayout::kMainGroup)
        if (layout.isVisible (p)) groups.first.push_back (p);
    for (auto p : PaneLayout::kToolGroup)
        if (layout.isVisible (p)) groups.second.push_back (p);
    return groups;
}

juce::Point<int> PaneArea::minimumSize() const
{
    if (layout.focused != Pane::Count)
        return splitMinimums[(size_t) layout.focused].translated (0, -kPaneHeader);
    const auto [mainPanes, toolPanes] = visibleGroups();
    const bool stack = layout.arrangement == PaneArrangement::Stack, row = layout.arrangement == PaneArrangement::Row;
    if (toolPanes.empty())
        return groupMinimum (mainPanes, ! stack);
    if (mainPanes.empty())
        return groupMinimum (toolPanes, row);
    const auto along = [] (juce::Point<int> a, juce::Point<int> b) { return juce::Point<int> (a.x + kDividerSize + b.x, juce::jmax (a.y, b.y)); };
    const auto above = [] (juce::Point<int> a, juce::Point<int> b) { return juce::Point<int> (juce::jmax (a.x, b.x), a.y + kDividerSize + b.y); };
    if (stack)
        return above (groupMinimum (mainPanes, false), groupMinimum (toolPanes, false));
    if (row)
        return along (groupMinimum (mainPanes, true), groupMinimum (toolPanes, true));
    const auto beside = along (groupMinimum (mainPanes, true), groupMinimum (toolPanes, false));
    if (mainPanes.size() < 2)
        return beside;
    // columns: the tools move below when they do not fit beside (resized()), and either must be high enough
    const auto below = above (groupMinimum (mainPanes, true), groupMinimum (toolPanes, true));
    return { juce::jmin (beside.x, below.x), juce::jmax (beside.y, below.y) };
}

bool PaneArea::toolsGoBelow (const std::vector<Pane>& mainPanes, const std::vector<Pane>& toolPanes) const
{
    // Keep adjacent main panes usable when adding tools: unless the window is wide, the tools share a row
    // below them. An explicit Row or Stack wins.
    if (layout.arrangement != PaneArrangement::Columns || mainPanes.size() < 2 || toolPanes.empty())
        return false;
    const auto mainMinimum = groupMinimum (mainPanes, true), below = groupMinimum (toolPanes, true);
    const auto column = kDividerSize + groupMinimum (toolPanes, false).x;
    if (getWidth() < mainMinimum.x + column)
        return true;
    auto roomy = kDividerSize * ((int) mainPanes.size() - 1);
    for (auto p : mainPanes)
        roomy += juce::jmax (roomyWidths[(size_t) p], splitMinimums[(size_t) p].x);
    auto needed = roomy + column;
    if (layout.preset() != PanePreset::Default && layout.isVisible (Pane::Looper))
    {
        // equal shares, and the tools may get more than they need: Loops still has to fit in its share
        const auto count = (int) mainPanes.size();
        const auto main = count * roomyWidths[(size_t) Pane::Looper] + kDividerSize * (count - 1);
        needed = juce::jmax (needed, kDividerSize + (int) std::ceil (main / layout.balancedMainSplit()));
    }
    return getWidth() < needed && getWidth() >= below.x
           && getHeight() >= mainMinimum.y + kDividerSize + below.y;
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
    if (const auto focused = layout.focused; focused != Pane::Count)
    {
        for (auto& divider : dividers)
            divider->setVisible (false);
        holders[(size_t) focused]->setBounds (getLocalBounds());
        return;
    }

    const auto [mainPanes, toolPanes] = visibleGroups();

    const bool toolsBelow = toolsGoBelow (mainPanes, toolPanes);
    const bool mainHorizontal = layout.arrangement != PaneArrangement::Stack;
    const bool outerHorizontal = mainHorizontal && ! toolsBelow;
    const bool toolHorizontal = layout.arrangement == PaneArrangement::Row || toolsBelow;

    int next = 0;
    auto area = getLocalBounds();
    if (! mainPanes.empty() && ! toolPanes.empty())
    {
        const auto mainMin = groupMinimum (mainPanes, mainHorizontal), toolMin = groupMinimum (toolPanes, toolHorizontal);
        const auto total = (outerHorizontal ? area.getWidth() : area.getHeight()) - kDividerSize;
        const auto size = paneSplitPixels (total, toolsBelow ? layout.belowSplit : layout.mainSplit, outerHorizontal ? mainMin.x : mainMin.y,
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

    for (int i = next; i < kMaxDividers; ++i)
        dividers[(size_t) i]->setVisible (false);
}

void PaneArea::dragDivider (int which, juce::Point<int> at, bool reset)
{
    if (layout.focused != Pane::Count || which < 0 || which >= kMaxDividers)
        return;
    const auto link = links[(size_t) which];
    const auto extent = (link.horizontal ? link.region.getWidth() : link.region.getHeight()) - kDividerSize;
    if (extent <= 0 || link.a >= Pane::Count)
        return;
    const auto offset = (link.horizontal ? at.x - link.region.getX() : at.y - link.region.getY()) - kDividerSize / 2;
    const auto fraction = (double) offset / (double) extent;
    const auto [mainPanes, toolPanes] = visibleGroups();
    if (link.b == Pane::Count && toolsGoBelow (mainPanes, toolPanes))
        layout.setBelowSplit (reset ? PaneLayout::kDefaultBelow : fraction);
    else if (link.b == Pane::Count)
        layout.setMainSplit (reset ? layout.balancedMainSplit() : fraction);
    else if (reset)
        layout.resetPair (link.a, link.b);
    else
        layout.setPairSplit (link.a, link.b, fraction);
    resized();
    if (reset && onLayoutChanged) onLayoutChanged();
}
} // namespace lm
