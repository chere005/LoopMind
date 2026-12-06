#pragma once

#include "../engine/Engine.h"
#include <juce_audio_utils/juce_audio_utils.h>
#include "../model/MetronomeRouteEdit.h"

namespace lm
{
class MetronomePanel final : public juce::Component,
                             private juce::Timer
{
public:
    MetronomePanel (Engine&, juce::AudioDeviceManager&);
    ~MetronomePanel() override;

    void paint (juce::Graphics&) override;
    void resized() override;
    std::function<void (int, MetronomeRoute)> onRouteChanged;

private:
    struct Destination
    {
        juce::ToggleButton enabled;
        juce::ComboBox output;
        juce::Slider level { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
        MetronomeRouteRow state;   // what the row shows and its not yet applied edit

    };

    void timerCallback() override;
    void refreshOutputs();
    void updateRoute (size_t);
    void showRoute (size_t, const MetronomeRoute&);
    void requestTimeSignature();
    void applyTimeSignature (int numerator, int denominator);
    void post (Command::Type, int64_t integer = 0, double value = 0.0, int index = 0);

    Engine& engine;
    juce::AudioDeviceManager& deviceManager;
    juce::Label title { {}, "Metronome" }, signature, warning, beatsTitle { {}, "Beat accents" },
                routingTitle { {}, "Click destinations" };
    juce::ToggleButton click { "Enable click" };
    juce::Label beatsLabel { {}, "Beats per measure" }, unitLabel { {}, "Beat unit" },
                soundLabel { {}, "Sound" }, whenLabel { {}, "When" }, divisionLabel { {}, "Subdivision" },
                masterLabel { {}, "Click level" }, accentLabel { {}, "Accent level" },
                divisionLevelLabel { {}, "Subdivision level" };
    juce::Slider beats { juce::Slider::IncDecButtons, juce::Slider::TextBoxLeft };
    juce::ComboBox unit, sound, when, division;
    juce::Slider master { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider accent { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    juce::Slider divisionLevel { juce::Slider::LinearHorizontal, juce::Slider::TextBoxRight };
    std::array<juce::TextButton, kMetronomeBeatCount> beatButtons;
    std::array<Destination, kMetronomeRouteCount> destinations;
    juce::StringArray outputNames;
    juce::BigInteger activeOutputs;
    int visibleBeats = 0;
    bool confirmationPending = false;
};
} // namespace lm
