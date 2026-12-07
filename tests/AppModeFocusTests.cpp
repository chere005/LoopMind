// The app mode follows where the user works (src/model/AppModeFocus.h).

#include "model/AppModeFocus.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lm;

class AppModeFocusTest : public juce::UnitTest
{
public:
    AppModeFocusTest() : juce::UnitTest ("AppModeFocus", "Model") {}

    void runTest() override
    {
        const WorkFocus toSong[] { WorkFocus::SongPane, WorkFocus::DropOnSong, WorkFocus::FilesOnSong, WorkFocus::SongTrackSelect };

        beginTest ("working in the Looper means Loop, in the Song means Song");
        {
            AppModeState loop, song;
            song.songMode = true;
            expect (! songModeAfter (song, WorkFocus::LooperPane));
            expect (! songModeAfter (loop, WorkFocus::LooperPane));
            for (auto focus : toSong)
            {
                expect (songModeAfter (loop, focus));
                expect (songModeAfter (song, focus));
            }
        }

        beginTest ("a song take running or requested keeps the mode");
        for (bool requested : { false, true })
        {
            AppModeState song;
            song.songMode = true;
            (requested ? song.songTakeRequested : song.songTakeRunning) = true;
            expect (songModeAfter (song, WorkFocus::LooperPane), "Song stays");
            AppModeState loop;   // a stale flag with the Loop mode still never switches
            (requested ? loop.songTakeRequested : loop.songTakeRunning) = true;
            for (auto focus : toSong)
                expect (! songModeAfter (loop, focus));
        }

        beginTest ("a loop recording or armed keeps the mode");
        for (bool armed : { false, true })
        {
            AppModeState loop;
            (armed ? loop.loopArmed : loop.loopRecording) = true;
            for (auto focus : toSong)
                expect (! songModeAfter (loop, focus), "Loop stays");
            expect (! songModeAfter (loop, WorkFocus::LooperPane));
            AppModeState song;
            song.songMode = true;
            (armed ? song.loopArmed : song.loopRecording) = true;
            expect (songModeAfter (song, WorkFocus::LooperPane), "Song stays");
        }

        beginTest ("the same mode is a no-op");
        {
            AppModeState state;
            expect (! songModeAfter (state, WorkFocus::LooperPane));
            state.songMode = true;
            expect (songModeAfter (state, WorkFocus::SongPane));
        }
    }
};

AppModeFocusTest appModeFocusTest;
} // namespace
