#pragma once
#include "../model/ProjectDraft.h"

#include "GridComponent.h"
#include "LoopMindLookAndFeel.h"
#include "TransportBar.h"
#include "PerformancePanels.h"
#include "PedalboardView.h"
#include "PaneArea.h"
#include "TunerOverlay.h"
#include "FbvBoard.h"
#include "KeysBoard.h"
#include "SongView.h"
#include "StemEditor.h"
#include "PluginWindows.h"
#include "../engine/Engine.h"
#include "../midi/BoardKeys.h"
#include "../midi/MidiInputRouter.h"
#include "../model/AppModeFocus.h"
#include "../model/AppSettings.h"
#include "../model/FaderRest.h"
#include "../model/FxPresets.h"
#include "../model/ProjectState.h"
#include "../model/SongModel.h"
#include "../audio/AudioReconnect.h"
#include "../audio/AudioSetup.h"
#include "../audio/ClipRateChange.h"
#include "../audio/DeviceStatus.h"
#include "../update/AppUpdates.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <map>
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class MainComponent : public juce::Component,
                      private juce::Timer,
                      private juce::AudioIODeviceCallback,
                      private juce::ChangeListener
{
public:
    /** Open the project file `f` (project.loopmind); the --open launch option. */
    void requestQuit();
    void openProjectFile (const juce::File& f);

    explicit MainComponent (bool snapshot = false);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;
    bool keyStateChanged (bool isKeyDown) override;
    void focusLost (FocusChangeType) override;

    void saveSettings();

    /** The smallest window whose panes all keep their minimum size. Loops and Multitrack scroll their own
        content, so alone they need no more than kSmallestWindow. The window follows it (Main.cpp). */
    static constexpr int kSmallestWidth = 1000, kSmallestHeight = 640;
    juce::Point<int> minimumWindowSize() const;
    std::function<void()> onMinimumSizeChanged;

    /** Developer aid: render a dialog panel ("midi" or "settings") or a view off-screen. */
    juce::Image snapshotPanel (const juce::String& which);
    float snapshotScale = 1.0f;   // --scale: image pixels per logical pixel
    /** What the last snapshotPanel found wrong with its own layout (empty: nothing); --snapshot
        then exits with 1, so a ctest run catches it. */
    const juce::String& snapshotProblem() const noexcept { return snapshotIssue; }

private:
    juce::String snapshotIssue;
    /** snapshotPanel ("add-track-routes"): presses every + Track route and records in
        snapshotIssue what went wrong (selection, MON, a changed input chain sound). */
    void checkAddTrackRoutes();
    // audio device callback (audio thread -> engine)
    void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs,
                                           float* const* outputs, int numOutputs, int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice*) override;
    void audioDeviceStopped() override;

    void timerCallback() override;
    /** The computer keyboard as the FBV board (src/midi/BoardKeys.h). */
    bool boardKeyPressed (const juce::KeyPress&);
    void releaseBoardKeys (bool all);
    void sendBoardSlot (BoardSlot, int value);
    /** A board switch pressed (down) or let go by a click or key: one press, whatever it was learned as. */
    void sendBoardSwitch (BoardSlot, bool down);
    BoardKeys::Switches boardSwitches;
    struct HeldBoardKey { int keyCode; BoardSlot slot; int track = -1; };
    std::vector<HeldBoardKey> heldBoardKeys;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void initialiseAudio();
    void chooseDefaultDevice();
    void updateChannelNames();
    /** The input a new track starts on (remembered choice, else the board's, else In 1). */
    TrackInput newTrackInput() const;
    bool inputUsable (TrackInput) const;
    void applyDeviceInputs();
    bool deviceInputsPending = false;   // a device change waits for pendingMixerTrack
    void trackInputChosen (int channel, bool stereo);
    void showSettings();
    void showMidiPanel();
    void showMixer();
    void openMixer (MixerStripKind, int index, bool stackOnly);
    juce::Rectangle<int> fullMixerBounds, stackBounds;
    void showInputFx();   // the mixer on the looper's input chain
    void selectMixerTrack (int track);
    void duplicateTrack (int track);
    void handleUiRequests();
    void createPadsTrack (bool canCreate);
    void showMetronome();
    void showAbout();
    void toggleBoard();
    /** Board mode controls the footswitches independently of the named layouts. */
    void setBoardMode (BoardMode);
    void showModeView();
    /** LOOP | SONG (F12, and followWork): what Play, Record, space and the board's A-D act on.
        Switching to SONG shows the SONG pane when it is hidden. */
    void setAppMode (bool songMode, bool announce = true);
    /** The mode follows the work: a click in a pane, a drop on the Song, a SONG track selected
        (AppModeFocus.h). Never while anything records; silent; the edge and the Record label show it. */
    void followWork (WorkFocus);
    /** Record and R punch the armed set or the selected track. An unarmed A-D
        switch punches its own track. A second press ends the whole take. */
    void songRecordToggle (int track = -1);
    juce::String checkSongClick();   // snapshots: presses the switch in the Multitrack's click row; what went wrong
    juce::String checkKeysMinimum();   // snapshots: Keys in the smallest window of every arrangement; what does not fit
    juce::String checkSongReturn();   // snapshots: presses Stop and go to the beginning; what went wrong
    void handleSongPad (const Engine::SongPadEvent&);
    /** The panes (LOOPER / SONG / KEYS / PEDALBOARD / EDIT, any combination): the pane buttons, F6 / F10 / F8 / F7 / F11. */
    void selectLayout (PanePreset, bool reset = false);
    void focusPane (Pane);
    void revealTarget();
    void togglePane (Pane);
    void setPanes (const PaneLayout&);
    void showLayoutMenu (juce::Component& target);
    void cycleArrangement();
    void layoutLooperPane();
    /** The footer board: shown or hidden (FooterBoard, the LoopMind menu's Board submenu). */
    int rackHeight() const;
    static constexpr int kSmallestFooter = 210;
    static int footerPercent (const PaneLayout& layout) { return layout.visibleCount() > 1 ? 26 : 36; }
    int footerHeight() const;
    void layoutToast();
    void installInstrumentHooks();
    void attachKeyboards();   // a profile (layout + learned map) for every connected keyboard
    void applyDeviceMetronomeRoutes();
    void storeMetronomeRoute (int index, MetronomeRoute);
    bool selectDeviceMetronomeRoutes();   // settings follow the open device; false: none open
    void layoutGrid();
    void prepareSnapshotDemo();
    int fillSnapshotSong();   // --panel song-demo / panes-song: a few items on the timeline
    bool canChangeProject();
    juce::File projectsRoot() const;
    void chooseProjectsRoot();
    void serviceAutosave();
    void clearDraft();
    void confirmLeave (std::function<void()> proceed);
    void loadProjectFile (const juce::File&);
    ProjectHistory history;
    std::weak_ptr<ProjectState> savedHistory;
    std::unique_ptr<class ProjectExport> exporter;
    uint64_t historyFingerprint = 0, historyVersion = 0;
    bool restoringHistory = false;
    bool checkpoint (bool report);
    void serviceHistory();
    void undoProject (bool redo);
    void deleteLoopTrack (int track, bool confirmed = false);
    void moveLoopTrack (int from, int to);
    void startExport (bool stems);
    /** The Multitrack's Stems mode: write the project's Stems folder from the state just saved. */
    /** False when they cannot be written (said in the status line). */
    bool startStems (std::shared_ptr<ProjectState> saved, const juce::File& folder);
    void serviceExport();
    juce::String checkSongStems();   // snapshots: saves with Stems on; what went wrong
    bool exportIsStems = false;
    std::vector<std::pair<juce::File, std::shared_ptr<ProjectState>>> stemsDue;   // saved while an export ran: each project's newest
    std::weak_ptr<ProjectState> stemsWritten;   // what the Stems folder of this project holds
    juce::File stemsFolder;
    bool stemsRefused = false;                  // by the last Save: a quit or an update stays open to say why
    bool quitAfterStems = false;                // the player has answered for this version of the project
    uint64_t quitVersion = 0, quitFingerprint = 0;
    std::function<void (bool written)> afterStems;   // an update waiting to restart the app
    FaderRest faderRest;                        // the faders and pans nothing reports
    ProjectDraft draft;
    std::unique_ptr<ProjectWriter> writer;
    std::function<void (ProjectWriter&)> afterWrite;
    std::function<void()> queuedAction;
    void beginWrite (std::unique_ptr<ProjectWriter>, std::function<void (ProjectWriter&)>);
    double nextAutosave = 0;
    bool confirming = false, naming = false;
    /** Notes being edited whose sound is not in their loop or Multitrack item yet are part of the project:
        `next (true)` once they are in it, or when the player goes on without them (asked when they
        cannot get there); `next (false)` when not. */
    void whenEditsAreIn (std::function<void (bool)> next);
    void serviceEditsWait();
    void endEditsWait (bool go);
    std::array<MidiEditSession*, 2> midiEdits() const { return { grid.midiEdit(), songView.midiEdit() }; }
    bool midiEditPending() const;
    std::function<void (bool)> editsWait;
    bool editsAsked = false;
    double editsWaitSince = 0.0, editsBlockAt = 0.0;
    uint32_t editsBlock = 0;
    uint64_t lastDraftFingerprint = 0, editVersion = 0, draftVersion = 0;
    void edited() { mixerEdited = true; ++editVersion; }
    void newProject();
    void openProject();
    void saveProject (bool saveAs, std::function<void (bool saved)> done = {});
    update::SessionState updateSession() const;
    uint64_t clipFingerprint() const;
    void markSessionSaved() { savedClipFingerprint = clipFingerprint(); }
    void showError (const juce::String& message);
    void postAction (Action a) { engine.postAction (a); }
    juce::String latencyShort() const;

    const bool snapshotMode;
    AppSettings settings;
    bool hadSettings = false;
    // user plugins: the formats outlive the engine (it may still hold plugin instances)
    std::unique_ptr<PluginLibrary> pluginLibrary;
    Engine engine;
    ProjectInfo project;
    SongModel song { engine, project };   // the multitrack song (SONG / EDIT views)
    juce::AudioDeviceManager deviceManager;
    MidiInputRouter midiRouter { engine };
    LoopMindLookAndFeel lookAndFeel;
    TransportBar transportBar { engine };
    GridComponent grid { engine, project };
    juce::Viewport gridViewport;
    BoardController boardController { engine, project };
    BoardStrip boardStrip { engine, boardController };
    PedalboardView pedalboard { engine, boardController };
    PedalboardView performPedals { engine, boardController };
    PedalboardView::PerformRack performRack { performPedals, true };
    BoardMode shownMode = BoardMode::Loop;   // the board mode the panes last followed
    FbvBoardOverlay board { engine, boardController };
    TunerOverlay tuner { engine };
    KeysOverlay keys { engine, project };
    SongView songView { engine, project, song };
    /** The image that follows the mouse while a loop is dragged from the LOOPER to the SONG. */
    struct DragGhost : juce::Component
    {
        DragGhost() { setInterceptsMouseClicks (false, false); }
        void paint (juce::Graphics& g) override { g.drawImage (image, getLocalBounds().toFloat()); }
        juce::Image image;
    };
    DragGhost dragGhost;
    void loopDragBegin (const juce::Image&);
    bool loopDragMove (const juce::var& what, juce::Point<int> screenPos);
    void loopDragEnd (const juce::var& what, juce::Point<int> screenPos, bool drop);
    StemEditor stemEditor { engine, project, song };
    PaneSlot looperPane;   // the grid's viewport
    PaneArea panes;        // Looper, Song | Pedalboard, Keys, Edit with draggable dividers
    uint32_t keyboardConfigSeen = 0;
    std::array<uint32_t, KeyboardHub::kMaxKeyDevices> keyboardMapSeen {};   // KeyboardHub::getMapStatusVersion
    std::map<uint32_t, juce::String> keyboardKeys;   // device id -> device group key (settings)
    int keyboardScanTicks = 0;
    juce::TooltipWindow tooltips { this, 600 };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Component::SafePointer<juce::DialogWindow> settingsWindow, midiWindow, metronomeWindow, mixerWindow;
    /** X typed in the mixer window closes it again (X in the main window toggles it). */
    struct MixerKeys : juce::KeyListener
    {
        std::function<bool (const juce::KeyPress&)> onKey;
        bool keyPressed (const juce::KeyPress& k, juce::Component*) override { return onKey != nullptr && onKey (k); }
    } mixerKeys;
    /** True when `key` is a bare X and no text field has focus. */
    static bool isMixerToggleKey (const juce::KeyPress& key);
    bool mixerEdited = false;
    uint32_t boardRequests = 0;
    uint32_t unmappedFbvSeen = 0;      // MidiInputRouter count behind the "load LoopMind.fbv" hint
    uint32_t fxRequests = 0;
    juce::StringArray deviceInputNames;   // current device, for the new-track input fallback
    juce::BigInteger deviceActiveInputs;
    // fresh tracks of the app-open (or new) project follow the remembered input when the device
    // opens or changes, until an input is picked or a project is opened
    bool freshTracksFollowInput = true;
    std::unique_ptr<audio::DeviceStateSaver> deviceSaver;   // debounced save of every device change
    std::unique_ptr<audio::AudioReconnect> reconnect;       // reopens the chosen interface after a drop
    bool settingsSaveFailed = false;
    int pendingMixerTrack = -1;   // a duplicated track to select once the engine added it
    TrackSlots gridTracks { 0, 0 };
    int gridScenes = 0;
    juce::String statusMessage;
    juce::Label toast;   // status messages, briefly, under the top bar
    double statusUntil = 0;
    // what a device change says: the interface, the converted clips, a missing Input FX input
    audio::DeviceStatus deviceStatus { {
        [this] { return snapshotMode ? juce::String()
                                     : ProjectIO::boardInputNote (engine, [this] (TrackInput input) { return inputUsable (input); }); },
        [this] (const juce::String& m) { showError (m); },
        [] { return juce::Time::getMillisecondCounterHiRes(); } } };

    // device sample-rate change with clips present: convert them once the stop has applied
    void convertClipsAfterRateChange();

    // updates (src/update): badge + dialogs; never while playing or recording
    std::unique_ptr<update::AppUpdates> updates;
    uint64_t savedClipFingerprint = 0;

    std::unique_ptr<PluginHost> plugins;   // src/plugins + src/ui/PluginWindows
};
} // namespace lm
