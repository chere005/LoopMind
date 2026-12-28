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

/** How the visible panes share the main area. Two groups: the main group (Looper, Song, Edit) and the
    tool group (Pedalboard, Keys), each in that order.
      Columns: tools stack on the right, or sit below two or more main panes that another column would cramp.
      Row:     every pane side by side (wide windows).
      Stack:   every pane above the next (narrow, tall windows).
    One visible pane always fills the area. */
enum class PaneArrangement : uint8_t { Columns, Row, Stack, Count };

/** Focus shows one pane over the previous named or custom layout. */
enum class PanePreset : uint8_t { Default, Perform, Arrange, Studio, Focus, Custom };

const char* paneName (Pane) noexcept;   // user-facing name in every layout
const char* paneId (Pane) noexcept;     // stable project, settings and snapshot identifier
const char* paneArrangementName (PaneArrangement) noexcept;
const char* panePresetName (PanePreset) noexcept;

/** Which views are up, how they are arranged, and where the dividers sit. Independent of the
    board mode (LOOPER / PEDALBOARD decides what the footswitches do): hiding the pane of the
    active board mode changes nothing on the board. Saved in AppSettings ("panes"). */
struct PaneLayout
{
    PaneLayout() = default;
    explicit PaneLayout (PanePreset p) { applyPreset (p); }

    std::array<bool, kPaneCount> visible { true, false, false, false, false };
    Pane focused = Pane::Count;
    PaneArrangement arrangement = PaneArrangement::Columns;
    /** Main / tool divider: the main group's share (Columns / Row: width; Stack: height). */
    double mainSplit = 0.5;
    /** The main group's share of the height while Columns puts the tools below it. Tiles remembers its own. */
    double belowSplit = kDefaultBelow;
    /** The Pedalboard's share of the space Pedalboard and Keys share (kept in step with weights). */
    double stackSplit = 0.5;
    /** Each pane's size relative to the others in its group (1 = an equal share). */
    std::array<double, kPaneCount> weights { 1.0, 1.0, 1.0, 1.0, 1.0 };

    static constexpr double kMinSplit = 0.15, kMaxSplit = 0.85;
    static constexpr double kArrangeSplit = 0.46, kStudioSplit = 0.48;
    // Tiles: Loops and Multitrack over Pedalboard and Keys; in a very wide window the two are a column on the
    // right. Loops' share shows eight scenes from 2048 px.
    static constexpr double kDefaultSplit = 0.70, kDefaultLoops = 0.485, kDefaultStack = 0.485, kDefaultBelow = 0.70;
    static constexpr double kDefaultLoopsBefore64 = 0.45;   // saved by 6.3 and older when it was never dragged

    /** The groups, each in screen order: Looper | Song | Edit, and Pedalboard / Keys. */
    static constexpr std::array<Pane, 3> kMainGroup { Pane::Looper, Pane::Song, Pane::Edit };
    static constexpr std::array<Pane, 2> kToolGroup { Pane::Pedalboard, Pane::Keys };
    static bool isMainPane (Pane p) noexcept { return p == Pane::Looper || p == Pane::Song || p == Pane::Edit; }

    /** The underlying layout, including the panes that Restore will bring back. */
    bool isVisible (Pane p) const noexcept { return p < Pane::Count && visible[(size_t) p]; }
    int visibleCount() const noexcept;
    /** Focus can show any pane. Pane::Count restores the layout and its dividers. */
    void setFocus (Pane p) noexcept { focused = p < Pane::Count ? p : Pane::Count; }
    bool isShown (Pane p) const noexcept { return focused < Pane::Count ? focused == p : isVisible (p); }
    PanePreset preset() const noexcept;
    /** Recall this preset's last dividers, or only its factory positions on reset. Custom is a no-op. */
    void applyPreset (PanePreset, bool reset = false) noexcept;
    /** In Focus, switch to this pane. Otherwise show or hide it, keeping at least one pane visible. */
    bool toggle (Pane);
    bool setVisible (Pane, bool);
    void setArrangement (PaneArrangement) noexcept;
    void showOnly (Pane);
    /** The main / tool divider and the Pedalboard / Keys one (weights follow the second). */
    void setSplits (double main, double stack) noexcept;
    void setMainSplit (double main) noexcept;
    void setBelowSplit (double main) noexcept;
    /** Drag the divider between neighbours `a` and `b`: `a` gets `fraction` of their joint weight. */
    void setPairSplit (Pane a, Pane b, double fraction) noexcept;
    /** Double-click a divider between `a` and `b`: equal shares. */
    void resetPair (Pane a, Pane b) noexcept { setPairSplit (a, b, 0.5); }
    /** Balance the visible panes without replacing any saved preset's dividers. */
    double balancedMainSplit() const noexcept;
    void centreAll() noexcept;

    /** Named layouts stay put on a board mode change. In custom layouts with just
        Looper as a board view it can give way to Pedalboard. */
    void boardModeChanged (BoardMode now);

    juce::var toVar() const;
    /** `legacyMode`: the saved board mode, used when the settings predate panes (its view). */
    static PaneLayout fromVar (const juce::var&, BoardMode legacyMode = BoardMode::Loop);

    bool operator== (const PaneLayout&) const = default;

private:
    // Custom arrangements share the same panes but their divider changes stay local.
    double arrangeSplit = kArrangeSplit;
    double studioSplit = kStudioSplit, studioStack = 0.5;
    double defaultSplit = kDefaultSplit, defaultLoops = kDefaultLoops, defaultStack = kDefaultStack, defaultBelow = kDefaultBelow;
    void rememberPresetSplits() noexcept;
};

/** The footer board strip (the switches and what they do now, read from the floor).
      Auto:    hide the board in Arrange, when editing a Track, when combining Loops and Multitrack with tools,
               or when the Pedalboard pane already shows the switches.
      Full:    the full board. Focus temporarily hides the strip for every setting.
      Hidden:  never (the B key / Board in the LoopMind menu shows the full board).
    Saved in AppSettings ("footerBoard"; Hidden is "compact", its id before 2.6); settings
    without it are Auto. */
enum class FooterBoard : uint8_t { Auto, Full, Hidden, Count };

const char* footerBoardName (FooterBoard) noexcept;
const char* footerBoardId (FooterBoard) noexcept;      // "auto", "full", "compact"
FooterBoard footerBoardFromId (const juce::String&) noexcept;   // unknown: Auto
/** Is the footer strip hidden for these panes? */
bool footerBoardHidden (FooterBoard, const PaneLayout&) noexcept;

/** One divider along `total` pixels: the first part's size for `fraction`, keeping each part at
    least its minimum when the total allows (else sharing what there is in proportion). */
int paneSplitPixels (int total, double fraction, int minFirst, int minSecond) noexcept;

/** n panes in a run along `total` pixels (dividers already taken off): sizes in proportion to
    `weights`, each at least its minimum when the total allows (else shared in proportion to the
    minimums). Two panes give what paneSplitPixels does. The sizes add up to `total`. */
std::vector<int> paneRunPixels (int total, const std::vector<double>& weights, const std::vector<int>& minimums);
} // namespace lm
