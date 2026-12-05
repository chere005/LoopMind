#pragma once

#include "../model/Project.h"
#include <juce_audio_utils/juce_audio_utils.h>

namespace lm
{
class MixerPanel final : public juce::Component,
                         private juce::ChangeListener,
                         private juce::Timer
{
public:
    MixerPanel (Engine&, ProjectInfo&, juce::AudioDeviceManager&);
    ~MixerPanel() override;

    void selectStrip (MixerStripKind, int index);
    void setPreviewChannels (const juce::String& inputDeviceName, const juce::StringArray& inputs,
                             const juce::StringArray& outputs, const juce::BigInteger& enabledInputs);

    std::function<void()> onEdited;
    std::function<void()> onAudioSettings;
    std::function<void (MixerStripKind, int, int)> onStackChanged;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    class Strip;
    class FxRow;
    void changeListenerCallback (juce::ChangeBroadcaster*) override;
    void timerCallback() override;
    void refreshDeviceNames();
    void syncStrips();
    void refreshSelectors();
    void layoutStrips();
    void refreshFx();
    void refreshScenePicker();
    void editSceneStack();
    void relinkSceneStack();
    void layoutFx();
    void syncLiveFx (bool refreshWah = false);
    void notifyFxChange();
    void commitFx();
    void setRouteMessage (const juce::String&);

    int outputCount() const;
    juce::String outputName (int index) const;
    juce::String outputDescription (int index) const;
    juce::String stripName (MixerStripKind, int index) const;
    int editedScene() const noexcept;
    FxStackConfig* selectedStack();
    Strip* findStrip (MixerStripKind, int index) const;

    Engine& engine;
    ProjectInfo& project;
    juce::AudioDeviceManager& deviceManager;
    juce::Label title { {}, "Mixer" }, routeMessage, inputDevice, inputCount;
    juce::TextButton goToTracks { "Tracks" }, goToBuses { "Group buses" }, goToOutputs { "Outputs" };
    juce::TextButton audioInputs { "Audio Inputs" };
    juce::Component stripBank, fxList;
    juce::Viewport stripViewport, fxViewport;
    juce::Label fxTitle { {}, "Effects" }, fxTarget, fxEmpty, sceneLabel { {}, "Scene" },
                captureNote { {}, "The next new take stores effect moves and wah separately from its audio." };
    juce::ComboBox addFx, scenePicker;
    juce::TextButton sharedFx { "Shared Track FX" }, sceneFx { "This Scene" }, relinkFx { "Relink Scene to Shared" };
    juce::ToggleButton liveFx { "Live FX" }, captureFx { "Capture FX changes" };
    juce::ToggleButton replayMoves { "Replay captured moves" };
    std::vector<std::unique_ptr<Strip>> tracks, buses, outputs;
    std::unique_ptr<Strip> master;
    std::vector<std::unique_ptr<FxRow>> fxRows;

    juce::StringArray inputNames, outputNames, knownBusNames;
    juce::String inputDeviceName;
    juce::BigInteger activeInputs, activeOutputs;
    MixerStripKind selectedKind = MixerStripKind::Track;
    int selectedIndex = 0;
    int selectedFxScene = 0;
    int knownSceneCount = 0;
    std::array<juce::String, kMaxScenes> knownSceneNames;
    bool editingSceneFx = false;
    int visibleTracks = 0;
    juce::Rectangle<int> fxBounds;
    bool useSuppliedChannelNames = false;
};
} // namespace lm
