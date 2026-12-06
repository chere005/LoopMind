#pragma once

#include "StackProcessor.h"

#include <juce_audio_utils/juce_audio_utils.h>

namespace lm
{
class StackEditor final : public juce::AudioProcessorEditor, private juce::Timer
{
public:
    explicit StackEditor (StackProcessor&);
    ~StackEditor() override;

    void paint (juce::Graphics&) override;
    void resized() override;

private:
    struct Row
    {
        juce::Label label;
        juce::Slider slider;
    };

    void timerCallback() override;
    void syncControls();
    void setupRow (Row& row, const juce::String& name, double lo, double hi);
    juce::String noticeText() const;

    StackProcessor& owner;
    juce::ComboBox groupBox, roleBox;
    juce::ComboBoxParameterAttachment groupAttachment, roleAttachment;
    Row loopRow, liveRow, busRow, ceilingRow;
    juce::ToggleButton limiterToggle { "Limiter on (Bus)" };

    int shownGroup = -1;
    uint32_t shownRevision = 0xffffffffu;
    juce::String status;
    float loopPeak = 0.0f, livePeak = 0.0f, busPeak = 0.0f, reduction = 0.0f;
    juce::int64 aloneSince = 0;
    bool showNotice = false;

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (StackEditor)
};
} // namespace lm
