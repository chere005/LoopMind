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
    std::function<void (MixerStripKind, int)> onStackChanged;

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
    void layoutFx();
    void syncFxBypass();
    void notifyFxChange();
    void commitFx();
    void setRouteMessage (const juce::String&);

    int outputCount() const;
    bool inputAvailable (int channel, bool stereo) const;
    juce::String inputName (int channel, bool stereo) const;
    juce::String outputName (int index) const;
    juce::String outputDescription (int index) const;
    juce::String stripName (MixerStripKind, int index) const;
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
    juce::Label fxTitle { {}, "Effects" }, fxTarget, fxEmpty;
    juce::ComboBox addFx;
    std::vector<std::unique_ptr<Strip>> tracks, buses, outputs;
    std::unique_ptr<Strip> master;
    std::vector<std::unique_ptr<FxRow>> fxRows;

    juce::StringArray inputNames, outputNames, knownBusNames;
    juce::String inputDeviceName;
    juce::BigInteger activeInputs, activeOutputs;
    MixerStripKind selectedKind = MixerStripKind::Track;
    int selectedIndex = 0;
    int visibleTracks = 0;
    juce::Rectangle<int> fxBounds;
    bool useSuppliedChannelNames = false;
};
} // namespace lm
