#pragma once

namespace lm
{
/** Where a scrolled view that shows [viewStart, viewStart + viewSize) of its content moves to so
    that [start, end) is on screen: the least scroll that shows all of it; a range longer than
    the view shows its start. One axis; pure, so it is tested offline. */
constexpr int scrollToShow (int viewStart, int viewSize, int start, int end) noexcept
{
    if (end - start > viewSize || start < viewStart)
        return start;
    if (end > viewStart + viewSize)
        return end - viewSize;
    return viewStart;
}

/** The range to bring on screen for an opened drawer under its row: the row and the drawer when
    both fit in `viewSize`, else the drawer alone (scrolled in from below, it sits at the view's
    bottom under as much of its row as fits). */
struct RevealRange { int start = 0, end = 0; };
constexpr RevealRange drawerRevealRange (int rowStart, int drawerStart, int drawerEnd, int viewSize) noexcept
{
    const auto start = rowStart < drawerStart ? rowStart : drawerStart;
    if (drawerEnd - start <= viewSize)
        return { start, drawerEnd };
    return { drawerStart, drawerEnd };
}
} // namespace lm
