#pragma once

#include "PedalboardCore.h"
#include "PedalboardLive.h"
#include "PedalboardState.h"
#include "model/PresetPage.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace lm
{
class PedalboardProcessor final : public juce::AudioProcessor, private juce::Timer
{
public:
    PedalboardProcessor();
    ~PedalboardProcessor() override;

    const juce::String getName() const override { return "LoopMind Pedalboard"; }
    void prepareToPlay (double sampleRate, int maxBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout&) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    bool acceptsMidi() const override { return true; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 3.0; }   // the delay and reverb tails

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    // ---- what the editor uses (message thread)
    PedalboardCore& pedalboard() noexcept { return core; }
    const PedalboardLive::Handle& handle() const noexcept { return *liveHandle; }
    bool isLive() const noexcept { return PedalboardLive::shared().isLive (*liveHandle); }
    void makeLive() noexcept { PedalboardLive::shared().makeLive (*liveHandle); }
    /** Which instance this is among those linked, 1-based (the order they were added in), and how many. */
    int instanceNumber() const;
    int instanceCount() const;

    /** The live sound and settings (switch and wah moves included), for saving. */
    PedalboardState snapshot() const;
    /** Replaces the sound and settings (host state, a preset). Rebuilds the chain. */
    void applyState (const PedalboardState&);
    void assign (BoardSlot, int stompCode);
    juce::String presetName() const { return state.name; }

    const std::vector<FxPreset>& presets() const noexcept { return presetList; }
    void reloadPresets();
    int presetIndex() const noexcept { return currentPreset; }
    /** The page (four presets) the preset switches recall: the one the current preset is on, else the first. */
    int presetPage() const noexcept { return std::max (0, PresetPage::pageOf (currentPreset)); }
    void recallPreset (int index);
    bool importPreset (const juce::File&, juce::String& error);
    bool exportPreset (const juce::String& name, juce::String& error, juce::File* written = nullptr);
    void setPresetFolder (const juce::File& folder);
    juce::File presetFolder() const { return userFolder; }

    /** A .nam capture the user chose (never bundled); empty clears it. */
    void useNamFile (const juce::File&);
    juce::File namFile() const { return juce::File (state.namFile); }
    bool setListenDirect (bool);
    bool listensDirect() const noexcept { return state.listenDirect; }
    /** The FBV mapping as LoopMind saved it (settings.json "midiMappings"). */
    bool importAppMapping (juce::String& error, const juce::File& settings = {});
    bool hasLearnedMapping() const { return ! state.midiMapping.isVoid(); }
    void resetMapping();
    /** Bumps whenever the sound, switches, preset or settings changed (the editor refreshes). */
    uint32_t revision() const noexcept { return rev.load(); }
    juce::AudioParameterFloat* inputGain() const noexcept { return inGain; }
    juce::AudioParameterFloat* outputGain() const noexcept { return outGain; }

private:
    void timerCallback() override;
    void recallAt (int index);
    void updateLatency();

    PedalboardCore core;
    PedalboardLive::HandlePtr liveHandle;
    PedalboardState state;          // message thread: everything but the live switch and knob moves
    juce::File userFolder;
    std::vector<FxPreset> presetList;
    int currentPreset = -1;
    juce::AudioParameterFloat* inGain = nullptr;
    juce::AudioParameterFloat* outGain = nullptr;
    float lastIn = 1.0f, lastOut = 1.0f;
    double sampleRate = 48000.0;
    int blockSize = 512;
    int reportedLatency = 0;

    /* Who runs the board's control step: 0 nobody, 1 the audio thread (a block), 2 the message thread
       (idleTick, while the host sends no blocks: a stopped transport, or Audacity, which runs effects only
       on playback). Taken with a compare-exchange: the audio thread never waits. */
    enum : int { kCoreFree = 0, kCoreAudio = 1, kCoreIdle = 2 };
    std::atomic<int> coreOwner { kCoreFree };
    std::atomic<double> lastBlockMs { 0.0 };   // when the host last sent a block
    double lastIdleMs = 0.0;                   // message thread: the previous idle tick (0 = none yet)
    void idleTick();
    std::atomic<uint32_t> rev { 0 };

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (PedalboardProcessor)
};
} // namespace lm
