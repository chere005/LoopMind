#pragma once

#include "../midi/FbvShortboard.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace lm
{
/** The main area's views. Any combination can be on screen at once. Appended, never reordered:
    saved settings name panes, and old ones list only the first three. */
enum class Pane : uint8_t { Looper, Keys, Pedalboard, Song, Edit, Count };
constexpr int kPaneCount = (int) Pane::Count;

/** How the visible panes share the main area. Two groups: the main group (Looper, Song) and the
    tool group (Pedalboard, Keys, Edit), each in that order.
      Columns: main group on the left (Looper | Song), tool group on the right, stacked.
      Row:     every pane side by side (wide windows).
      Stack:   every pane above the next (narrow, tall windows).
    One visible pane always fills the area. */
enum class PaneArrangement : uint8_t { Columns, Row, Stack, Count };

const char* paneName (Pane) noexcept;               // "LOOPER", "KEYS", "PEDALBOARD", "SONG", "EDIT"
const char* paneArrangementName (PaneArrangement) noexcept;

/** Which views are up, how they are arranged, and where the dividers sit. Independent of the
    board mode (LOOPER / PEDALBOARD decides what the footswitches do): hiding the pane of the
    active board mode changes nothing on the board. Saved in AppSettings ("panes"). */
struct PaneLayout
{
    std::array<bool, kPaneCount> visible { true, false, false, false, false };
    PaneArrangement arrangement = PaneArrangement::Columns;
    /** Main / tool divider: the main group's share (Columns / Row: width; Stack: height). */
    double mainSplit = 0.58;
    /** The Pedalboard's share of the space Pedalboard and Keys share (kept in step with weights). */
    double stackSplit = 0.5;
    /** Each pane's size relative to the others in its group (1 = an equal share). */
    std::array<double, kPaneCount> weights { 1.0, 1.0, 1.0, 1.0, 1.0 };

    static constexpr double kMinSplit = 0.15, kMaxSplit = 0.85;

    /** The groups, each in screen order: Looper | Song, and Pedalboard / Keys / Edit. */
    static constexpr std::array<Pane, 2> kMainGroup { Pane::Looper, Pane::Song };
    static constexpr std::array<Pane, 3> kToolGroup { Pane::Pedalboard, Pane::Keys, Pane::Edit };
    static bool isMainPane (Pane p) noexcept { return p == Pane::Looper || p == Pane::Song; }

    bool isVisible (Pane p) const noexcept { return p < Pane::Count && visible[(size_t) p]; }
    int visibleCount() const noexcept;
    /** Show or hide a pane. Hiding the last visible one is refused (false): one view stays up. */
    bool toggle (Pane);
    bool setVisible (Pane, bool);
    void showOnly (Pane);
    /** The main / tool divider and the Pedalboard / Keys one (weights follow the second). */
    void setSplits (double main, double stack) noexcept;
    void setMainSplit (double main) noexcept { mainSplit = std::isfinite (main) ? std::clamp (main, kMinSplit, kMaxSplit) : mainSplit; }
    /** Drag the divider between neighbours `a` and `b`: `a` gets `fraction` of their joint weight. */
    void setPairSplit (Pane a, Pane b, double fraction) noexcept;
    /** Double-click a divider between `a` and `b`: equal shares. */
    void resetPair (Pane a, Pane b) noexcept { setPairSplit (a, b, 0.5); }
    /** Every divider back to its default. */
    void centreAll() noexcept;

    /** The board mode changed (Tab, FUNCTION 2, the board strip). With exactly one of the
        Looper / Pedalboard panes up, that single board view follows the new mode, as the one
        view did before panes existed. With both (or neither) up, nothing moves. Keys are never
        touched. */
    void boardModeChanged (BoardMode now);

    juce::var toVar() const;
    /** `legacyMode`: the saved board mode, used when the settings predate panes (its view). */
    static PaneLayout fromVar (const juce::var&, BoardMode legacyMode = BoardMode::Loop);

    bool operator== (const PaneLayout&) const = default;
};

/** The footer board strip (the switches and what they do now, read from the floor).
      Auto:    the full board, condensed to one line (the live track, the board mode, the
               pedal) while the Pedalboard pane is up: it already shows every switch.
      Full:    always the full board.
      Compact: always the one line (the B key / Board shows the full board).
    Saved in AppSettings ("footerBoard"); settings without it are Auto. */
enum class FooterBoard : uint8_t { Auto, Full, Compact, Count };

const char* footerBoardName (FooterBoard) noexcept;    // "Auto (compact beside the Pedalboard)", ...
const char* footerBoardId (FooterBoard) noexcept;      // "auto", "full", "compact"
FooterBoard footerBoardFromId (const juce::String&) noexcept;   // unknown: Auto
/** Is the footer strip condensed to one line for these panes? */
bool footerBoardCompact (FooterBoard, const PaneLayout&) noexcept;

/** One divider along `total` pixels: the first part's size for `fraction`, keeping each part at
    least its minimum when the total allows (else sharing what there is in proportion). */
int paneSplitPixels (int total, double fraction, int minFirst, int minSecond) noexcept;

/** n panes in a run along `total` pixels (dividers already taken off): sizes in proportion to
    `weights`, each at least its minimum when the total allows (else shared in proportion to the
    minimums). Two panes give what paneSplitPixels does. The sizes add up to `total`. */
std::vector<int> paneRunPixels (int total, const std::vector<double>& weights, const std::vector<int>& minimums);
} // namespace lm
