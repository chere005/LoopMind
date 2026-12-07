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
        case Pane::Song:       return "SONG";
        case Pane::Edit:       return "EDIT";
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
        case Pane::Song:       return "song";
        case Pane::Edit:       return "edit";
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

double clampWeight (double v) noexcept
{
    if (! std::isfinite (v))
        return 1.0;
    return std::round (std::clamp (v, 0.05, 20.0) * 1.0e6) / 1.0e6;   // short, so it saves and reads back exactly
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
    weights[(size_t) Pane::Pedalboard] = clampWeight (2.0 * stackSplit);
    weights[(size_t) Pane::Keys] = clampWeight (2.0 - 2.0 * stackSplit);
}

void PaneLayout::setPairSplit (Pane a, Pane b, double fraction) noexcept
{
    if (a >= Pane::Count || b >= Pane::Count || a == b || ! std::isfinite (fraction))
        return;
    auto& wa = weights[(size_t) a];
    auto& wb = weights[(size_t) b];
    const auto total = wa + wb;
    const auto f = std::clamp (fraction, kMinSplit, kMaxSplit);
    wa = clampWeight (total * f);
    wb = clampWeight (total * (1.0 - f));
    if ((a == Pane::Pedalboard && b == Pane::Keys) || (a == Pane::Keys && b == Pane::Pedalboard))
        stackSplit = clampSplit (weights[(size_t) Pane::Pedalboard] / (weights[(size_t) Pane::Pedalboard] + weights[(size_t) Pane::Keys]), stackSplit);
}

void PaneLayout::centreAll() noexcept
{
    weights.fill (1.0);
    setSplits (PaneLayout().mainSplit, PaneLayout().stackSplit);
}

void PaneLayout::boardModeChanged (BoardMode now)
{
    const bool looper = isVisible (Pane::Looper), pedalboard = isVisible (Pane::Pedalboard);
    if (looper == pedalboard)
        return;
    // the PEDALBOARD pane shows both modes' switches: alone, it stays and follows the mode
    if (pedalboard)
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
    auto* w = new juce::DynamicObject();
    for (int p = 0; p < kPaneCount; ++p)
        w->setProperty (paneId ((Pane) p), weights[(size_t) p]);
    o->setProperty ("weights", juce::var (w));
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
    // per-pane weights; settings without them derive Pedalboard / Keys from stackSplit (done above)
    if (const auto saved = v.getProperty ("weights", {}); saved.isObject())
        for (int p = 0; p < kPaneCount; ++p)
        {
            const auto value = saved.getProperty (paneId ((Pane) p), {});
            if (value.isDouble() || value.isInt() || value.isInt64())
                layout.weights[(size_t) p] = clampWeight ((double) value);
        }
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

std::vector<int> paneRunPixels (int total, const std::vector<double>& weights, const std::vector<int>& minimums)
{
    const auto n = std::min (weights.size(), minimums.size());
    total = std::max (0, total);
    if (n == 0)
        return {};
    if (n == 1)
        return { total };
    std::vector<double> w (n);
    std::vector<int> m (n);
    double sumWeight = 0.0;
    int sumMin = 0;
    for (size_t i = 0; i < n; ++i)
    {
        w[i] = std::isfinite (weights[i]) && weights[i] > 0.0 ? weights[i] : 1.0;
        m[i] = std::max (0, minimums[i]);
        sumWeight += w[i];
        sumMin += m[i];
    }
    if (n == 2)
    {
        const auto first = paneSplitPixels (total, w[0] / sumWeight, m[0], m[1]);
        return { first, total - first };
    }

    std::vector<double> size (n, 0.0);
    if (sumMin > total)
    {
        for (size_t i = 0; i < n; ++i)
            size[i] = (double) total * (sumMin > 0 ? (double) m[i] / sumMin : 1.0 / (double) n);
    }
    else
    {
        // panes below their minimum are held there; the rest share what is left by weight
        std::vector<bool> held (n, false);
        for (bool again = true; again;)
        {
            again = false;
            double left = total, freeWeight = 0.0;
            for (size_t i = 0; i < n; ++i)
                if (held[i]) left -= m[i]; else freeWeight += w[i];
            for (size_t i = 0; i < n; ++i)
            {
                size[i] = held[i] ? (double) m[i] : left * w[i] / freeWeight;
                if (! held[i] && size[i] < m[i])
                {
                    held[i] = true;
                    again = true;
                }
            }
        }
    }
    std::vector<int> out (n);
    double edge = 0.0;
    int used = 0;
    for (size_t i = 0; i + 1 < n; ++i)
    {
        edge += size[i];
        out[i] = (int) std::lround (edge) - used;
        used += out[i];
    }
    out[n - 1] = total - used;
    return out;
}

const char* footerBoardName (FooterBoard f) noexcept
{
    switch (f)
    {
        case FooterBoard::Auto:    return "Auto (hidden beside the Pedalboard)";
        case FooterBoard::Full:    return "Always show it";
        case FooterBoard::Hidden:  return "Hidden (B shows the board)";
        case FooterBoard::Count:   break;
    }
    return "";
}

const char* footerBoardId (FooterBoard f) noexcept
{
    switch (f)
    {
        case FooterBoard::Full:    return "full";
        case FooterBoard::Hidden:  return "compact";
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

bool footerBoardHidden (FooterBoard f, const PaneLayout& layout) noexcept
{
    switch (f)
    {
        case FooterBoard::Full:    return false;
        case FooterBoard::Hidden:  return true;
        case FooterBoard::Auto:
        case FooterBoard::Count:   break;
    }
    return layout.isVisible (Pane::Pedalboard);
}
} // namespace lm
