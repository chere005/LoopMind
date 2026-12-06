#include "TunerOverlay.h"
#include "LoopMindLookAndFeel.h"
#include "../engine/PitchDetector.h"

#include <bit>

namespace lm
{
class TunerOverlay::Worker : private juce::Thread
{
public:
    explicit Worker (Engine& e) : juce::Thread ("LoopMind tuner"), engine (e) {}
    ~Worker() override { stopThread (500); }

    void start() { startThread(); }
    void stop() { stopThread (500); }

    float latest() const
    {
        if (juce::Time::getMillisecondCounter() - publishedAt.load() > 400u)
            return 0.0f;
        const auto reading = result.load();
        if ((uint32_t) (reading >> 32) == engine.fbv().tunerRevision())
            return std::bit_cast<float> ((uint32_t) reading);
        return 0.0f;
    }

private:
    void run() override
    {
        PitchTap::Chunk chunk;
        while (! threadShouldExit())
        {
            if (! engine.tunerTap().pop (chunk))
            {
                wait (12);
                continue;
            }
            if (chunk.revision != engine.fbv().tunerRevision() || chunk.sampleRate <= 0.0)
                continue;
            if (chunk.revision != revision || chunk.sampleRate != sampleRate)
            {
                revision = chunk.revision;
                sampleRate = chunk.sampleRate;
                stride = std::max (1, (int) std::round (sampleRate / 16000.0));
                filled = groupSize = 0;
                groupSum = 0.0f;
                publish (0.0f);
            }

            for (int i = 0; i < chunk.count; ++i)
            {
                groupSum += chunk.samples[(size_t) i];
                if (++groupSize == stride)
                {
                    window[(size_t) filled++] = groupSum / (float) stride;
                    groupSize = 0;
                    groupSum = 0.0f;
                    if (filled == (int) window.size())
                    {
                        publish (detector.frequency (window, sampleRate / stride));
                        std::copy_n (window.begin() + window.size() / 2, window.size() / 2, window.begin());
                        filled /= 2;
                    }
                }
            }
        }
    }

    void publish (float frequency)
    {
        result.store (((uint64_t) revision << 32) | std::bit_cast<uint32_t> (frequency));
        publishedAt.store (juce::Time::getMillisecondCounter());
    }

    Engine& engine;
    PitchDetector detector;
    std::array<float, 2048> window {};
    std::atomic<uint64_t> result { 0 };
    std::atomic<uint32_t> publishedAt { 0 };
    uint32_t revision = 0;
    double sampleRate = 0.0;
    int stride = 1;
    int filled = 0;
    int groupSize = 0;
    float groupSum = 0.0f;
};

TunerOverlay::TunerOverlay (Engine& engine) : worker (std::make_unique<Worker> (engine))
{
    setOpaque (true);
    close.onClick = [this] { if (onClose) onClose(); };
    close.setWantsKeyboardFocus (false);
    addAndMakeVisible (close);
}

TunerOverlay::~TunerOverlay() = default;

void TunerOverlay::visibilityChanged()
{
    if (isVisible())
    {
        pitch = 0.0f;
        worker->start();
        startTimerHz (20);
    }
    else
    {
        stopTimer();
        worker->stop();
    }
}

void TunerOverlay::timerCallback()
{
    pitch = worker->latest();
    repaint();
}

void TunerOverlay::resized()
{
    close.setBounds (getLocalBounds().reduced (24).removeFromTop (38).removeFromRight (128));
}

void TunerOverlay::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    auto area = getLocalBounds().toFloat().withSizeKeepingCentre (
        std::min (580.0f, (float) getWidth() - 40.0f), 400.0f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (area, 16.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (area, 16.0f, 1.0f);
    area.reduce (32.0f, 24.0f);

    g.setColour (Palette::text);
    g.setFont (uiFont (Type::title, true));
    g.drawText ("Tuner", area.removeFromTop (34.0f).toNearestInt(), juce::Justification::centred);

    const bool hasPitch = pitch > 0.0f;
    const double midiNote = hasPitch ? 69.0 + 12.0 * std::log2 ((double) pitch / 440.0) : 69.0;
    const int note = juce::roundToInt (midiNote);
    const double cents = 100.0 * (midiNote - note);
    const bool inTune = std::abs (cents) < 4.0;
    static constexpr const char* notes[] { "C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B" };
    const auto noteText = hasPitch ? juce::String (notes[(size_t) (note % 12)]) + juce::String (note / 12 - 1)
                                   : juce::String (juce::CharPointer_UTF8 ("—"));
    g.setColour (hasPitch && inTune ? Palette::playing : Palette::text);
    g.setFont (monoFont (Type::displayTunerNote));
    g.drawText (noteText, area.removeFromTop (136.0f).toNearestInt(), juce::Justification::centred);

    const auto meter = area.removeFromTop (42.0f).reduced (16.0f, 10.0f);
    g.setColour (Palette::line);
    g.drawHorizontalLine (juce::roundToInt (meter.getCentreY()), meter.getX(), meter.getRight());
    for (int tick = 0; tick <= 10; ++tick)
    {
        const auto x = meter.getX() + meter.getWidth() * (float) tick / 10.0f;
        const auto height = tick == 5 ? 20.0f : 9.0f;
        g.setColour (tick == 5 ? Palette::playing : Palette::textQuiet);
        g.drawLine (x, meter.getCentreY() - height * 0.5f, x, meter.getCentreY() + height * 0.5f, 1.0f);
    }
    if (hasPitch)
    {
        const auto x = meter.getX() + meter.getWidth() * (float) ((cents + 50.0) / 100.0);
        g.setColour (inTune ? Palette::playing : Palette::overdubbing);
        g.fillEllipse (x - 7.0f, meter.getCentreY() - 7.0f, 14.0f, 14.0f);
    }

    g.setFont (monoFont (Type::label));
    g.setColour (Palette::textDim);
    const auto measurement = hasPitch ? juce::String (pitch, 1) + " Hz   " + juce::String (cents, 1) + " cents"
                                      : juce::String ("Play a string");
    g.drawText (measurement, area.removeFromTop (38.0f).toNearestInt(), juce::Justification::centred);
    g.setFont (uiFont (Type::body));
    g.drawText ("Live monitoring muted", area.removeFromBottom (32.0f).toNearestInt(), juce::Justification::centred);
    g.drawText ("TAP or Esc to close", area.removeFromBottom (32.0f).toNearestInt(), juce::Justification::centred);
}
} // namespace lm
