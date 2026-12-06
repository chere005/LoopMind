#pragma once

#include "StackDsp.h"
#include "StackGroup.h"

#include <juce_audio_processors/juce_audio_processors.h>

namespace lm
{
class StackProcessor final : public juce::AudioProcessor,
                             private juce::AudioProcessorValueTreeState::Listener
{
public:
    StackProcessor();
    ~StackProcessor() override;

    const juce::String getName() const override { return "LoopMind Stack"; }
    void prepareToPlay (double sampleRate, int maxBlock) override;
    void releaseResources() override {}
    bool isBusesLayoutSupported (const BusesLayout& layouts) const override;
    void processBlock (juce::AudioBuffer<float>&, juce::MidiBuffer&) override;

    juce::AudioProcessorEditor* createEditor() override;
    bool hasEditor() const override { return true; }

    bool acceptsMidi() const override { return false; }
    bool producesMidi() const override { return false; }
    double getTailLengthSeconds() const override { return 0.0; }

    int getNumPrograms() override { return 1; }
    int getCurrentProgram() override { return 0; }
    void setCurrentProgram (int) override {}
    const juce::String getProgramName (int) override { return {}; }
    void changeProgramName (int, const juce::String&) override {}

    void getStateInformation (juce::MemoryBlock&) override;
    void setStateInformation (const void*, int) override;

    int groupIndex() const noexcept { return (int) (binding.load() & 0xffu); }
    StackRole role() const noexcept { return (StackRole) ((binding.load() >> 8) & 0xffu); }
    StackGroup& group() const noexcept { return StackGroups::get (groupIndex()); }

    /** Message thread: move this instance (also what the host parameters do). */
    void setGroupAndRole (int newGroup, StackRole newRole);

    juce::AudioProcessorValueTreeState& parameters() noexcept { return apvts; }

private:
    void parameterChanged (const juce::String& id, float value) override;
    void rebind (int newGroup, StackRole newRole);
    static juce::AudioProcessorValueTreeState::ParameterLayout makeLayout();

    juce::AudioProcessorValueTreeState apvts;
    juce::SpinLock bindLock;   // rebind() only; never taken on the audio thread
    // group | role << 8 | (slot + 1) << 16, read once per block
    std::atomic<uint32_t> binding { 0 };
    StackDspState dsp;
    double sampleRate = 48000.0;
    float heldPeak = 0.0f, heldReduction = 0.0f;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StackProcessor)
};
} // namespace lm
