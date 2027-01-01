#pragma once

#include "MixerControls.h"
#include "../model/FxPresetData.h"
#include "../model/Project.h"
#include <juce_audio_utils/juce_audio_utils.h>

namespace lm
{
class InstrumentSlotView;

/** The user plugin slots of the selected strip, shown in the mixer's effects panel
    (src/ui/PluginWindows). The app installs MixerPluginUi::create; without it the mixer
    shows no plugin section. */
struct PluginStripView : juce::Component
{
    virtual void showStrip (MixerStripKind, int index) = 0;
    virtual int preferredHeight() const = 0;
    std::function<void()> onHeightChanged;
};

namespace MixerPluginUi
{
    extern std::function<std::unique_ptr<PluginStripView>()> create;
}

class MixerPanel final : public juce::Component,
                         private juce::ChangeListener,
                         private juce::Timer
{
public:
    MixerPanel (Engine&, ProjectInfo&, juce::AudioDeviceManager&);
    ~MixerPanel() override;

    void selectStrip (MixerStripKind, int index);
    void setStackOnly (bool);
    bool isStackOnly() const noexcept { return stackOnly; }
    void setPreviewChannels (const juce::String& inputDeviceName, const juce::StringArray& inputs,
                             const juce::StringArray& outputs, const juce::BigInteger& enabledInputs);

    /** Re-read the edited stack after something else changed the project (preset recall). */
    void refreshFromProject();
    /** Show Stream out next to the output bank. */
    void showStream();

    std::function<void()> onEdited;
    std::function<void()> onAudioSettings;
    std::function<void (MixerStripKind, int)> onStackChanged;
    /** The Input strip's Presets menu: recall the preset as the board does (switch table too). */
    std::function<void (const FxPreset&)> onRecallInputPreset;
    std::function<void (int)> onDuplicateTrack;
    /** The click strip's output: the first of the metronome's routes (stored per device). */
    std::function<void (int route, MetronomeRoute)> onClickRoute;
    std::function<void (int channel, bool stereo)> onTrackInputChosen;   // the user picked an input
    std::function<void (int songTrack)> onSongInputChosen;   // the same on a SONG track's strip
    /** A SONG track strip's name was edited (the song model owns the name). */
    std::function<void (int songTrack, const juce::String&)> onRenameSongTrack;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class Strip;
    class StreamStrip;
    class ClickStrip;
    class FxRow;
    enum class Page { Effects, Plugins, Instrument };
    void showPage (Page);
    void selectEffect (int slot);
    void toggleEffect (int slot);
    void syncChain (const FxStackConfig&);
    void revealEditor();
    MixerStripKind fxKind() const;
    int fxIndex() const;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void refreshDeviceNames();
    void syncStrips();
    void refreshSelectors();
    void layoutStrips();
    void refreshFx();
    void layoutFx();
    void syncLiveFx (bool refreshControls = false);
    void notifyFxChange();
    void commitFx();
    void showPresetMenu();
    void saveUserPreset();
    void setRouteMessage (const juce::String&);

    int outputCount() const;
    juce::String outputName (int index) const;
    juce::String outputDescription (int index) const;
    juce::String stripName (MixerStripKind, int index) const;
    /** The selected strip is a LOOPER track that plays an instrument (it has FX of its own). */
    bool instrumentTrackSelected() const;
    /** The selected strip is a LOOPER track with VOX on: its effects are its vocal chain. */
    bool vocalTrackSelected() const { return ! stackOnly && selectedKind == MixerStripKind::Track && engine.recordsVocals (selectedIndex); }
    void showVocalMenu();
    FxStackConfig* selectedStack();
    Strip* findStrip (MixerStripKind, int index) const;

    Engine& engine;
    ProjectInfo& project;
    juce::AudioDeviceManager& deviceManager;
    mixer::FaderLook faderLook;
    juce::Label title { {}, "Mixer" }, routeMessage, inputDevice, inputCount;
    juce::TextButton goToTracks { "Tracks" }, goToBuses { "Group buses" }, goToOutputs { "Outputs" }, goToStream { "Stream" };
    juce::TextButton inputFx { "Input FX" };   // the looper's one input chain (docs/INPUT-FX.md)
    juce::Label boardInputLabel { {}, "Input" }, boardTrimLabel { {}, "Trim" };
    juce::ComboBox boardInputPick;   // the input the chain is on
    juce::Slider boardTrim;
    juce::TextButton audioInputs { "Audio Inputs" };
    juce::Component stripBank, fxList;
    juce::Viewport stripViewport, fxViewport;
    juce::Label fxTarget, fxEmpty, chainHeading, scope;
    juce::TextButton effectsTab { "Effects" }, pluginsTab { "Plugins" }, instrumentTab { "Instrument" };
    juce::TextButton addFx { "+ Effect" }, duplicateTrack { "Duplicate track" };
    MenuButton presets { "Presets" };
    mixer::Chain chain;
    mixer::Library fxLibrary;
    Page page = Page::Effects;
    bool stackOnly = false;
    bool editingPlayback() const { return stackOnly && selectedKind == MixerStripKind::Track; }
    void readPlaybackFx();
    int lastSelectedLoopTrack = -1;
    FxStackConfig playbackDraft;
    juce::TextButton resetPlayback { "Reset FX" };
    int selectedEffect = -1;
    bool browsing = false, sharedInput = false, streamSelected = false;
    int messageTicks = 0;
    juce::ToggleButton liveFx { "Live FX" };
    std::vector<std::unique_ptr<Strip>> tracks, songTracks, buses, outputs;
    std::unique_ptr<Strip> master;
    std::unique_ptr<StreamStrip> streamStrip;
    std::unique_ptr<ClickStrip> clickStrip;   // while the click track exists
    std::unique_ptr<FxRow> editor;
    std::unique_ptr<PluginStripView> pluginView;
    std::unique_ptr<InstrumentSlotView> instrumentSlot;   // a track's instrument (None = its audio input)

    juce::StringArray inputNames, outputNames, knownBusNames;
    juce::String inputDeviceName;
    juce::BigInteger activeInputs, activeOutputs;
    MixerStripKind selectedKind = MixerStripKind::Track;
    int selectedIndex = 0;
    bool shownVocals = false;   // the same for its vocal chain
    bool shownInstrumentTrack = false;   // what refreshFx() last laid out for the selected track
    int visibleTracks = 0, visibleSongTracks = 0;   // visibleTracks: the last used slot + 1
    TrackSlots visibleSlots;
    bool showSong = false, shownSongMode = false;   // SONG track strips on show instead of the LOOPER ones
    juce::Rectangle<int> fxBounds;
    bool useSuppliedChannelNames = false;
};
} // namespace lm
