#pragma once

namespace lm
{
/** Where the user is working, as far as the app mode (Loop / Song) is concerned. The mode follows
    the work: a click inside the Looper pane means Loop, one inside the Song pane means Song, and
    the actions below say the same without a click. */
enum class WorkFocus
{
    LooperPane,       // mouse-down anywhere in the Looper pane (cells, scene launch, track headers)
    SongPane,         // mouse-down anywhere in the Song pane
    DropOnSong,       // a loop, scene or scene stack dragged from the Looper dropped on the Song
    FilesOnSong,      // audio files dropped on the Song
    SongTrackSelect   // a SONG track selected, or its record dot pressed
};

/** What the decision needs: the current mode and anything that is recording. */
struct AppModeState
{
    bool songMode = false;
    bool songTakeRunning = false, songTakeRequested = false;
    bool loopRecording = false, loopArmed = false;   // any Looper slot recording / overdubbing / armed (or a count-in)

    bool busy() const noexcept { return songTakeRunning || songTakeRequested || loopRecording || loopArmed; }
};

/** Which mode (true: Song) the app is in after the user works at `focus`. A switch is never made
    while a take or a loop is recording or armed (it would interrupt it); a same-mode focus keeps
    the mode. Automatic switches only: F12 and the explicit mode change are not decided here. */
constexpr bool songModeAfter (const AppModeState& state, WorkFocus focus) noexcept
{
    const bool wantsSong = focus != WorkFocus::LooperPane;
    if (wantsSong == state.songMode || state.busy())
        return state.songMode;
    return wantsSong;
}
} // namespace lm
