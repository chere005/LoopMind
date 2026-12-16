#pragma once

#include "../midi/FbvShortboard.h"

#include <algorithm>
#include <array>

namespace lm
{
/** Where the Pedalboard view (src/ui/PedalboardView) puts things, as plain integer boxes so the
    layout is testable without a GUI. It is the same in LOOPER and PEDALBOARD: the bottom strip
    (PEDALBOARD's rack of effects on no switch, LOOPER's preset list) is always reserved, so the
    thirteen switch tiles, the display and the pedal never move or resize when the board switches
    mode or the rack fills or empties. */
namespace PedalboardLayout
{
    struct Box
    {
        int x = 0, y = 0, w = 0, h = 0;

        bool operator== (const Box&) const noexcept = default;
        int right() const noexcept { return x + w; }
        int bottom() const noexcept { return y + h; }
        bool isEmpty() const noexcept { return w <= 0 || h <= 0; }
        bool intersects (const Box& o) const noexcept
        {
            return ! isEmpty() && ! o.isEmpty() && x < o.right() && o.x < right() && y < o.bottom() && o.y < bottom();
        }
        Box reduced (int dx, int dy) const noexcept { return { x + dx, y + dy, std::max (0, w - 2 * dx), std::max (0, h - 2 * dy) }; }
        Box removeFromTop (int amount) noexcept
        {
            amount = std::clamp (amount, 0, h);
            const Box taken { x, y, w, amount };
            y += amount;
            h -= amount;
            return taken;
        }
        Box removeFromBottom (int amount) noexcept
        {
            amount = std::clamp (amount, 0, h);
            h -= amount;
            return { x, y + h, w, amount };
        }
        Box removeFromLeft (int amount) noexcept
        {
            amount = std::clamp (amount, 0, w);
            const Box taken { x, y, amount, h };
            x += amount;
            w -= amount;
            return taken;
        }
        Box removeFromRight (int amount) noexcept
        {
            amount = std::clamp (amount, 0, w);
            w -= amount;
            return { x + w, y, amount, h };
        }
    };

    constexpr int kRackHeadingWidth = 96;

    struct Layout
    {
        Box header;        // the title row (mode title, Save preset, Save as default, LOOPER switches, ?)
        Box board;         // the five columns x three rows of switches
        std::array<Box, kNumBoardSlots> cells {};   // the thirteen footswitches (empty for the pedal slots)
        Box display;       // the board's display (columns 4-5 of the back row)
        Box pedal;         // the expression pedal column
        Box wah;           // the wah's controls, under the pedal's sweep
        Box strip;         // the bottom strip: PEDALBOARD's rack, LOOPER's preset list (heading excluded)
        Box stripHeading;  // "RACK (no switch)" / "PRESETS"
    };

    /** Column 0..4 and row 0 (back) .. 2 (front) of a footswitch on the board; {-1, -1} for the pedal slots. */
    inline std::array<int, 2> cellOf (BoardSlot slot) noexcept
    {
        switch (slot)
        {
            case BoardSlot::BankUp:     return { 0, 0 };
            case BoardSlot::Function1:  return { 1, 0 };
            case BoardSlot::Function2:  return { 2, 0 };
            case BoardSlot::BankDown:   return { 0, 1 };
            case BoardSlot::Stomp:      return { 1, 1 };
            case BoardSlot::Modulation: return { 2, 1 };
            case BoardSlot::Delay:      return { 3, 1 };
            case BoardSlot::Reverb:     return { 4, 1 };
            case BoardSlot::A:          return { 0, 2 };
            case BoardSlot::B:          return { 1, 2 };
            case BoardSlot::C:          return { 2, 2 };
            case BoardSlot::D:          return { 3, 2 };
            case BoardSlot::Tap:        return { 4, 2 };
            default:                    return { -1, -1 };
        }
    }

    /** The view's layout for a `width` x `height` pane. Nothing here depends on the board mode or
        on how many effects sit in the rack. */
    inline Layout compute (int width, int height) noexcept
    {
        Layout layout;
        // In a short pane keep two lines per switch (assignment and action) by
        // spending less of the height on gutters and the expression pedal.
        const bool shortPane = height < 360;
        const auto gap = shortPane || width < 680 ? 2 : 6;
        auto area = Box { 0, 0, std::max (0, width), std::max (0, height) }.reduced (width < 680 ? 6 : 12, shortPane ? 4 : 8);
        layout.header = area.removeFromTop (shortPane ? 30 : 34);
        area.removeFromTop (gap);

        // the bottom strip: always there (empty PEDALBOARD rack included), so the tiles keep their place
        auto strip = area.removeFromBottom (std::clamp (area.h / 5, height >= 340 ? 76 : 60, 116));
        area.removeFromBottom (gap);
        layout.stripHeading = strip.removeFromLeft (kRackHeadingWidth);
        layout.strip = strip;

        // five columns of switches, the pedal at the right with the wah's own controls under its sweep
        auto pedalColumn = area.removeFromRight (std::clamp (area.w / 7, width < 680 ? 78 : 120, 220));
        area.removeFromRight (gap);
        layout.wah = pedalColumn.removeFromBottom (std::clamp (pedalColumn.h / 3, shortPane ? 40 : 70, 130));
        pedalColumn.removeFromBottom (4);
        layout.pedal = pedalColumn;
        layout.board = area;

        const int cellW = area.w / 5;
        const int cellH = area.h / 3;
        const auto cell = [&] (int column, int row, int span)
        {
            return Box { area.x + column * cellW, area.y + row * cellH, cellW * span, cellH }.reduced (gap / 2, gap / 2);
        };
        for (int s = 0; s < kNumBoardSlots; ++s)
        {
            const auto at = cellOf ((BoardSlot) s);
            if (at[0] >= 0)
                layout.cells[(size_t) s] = cell (at[0], at[1], 1);
        }
        layout.display = cell (3, 0, 2);
        return layout;
    }

    /** The width of each of `count` items side by side in the strip (at most 230 px). */
    inline int stripItemWidth (const Layout& layout, int count) noexcept
    {
        return count > 0 ? std::min (230, layout.strip.w / count) : 0;
    }
} // namespace PedalboardLayout
} // namespace lm
