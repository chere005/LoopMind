#pragma once

#include "GridComponent.h"
#include "LoopMindLookAndFeel.h"
#include "TransportBar.h"
#include "PerformancePanels.h"
#include "TunerOverlay.h"
#include "FbvBoard.h"
#include "../engine/Engine.h"
#include "../midi/MidiInputRouter.h"
#include "../model/AppSettings.h"
#include "../model/Project.h"

#include <juce_audio_devices/juce_audio_devices.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
class MainComponent : public juce::Component,
                      private juce::Timer,
                      private juce::AudioIODeviceCallback,
                      private juce::ChangeListener
{
public:
    explicit MainComponent (bool snapshot = false);
    ~MainComponent() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    bool keyPressed (const juce::KeyPress&) override;

    void saveSettings();

    /** Developer aid: render a dialog panel ("midi" or "settings") off-screen. */
    juce::Image snapshotPanel (const juce::String& which);

private:
    // audio device callback (audio thread -> engine)
    void audioDeviceIOCallbackWithContext (const float* const* inputs, int numInputs,
                                           float* const* outputs, int numOutputs, int numSamples,
                                           const juce::AudioIODeviceCallbackContext&) override;
    void audioDeviceAboutToStart (juce::AudioIODevice*) override;
    void audioDeviceStopped() override;

    void timerCallback() override;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;

    void initialiseAudio();
    void chooseDefaultDevice();
    void updateChannelNames();
    void showSettings();
    void showMidiPanel();
    void showMixer (int track = -1);
    void selectMixerTrack (int track);
    void showMetronome();
    void showAbout();
    void toggleBoard();
    void applyDeviceMetronomeRoutes();
    void layoutGrid();
    void prepareSnapshotDemo();
    void newProject();
    void openProject();
    void saveProject (bool saveAs);
    void showError (const juce::String& message);
    void postAction (Action a) { engine.postAction (a); }
    juce::String latencyShort() const;

    const bool snapshotMode;
    AppSettings settings;
    bool hadSettings = false;
    Engine engine;
    ProjectInfo project;
    juce::AudioDeviceManager deviceManager;
    MidiInputRouter midiRouter { deviceManager, engine };
    LoopMindLookAndFeel lookAndFeel;
    TransportBar transportBar { engine };
    GridComponent grid { engine, project };
    juce::Viewport gridViewport;
    TrackInspector inspector { engine, project };
    FootswitchStrip footswitches { engine };
    FbvBoardOverlay board { engine };
    TunerOverlay tuner { engine };
    juce::TooltipWindow tooltips { this, 600 };
    std::unique_ptr<juce::FileChooser> chooser;
    juce::Component::SafePointer<juce::DialogWindow> settingsWindow, midiWindow, metronomeWindow, mixerWindow;
    bool mixerEdited = false;
    uint32_t boardRequests = 0;
    uint32_t fxRequests = 0;
    int gridTracks = 0;
    int gridScenes = 0;
    juce::String statusMessage;
    double statusUntil = 0;

    // device sample-rate change with clips present: convert them once the stop has applied
    double pendingRateFrom = 0.0;
    uint32_t rateChangeBlock = 0;
    void convertClipsAfterRateChange();
};
} // namespace lm
