#pragma once

#include "../midi/FbvShortboard.h"

#include <juce_core/juce_core.h>

#include <array>
#include <cstdint>

namespace lm
{
/** The main area's views. Any combination can be on screen at once. */
enum class Pane : uint8_t { Looper, Keys, Pedalboard, Count };
constexpr int kPaneCount = (int) Pane::Count;

/** How the visible panes share the main area.
      Columns: the Looper on the left; Pedalboard over Keys in the right-hand column.
      Row:     every pane side by side (wide windows).
      Stack:   every pane above the next (narrow, tall windows).
    One visible pane always fills the area. */
enum class PaneArrangement : uint8_t { Columns, Row, Stack, Count };

const char* paneName (Pane) noexcept;               // "LOOPER", "KEYS", "PEDALBOARD"
const char* paneArrangementName (PaneArrangement) noexcept;

/** Which views are up, how they are arranged, and where the dividers sit. Independent of the
    board mode (LOOPER / PEDALBOARD decides what the footswitches do): hiding the pane of the
    active board mode changes nothing on the board. Saved in AppSettings ("panes"). */
struct PaneLayout
{
    std::array<bool, kPaneCount> visible { true, false, false };
    PaneArrangement arrangement = PaneArrangement::Columns;
    /** First divider: the Looper's share (Columns / Row: width; Stack: height). */
    double mainSplit = 0.58;
    /** Second divider: the Pedalboard's share of the space Pedalboard and Keys share. */
    double stackSplit = 0.5;

    static constexpr double kMinSplit = 0.15, kMaxSplit = 0.85;

    bool isVisible (Pane p) const noexcept { return p < Pane::Count && visible[(size_t) p]; }
    int visibleCount() const noexcept;
    /** Show or hide a pane. Hiding the last visible one is refused (false): one view stays up. */
    bool toggle (Pane);
    bool setVisible (Pane, bool);
    void showOnly (Pane);
    void setSplits (double main, double stack) noexcept;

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
} // namespace lm
