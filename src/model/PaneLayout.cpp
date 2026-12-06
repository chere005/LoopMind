#include "PaneLayout.h"

#include <algorithm>
#include <cmath>

namespace lm
{
const char* paneName (Pane p) noexcept
{
    switch (p)
    {
        case Pane::Looper:     return "LOOPER";
        case Pane::Keys:       return "KEYS";
        case Pane::Pedalboard: return "PEDALBOARD";
        case Pane::Count:      break;
    }
    return "";
}

const char* paneArrangementName (PaneArrangement a) noexcept
{
    switch (a)
    {
        case PaneArrangement::Columns: return "Looper beside Pedalboard / Keys";
        case PaneArrangement::Row:     return "All side by side";
        case PaneArrangement::Stack:   return "All stacked";
        case PaneArrangement::Count:   break;
    }
    return "";
}

namespace
{
const char* paneId (Pane p) noexcept
{
    switch (p)
    {
        case Pane::Looper:     return "looper";
        case Pane::Keys:       return "keys";
        case Pane::Pedalboard: return "pedalboard";
        case Pane::Count:      break;
    }
    return "";
}

const char* arrangementId (PaneArrangement a) noexcept
{
    switch (a)
    {
        case PaneArrangement::Columns: return "columns";
        case PaneArrangement::Row:     return "row";
        case PaneArrangement::Stack:   return "stack";
        case PaneArrangement::Count:   break;
    }
    return "columns";
}

double clampSplit (double v, double fallback) noexcept
{
    if (! std::isfinite (v))
        return fallback;
    return std::clamp (v, PaneLayout::kMinSplit, PaneLayout::kMaxSplit);
}
} // namespace

int PaneLayout::visibleCount() const noexcept
{
    return (int) std::count (visible.begin(), visible.end(), true);
}

bool PaneLayout::setVisible (Pane p, bool show)
{
    if (p >= Pane::Count || visible[(size_t) p] == show)
        return false;
    if (! show && visibleCount() <= 1)
        return false;   // one view always stays up
    visible[(size_t) p] = show;
    return true;
}

bool PaneLayout::toggle (Pane p)
{
    return p < Pane::Count && setVisible (p, ! visible[(size_t) p]);
}

void PaneLayout::showOnly (Pane p)
{
    if (p >= Pane::Count)
        return;
    visible.fill (false);
    visible[(size_t) p] = true;
}

void PaneLayout::setSplits (double main, double stack) noexcept
{
    mainSplit = clampSplit (main, mainSplit);
    stackSplit = clampSplit (stack, stackSplit);
}

void PaneLayout::boardModeChanged (BoardMode now)
{
    const bool looper = isVisible (Pane::Looper), pedalboard = isVisible (Pane::Pedalboard);
    if (looper == pedalboard)
        return;
    visible[(size_t) Pane::Looper] = now == BoardMode::Loop;
    visible[(size_t) Pane::Pedalboard] = now == BoardMode::Pedalboard;
}

juce::var PaneLayout::toVar() const
{
    auto* o = new juce::DynamicObject();
    juce::Array<juce::var> shown;
    for (int p = 0; p < kPaneCount; ++p)
        if (visible[(size_t) p])
            shown.add (juce::String (paneId ((Pane) p)));
    o->setProperty ("visible", shown);
    o->setProperty ("arrangement", juce::String (arrangementId (arrangement)));
    o->setProperty ("mainSplit", mainSplit);
    o->setProperty ("stackSplit", stackSplit);
    return juce::var (o);
}

PaneLayout PaneLayout::fromVar (const juce::var& v, BoardMode legacyMode)
{
    PaneLayout layout;
    if (! v.isObject())
    {
        // settings from before panes: the one view of the saved board mode
        layout.showOnly (legacyMode == BoardMode::Pedalboard ? Pane::Pedalboard : Pane::Looper);
        return layout;
    }
    if (const auto* shown = v.getProperty ("visible", {}).getArray())
    {
        layout.visible.fill (false);
        for (const auto& id : *shown)
            for (int p = 0; p < kPaneCount; ++p)
                if (id.toString() == paneId ((Pane) p))
                    layout.visible[(size_t) p] = true;
        if (layout.visibleCount() == 0)
            layout.showOnly (legacyMode == BoardMode::Pedalboard ? Pane::Pedalboard : Pane::Looper);
    }
    const auto arrangement = v.getProperty ("arrangement", "columns").toString();
    for (int a = 0; a < (int) PaneArrangement::Count; ++a)
        if (arrangement == arrangementId ((PaneArrangement) a))
            layout.arrangement = (PaneArrangement) a;
    const auto number = [&v] (const char* name, double fallback)
    {
        const auto value = v.getProperty (name, {});
        return value.isDouble() || value.isInt() || value.isInt64() ? (double) value : fallback;
    };
    layout.setSplits (number ("mainSplit", layout.mainSplit), number ("stackSplit", layout.stackSplit));
    return layout;
}

int paneSplitPixels (int total, double fraction, int minFirst, int minSecond) noexcept
{
    total = std::max (0, total);
    minFirst = std::max (0, minFirst);
    minSecond = std::max (0, minSecond);
    if (! std::isfinite (fraction))
        fraction = 0.5;
    const auto wanted = (int) std::lround (total * std::clamp (fraction, 0.0, 1.0));
    if (minFirst + minSecond > total)
    {
        // not enough room for both minimums: share in proportion to them
        const auto sum = minFirst + minSecond;
        return sum > 0 ? (int) ((int64_t) total * minFirst / sum) : total / 2;
    }
    return std::clamp (wanted, minFirst, total - minSecond);
}

const char* footerBoardName (FooterBoard f) noexcept
{
    switch (f)
    {
        case FooterBoard::Auto:    return "Auto (one line beside the Pedalboard)";
        case FooterBoard::Full:    return "Always the full board";
        case FooterBoard::Compact: return "Always one line";
        case FooterBoard::Count:   break;
    }
    return "";
}

const char* footerBoardId (FooterBoard f) noexcept
{
    switch (f)
    {
        case FooterBoard::Full:    return "full";
        case FooterBoard::Compact: return "compact";
        case FooterBoard::Auto:
        case FooterBoard::Count:   break;
    }
    return "auto";
}

FooterBoard footerBoardFromId (const juce::String& id) noexcept
{
    for (int f = 0; f < (int) FooterBoard::Count; ++f)
        if (id == footerBoardId ((FooterBoard) f))
            return (FooterBoard) f;
    return FooterBoard::Auto;
}

bool footerBoardCompact (FooterBoard f, const PaneLayout& layout) noexcept
{
    switch (f)
    {
        case FooterBoard::Full:    return false;
        case FooterBoard::Compact: return true;
        case FooterBoard::Auto:
        case FooterBoard::Count:   break;
    }
    return layout.isVisible (Pane::Pedalboard);
}
} // namespace lm
