#include "PaneLayout.h"

#include <algorithm>
#include <cmath>

namespace lm
{
const char* paneName (Pane p) noexcept
{
    switch (p)
    {
        case Pane::Looper:     return "Loops";
        case Pane::Keys:       return "Keys";
        case Pane::Pedalboard: return "Pedalboard";
        case Pane::Song:       return "Multitrack";
        case Pane::Edit:       return "Track";
        case Pane::Count:      break;
    }
    return "";
}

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

const char* paneArrangementName (PaneArrangement a) noexcept
{
    switch (a)
    {
        case PaneArrangement::Columns: return "Main panes beside Pedalboard / Keys";
        case PaneArrangement::Row:     return "All side by side";
        case PaneArrangement::Stack:   return "All stacked";
        case PaneArrangement::Count:   break;
    }
    return "";
}

const char* panePresetName (PanePreset p) noexcept
{
    switch (p)
    {
        case PanePreset::Default: return "Tiles";
        case PanePreset::Perform: return "Perform";
        case PanePreset::Arrange: return "Arrange";
        case PanePreset::Studio:  return "Studio";
        case PanePreset::Focus:   return "Focus";
        case PanePreset::Custom:  return "Custom";
    }
    return "";
}

namespace
{
// Columns places the main panes side by side and stacks the tools on the right.
constexpr std::array<std::array<bool, kPaneCount>, (size_t) PanePreset::Focus> presetPanes {{
    // Looper, Keys, Pedalboard, Song, Edit
    { true, true,  true,  true,  false },   // Tiles
    { true, false, false, false, false },   // Perform
    { true, false, false, true,  false },   // Arrange
    { true, true,  true,  false, false }    // Studio
}};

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

PanePreset PaneLayout::preset() const noexcept
{
    if (focused < Pane::Count)
        return PanePreset::Focus;
    if (arrangement == PaneArrangement::Columns)
        for (size_t i = 0; i < presetPanes.size(); ++i)
            if (visible == presetPanes[i])
                return (PanePreset) i;
    return PanePreset::Custom;
}

void PaneLayout::applyPreset (PanePreset p, bool reset) noexcept
{
    if (p >= PanePreset::Custom)
        return;
    if (p == PanePreset::Focus)
    {
        // Enter on the first pane in screen order, even in a tools-only layout.
        if (focused < Pane::Count)
            return;
        for (auto pane : { Pane::Looper, Pane::Song, Pane::Edit, Pane::Pedalboard, Pane::Keys })
            if (isVisible (pane))
            {
                setFocus (pane);
                return;
            }
        setFocus (Pane::Looper);
        return;
    }
    setFocus (Pane::Count);
    arrangement = PaneArrangement::Columns;
    visible = presetPanes[(size_t) p];
    if (p == PanePreset::Default)
    {
        belowSplit = reset ? kDefaultBelow : defaultBelow;   // before setSplits, which remembers what is up
        const auto loops = reset ? kDefaultLoops : defaultLoops;
        weights[(size_t) Pane::Looper] = clampWeight (2.0 * loops);
        weights[(size_t) Pane::Song] = clampWeight (2.0 - 2.0 * loops);
        setSplits (reset ? kDefaultSplit : defaultSplit, reset ? kDefaultStack : defaultStack);
    }
    else if (p == PanePreset::Arrange)
    {
        weights[(size_t) Pane::Looper] = weights[(size_t) Pane::Song] = 1.0;
        setPairSplit (Pane::Looper, Pane::Song, reset ? kArrangeSplit : arrangeSplit);
    }
    else if (p == PanePreset::Studio)
        setSplits (reset ? kStudioSplit : studioSplit, reset ? 0.5 : studioStack);
}

void PaneLayout::rememberPresetSplits() noexcept
{
    const auto share = [this] (Pane a, Pane b)
    {
        const auto first = weights[(size_t) a];
        return clampSplit (first / (first + weights[(size_t) b]), 0.5);
    };
    if (const auto current = preset(); current == PanePreset::Arrange)
        arrangeSplit = share (Pane::Looper, Pane::Song);
    else if (current == PanePreset::Studio)
    {
        studioSplit = mainSplit;
        studioStack = share (Pane::Pedalboard, Pane::Keys);
    }
    else if (current == PanePreset::Default)
    {
        defaultSplit = mainSplit;
        defaultLoops = share (Pane::Looper, Pane::Song);
        defaultStack = share (Pane::Pedalboard, Pane::Keys);
        defaultBelow = belowSplit;
    }
}

bool PaneLayout::setVisible (Pane p, bool show)
{
    if (p >= Pane::Count || visible[(size_t) p] == show)
        return false;
    if (! show && visibleCount() <= 1)
        return false;   // one view always stays up
    visible[(size_t) p] = show;
    if (const auto named = preset(); ! show && named != PanePreset::Custom)
        applyPreset (named);
    else
        centreAll();
    return true;
}

void PaneLayout::setArrangement (PaneArrangement next) noexcept
{
    if (focused < Pane::Count || next >= PaneArrangement::Count || arrangement == next)
        return;
    arrangement = next;
    if (const auto named = preset(); named != PanePreset::Custom)
        applyPreset (named);
    else
        centreAll();
}

bool PaneLayout::toggle (Pane p)
{
    if (p >= Pane::Count)
        return false;
    if (focused < Pane::Count)
    {
        setFocus (p);
        return true;
    }
    return setVisible (p, ! isVisible (p));
}

void PaneLayout::showOnly (Pane p)
{
    if (p >= Pane::Count)
        return;
    setFocus (Pane::Count);
    visible.fill (false);
    visible[(size_t) p] = true;
}

void PaneLayout::setSplits (double main, double stack) noexcept
{
    mainSplit = clampSplit (main, mainSplit);
    stackSplit = clampSplit (stack, stackSplit);
    weights[(size_t) Pane::Pedalboard] = clampWeight (2.0 * stackSplit);
    weights[(size_t) Pane::Keys] = clampWeight (2.0 - 2.0 * stackSplit);
    rememberPresetSplits();
}

void PaneLayout::setMainSplit (double main) noexcept
{
    mainSplit = clampSplit (main, mainSplit);
    rememberPresetSplits();
}

void PaneLayout::setBelowSplit (double main) noexcept
{
    belowSplit = clampSplit (main, belowSplit);
    rememberPresetSplits();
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
    rememberPresetSplits();
}

double PaneLayout::balancedMainSplit() const noexcept
{
    const int main = (int) std::count_if (kMainGroup.begin(), kMainGroup.end(), [this] (Pane p) { return isVisible (p); });
    const int tools = visibleCount() - main;
    if (main == 0 || tools == 0)
        return 0.5;
    // A vertical tool stack takes one column. In a row or stack every pane takes one share.
    const auto shares = main + (arrangement == PaneArrangement::Columns ? 1 : tools);
    // Keep recurring fractions such as 2/3 stable through the settings JSON round trip.
    return std::round (1.0e9 * main / shares) / 1.0e9;
}

void PaneLayout::centreAll() noexcept
{
    weights.fill (1.0);
    mainSplit = balancedMainSplit();
    stackSplit = 0.5;
    belowSplit = kDefaultBelow;
}

void PaneLayout::boardModeChanged (BoardMode now)
{
    if (preset() != PanePreset::Custom)
        return;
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
    if (focused < Pane::Count)
        o->setProperty ("focused", juce::String (paneId (focused)));
    o->setProperty ("arrangement", juce::String (arrangementId (arrangement)));
    o->setProperty ("mainSplit", mainSplit);
    o->setProperty ("stackSplit", stackSplit);
    o->setProperty ("belowSplit", belowSplit);
    o->setProperty ("arrangeSplit", arrangeSplit);
    o->setProperty ("studioSplit", studioSplit);
    o->setProperty ("studioStack", studioStack);
    o->setProperty ("defaultSplit", defaultSplit);
    o->setProperty ("defaultLoops", defaultLoops);
    o->setProperty ("defaultStack", defaultStack);
    o->setProperty ("defaultBelow", defaultBelow);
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
    layout.belowSplit = clampSplit (number ("belowSplit", layout.belowSplit), layout.belowSplit);
    // An older layout that matches a preset contributes its actual on-screen divider positions.
    layout.rememberPresetSplits();
    const auto split = [&number] (const char* key, double fallback)
    {
        return clampSplit (number (key, fallback), fallback);
    };
    layout.arrangeSplit = split ("arrangeSplit", layout.arrangeSplit);
    layout.studioSplit = split ("studioSplit", layout.studioSplit);
    layout.studioStack = split ("studioStack", layout.studioStack);
    layout.defaultSplit = split ("defaultSplit", layout.defaultSplit);
    layout.defaultLoops = split ("defaultLoops", layout.defaultLoops);
    layout.defaultStack = split ("defaultStack", layout.defaultStack);
    layout.defaultBelow = split ("defaultBelow", layout.defaultBelow);
    if (std::abs (layout.defaultLoops - kDefaultLoopsBefore64) < 1.0e-9)   // the old default, not a choice
    {
        layout.defaultLoops = kDefaultLoops;
        auto& loops = layout.weights[(size_t) Pane::Looper];
        auto& song = layout.weights[(size_t) Pane::Song];
        if (layout.preset() == PanePreset::Default && std::abs (loops / (loops + song) - kDefaultLoopsBefore64) < 1.0e-6)
        {
            loops = clampWeight (2.0 * kDefaultLoops);
            song = clampWeight (2.0 - 2.0 * kDefaultLoops);
        }
    }
    // Read the base layout first so legacy divider settings still seed the correct preset.
    if (const auto focus = v.getProperty ("focused", {}); focus.isString())
        for (int p = 0; p < kPaneCount; ++p)
            if (focus.toString() == paneId ((Pane) p))
                layout.setFocus ((Pane) p);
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
        case FooterBoard::Auto:    return "Auto (hide in Arrange or with Pedalboard)";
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
    if (layout.focused < Pane::Count)
        return true;
    switch (f)
    {
        case FooterBoard::Full:    return false;
        case FooterBoard::Hidden:  return true;
        case FooterBoard::Auto:
        case FooterBoard::Count:   break;
    }
    return layout.preset() == PanePreset::Arrange || layout.isVisible (Pane::Edit) || layout.isVisible (Pane::Pedalboard)
        || (layout.isVisible (Pane::Looper) && layout.isVisible (Pane::Song) && layout.visibleCount() > 2);
}
} // namespace lm
