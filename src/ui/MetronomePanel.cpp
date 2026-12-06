#include "MetronomePanel.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
void configureLevel (juce::Slider& slider, double maximum)
{
    slider.setRange (-60.0, maximum, 0.1);
    slider.setTextBoxStyle (juce::Slider::TextBoxRight, false, 73, 24);
    slider.setTextValueSuffix (" dB");
}

int outputId (int channel, int channels)
{
    return channel * 2 + channels;
}

constexpr const char* beatDescriptions[] = { "Accent", "Normal", "Silent" };
} // namespace

MetronomePanel::MetronomePanel (Engine& e, juce::AudioDeviceManager& dm)
    : engine (e), deviceManager (dm)
{
    title.setFont (uiFont (Type::title, true));
    signature.setFont (monoFont (Type::displayBpm));
    signature.setJustificationType (juce::Justification::centredRight);
    signature.setColour (juce::Label::textColourId, Palette::playing);
    warning.setColour (juce::Label::textColourId, Palette::overdubbing);
    beatsTitle.setFont (uiFont (Type::label, true));
    routingTitle.setFont (uiFont (Type::label, true));

    for (auto* c : std::initializer_list<juce::Component*> {
             &title, &signature, &warning, &beatsTitle, &routingTitle, &click,
             &beatsLabel, &unitLabel, &soundLabel, &whenLabel, &divisionLabel,
             &masterLabel, &accentLabel, &divisionLevelLabel, &beats, &unit,
             &sound, &when, &division, &master, &accent, &divisionLevel })
        addAndMakeVisible (c);

    click.onClick = [this] { post (Command::Type::SetMetronome, click.getToggleState() ? 1 : 0); };
    beats.setRange (1, kMetronomeBeatCount, 1);
    beats.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 42, 26);
    beats.onValueChange = [this] { requestTimeSignature(); };
    for (const auto beatUnit : { 2, 4, 8, 16 })
        unit.addItem ("1/" + juce::String (beatUnit), beatUnit);
    unit.onChange = [this] { requestTimeSignature(); };

    sound.addItemList ({ "Classic", "Wood", "Hi-hat" }, 1);
    sound.onChange = [this] { post (Command::Type::SetMetronomeSound, sound.getSelectedId() - 1); };
    when.addItemList ({ "Always", "Recording only", "Record and overdub" }, 1);
    when.setTooltip ("Count-in clicks regardless of this setting.");
    when.onChange = [this] { post (Command::Type::SetMetronomeTiming, when.getSelectedId() - 1); };
    division.addItemList ({ "None", "8ths", "Triplets", "16ths" }, 1);
    division.onChange = [this] { post (Command::Type::SetMetronomeSubdivision, division.getSelectedId() - 1); };

    configureLevel (master, 6.0);
    configureLevel (accent, 6.0);
    configureLevel (divisionLevel, 0.0);
    accent.setTooltip ("Level of accented beats relative to normal clicks.");
    divisionLevel.setTooltip ("Level of subdivision clicks relative to normal clicks.");
    master.onValueChange = [this]
    {
        post (Command::Type::SetMetronomeLevel, 0, metronomeGainFromDb ((float) master.getValue()));
    };
    accent.onValueChange = [this] { post (Command::Type::SetMetronomeAccentLevel, 0, accent.getValue()); };
    divisionLevel.onValueChange = [this] { post (Command::Type::SetMetronomeSubdivisionLevel, 0, divisionLevel.getValue()); };

    for (size_t i = 0; i < beatButtons.size(); ++i)
    {
        auto& button = beatButtons[i];
        button.setButtonText (juce::String ((int) i + 1));
        button.onClick = [this, i]
        {
            const auto current = engine.transport().metronomeBeats[i].load();
            post (Command::Type::SetMetronomeBeat, ((int) current + 1) % 3, 0.0, (int) i);
        };
        addChildComponent (button);
    }

    for (size_t i = 0; i < destinations.size(); ++i)
    {
        auto& destination = destinations[i];
        destination.enabled.setButtonText ("Send " + juce::String ((int) i + 1));
        destination.output.setTextWhenNothingSelected ("Output unavailable");
        configureLevel (destination.level, 6.0);
        destination.enabled.onClick = [this, i] { updateRoute (i); };
        destination.output.onChange = [this, i] { updateRoute (i); };
        destination.level.onValueChange = [this, i] { updateRoute (i); };
        addAndMakeVisible (destination.enabled);
        addAndMakeVisible (destination.output);
        addAndMakeVisible (destination.level);
    }

    timerCallback();
    setSize (720, 598);
    startTimerHz (15);
}

MetronomePanel::~MetronomePanel()
{
    stopTimer();
}

void MetronomePanel::post (Command::Type type, int64_t integer, double value, int index)
{
    Command c;
    c.type = type;
    c.i64 = integer;
    c.value = value;
    c.track = index;
    engine.post (c);
}

void MetronomePanel::refreshOutputs()
{
    juce::StringArray names;
    juce::BigInteger enabled;
    if (auto* device = deviceManager.getCurrentAudioDevice())
    {
        names = device->getOutputChannelNames();
        enabled = device->getActiveOutputChannels();
    }
    if (names == outputNames && enabled == activeOutputs)
        return;

    outputNames = names;
    activeOutputs = enabled;
    const auto channels = std::min (outputNames.size(), kMaxDeviceChannels);
    auto bus = [&] (int first, int width)
    {
        auto label = "Out " + juce::String (first + 1);
        if (width == 2)
            label += "/" + juce::String (first + 2);
        label += "   " + outputNames[first];
        if (width == 2)
            label += " / " + outputNames[first + 1];
        if (! activeOutputs[first] || (width == 2 && ! activeOutputs[first + 1]))
            label += " (off)";
        return label;
    };

    for (auto& destination : destinations)
    {
        destination.output.clear (juce::dontSendNotification);
        for (int channel = 0; channel < channels; ++channel)
        {
            destination.output.addItem (bus (channel, 1), outputId (channel, 1));
            if (channel + 1 < channels)
                destination.output.addItem (bus (channel, 2), outputId (channel, 2));
        }
    }
}

void MetronomePanel::updateRoute (size_t index)
{
    auto& row = destinations[index];
    // start from what the row shows (not the engine's last published route, which lags
    // the panel's own edits by an audio block, or forever while the device is stopped)
    auto route = row.state.shown;
    const int selected = row.output.getSelectedId();
    if (selected > 0)
    {
        route.channel = (selected - 1) / 2;
        route.channels = (selected - 1) % 2 + 1;
    }
    route.levelDb = (float) row.level.getValue();
    route.enabled = row.enabled.getToggleState();
    if (! engine.postMetronomeRoute ((int) index, route))
        return;
    row.state.posted (route, engine.transport().blocksProcessed.load());
    if (onRouteChanged)
        onRouteChanged ((int) index, route);
}

void MetronomePanel::showRoute (size_t index, const MetronomeRoute& route)
{
    constexpr auto quiet = juce::dontSendNotification;
    auto& destination = destinations[index];
    destination.enabled.setToggleState (route.enabled, quiet);
    if (! destination.output.isPopupActive())
        destination.output.setSelectedId (outputId (route.channel, route.channels), quiet);
    if (! destination.level.isMouseButtonDown())
        destination.level.setValue (route.levelDb, quiet);
}

void MetronomePanel::requestTimeSignature()
{
    if (confirmationPending)
        return;

    const auto& status = engine.transport();
    const auto numerator = (int) beats.getValue();
    const auto denominator = unit.getSelectedId() > 0 ? unit.getSelectedId() : status.denominator.load();
    if (numerator == status.numerator.load() && denominator == status.denominator.load())
        return;

    bool anyClips = false;
    for (int t = 0; t < status.numTracks.load() && ! anyClips; ++t)
        for (int s = 0; s < status.numScenes.load() && ! anyClips; ++s)
            anyClips = engine.slotStatus (t, s).length.load() > 0;

    if (anyClips && status.mode.load() == (int) LoopMode::Tempo)
    {
        confirmationPending = true;
        juce::Component::SafePointer<MetronomePanel> panel (this);
        juce::AlertWindow::showOkCancelBox (juce::MessageBoxIconType::QuestionIcon, "Change time signature?",
            "Changing the signature moves bar boundaries for quantizing and count-in. Existing loops keep their length and audio.",
            "Change signature", "Cancel", this, juce::ModalCallbackFunction::create ([panel, numerator, denominator] (int result)
            {
                if (panel == nullptr)
                    return;
                panel->confirmationPending = false;
                if (result == 1)
                    panel->applyTimeSignature (numerator, denominator);
                else
                    panel->beats.setValue (panel->engine.transport().numerator.load(), juce::dontSendNotification);
                panel->timerCallback();
            }));
    }
    else
    {
        applyTimeSignature (numerator, denominator);
    }
}

void MetronomePanel::applyTimeSignature (int numerator, int denominator)
{
    const auto& status = engine.transport();
    juce::String message;
    if (status.mode.load() == (int) LoopMode::Free && status.masterLength.load() > 0)
    {
        const auto length = (double) status.masterLength.load();
        const TempoGrid proposed { engine.getSampleRate(), status.bpm.load(), numerator, denominator, status.origin.load() };
        const auto bar = proposed.barLength();
        const auto bars = std::max (1.0, std::round (length / bar));
        if (std::abs (length - bars * bar) > 0.5)
            message = "The new bar doesn't divide the master loop at this tempo. Tempo adjusts to keep loop length.";
    }

    Command c;
    c.type = Command::Type::SetTimeSignature;
    c.i64 = numerator;
    c.channels = denominator;
    if (engine.post (c))
        warning.setText (message, juce::dontSendNotification);
}

void MetronomePanel::timerCallback()
{
    constexpr auto quiet = juce::dontSendNotification;
    const auto& status = engine.transport();
    const auto numerator = status.numerator.load();
    const auto denominator = status.denominator.load();
    signature.setText (juce::String (numerator) + "/" + juce::String (denominator), quiet);
    if (! confirmationPending)
    {
        if (! beats.isMouseButtonDown() && ! beats.hasKeyboardFocus (true))
            beats.setValue (numerator, quiet);
        unit.setSelectedId (denominator, quiet);
    }
    click.setToggleState (status.metronomeOn.load(), quiet);
    sound.setSelectedId ((int) status.metronomeSound.load() + 1, quiet);
    when.setSelectedId ((int) status.metronomeTiming.load() + 1, quiet);
    division.setSelectedId ((int) status.metronomeSubdivision.load() + 1, quiet);
    if (! master.isMouseButtonDown()) master.setValue (metronomeDbFromGain (status.metronomeLevel.load()), quiet);
    if (! accent.isMouseButtonDown()) accent.setValue (status.metronomeAccentDb.load(), quiet);
    if (! divisionLevel.isMouseButtonDown()) divisionLevel.setValue (status.metronomeSubdivisionDb.load(), quiet);

    for (size_t i = 0; i < beatButtons.size(); ++i)
    {
        auto& button = beatButtons[i];
        const auto state = status.metronomeBeats[i].load();
        button.setVisible ((int) i < numerator);
        button.setColour (juce::TextButton::buttonColourId, state == MetronomeBeat::Accent ? Palette::playing
                                                         : state == MetronomeBeat::Normal ? Palette::panelLight
                                                                                        : Palette::background);
        button.setColour (juce::TextButton::textColourOffId, state == MetronomeBeat::Accent ? Palette::background
                                                          : state == MetronomeBeat::Normal ? Palette::text
                                                                                         : Palette::textQuiet);
        button.setTitle ("Beat " + juce::String ((int) i + 1) + ", " + beatDescriptions[(int) state]);
        button.setTooltip (juce::String (beatDescriptions[(int) state]) + juce::String::fromUTF8 (" · Click to change"));
    }
    if (visibleBeats != numerator)
    {
        visibleBeats = numerator;
        resized();
    }

    refreshOutputs();
    const auto blocks = status.blocksProcessed.load();
    for (size_t i = 0; i < destinations.size(); ++i)
    {
        auto& destination = destinations[i];
        const auto route = status.metronomeRoutes[i].get();
        if (destination.state.refresh (route, blocks))
            showRoute (i, route);   // else: the engine has not applied this row's edit yet
    }
}

void MetronomePanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    g.setColour (Palette::line);
    for (const int y : { 56, 230, 367 })
        g.drawHorizontalLine (y, 20.0f, (float) getWidth() - 20.0f);
}

void MetronomePanel::resized()
{
    auto r = getLocalBounds().reduced (20, 8);
    auto header = r.removeFromTop (46);
    signature.setBounds (header.removeFromRight (126));
    title.setBounds (header.removeFromLeft (155));
    click.setBounds (header);
    r.removeFromTop (14);

    const auto field = [] (juce::Rectangle<int> bounds, juce::Label& label, juce::Component& control)
    {
        label.setBounds (bounds.removeFromTop (19));
        control.setBounds (bounds.removeFromTop (28).reduced (3, 0));
    };
    const auto width = r.getWidth() / 4;
    auto row = r.removeFromTop (55);
    field (row.removeFromLeft (width), beatsLabel, beats);
    field (row.removeFromLeft (width), unitLabel, unit);
    field (row.removeFromLeft (width), soundLabel, sound);
    field (row, whenLabel, when);

    row = r.removeFromTop (48);
    field (row.removeFromLeft (width), masterLabel, master);
    field (row.removeFromLeft (width), accentLabel, accent);
    field (row.removeFromLeft (width), divisionLabel, division);
    field (row, divisionLevelLabel, divisionLevel);
    warning.setBounds (r.removeFromTop (51));
    r.removeFromTop (10);
    beatsTitle.setBounds (r.removeFromTop (26));
    const auto beatArea = r.removeFromTop (106);
    const auto columns = juce::jlimit (1, 16, visibleBeats);
    const auto beatWidth = juce::jmin (46, beatArea.getWidth() / columns);
    for (size_t i = 0; i < beatButtons.size(); ++i)
    {
        const auto column = (int) i % 16, beatRow = (int) i / 16;
        beatButtons[i].setBounds (beatArea.getX() + column * beatWidth + 2,
                                  beatArea.getY() + beatRow * 40 + 3, beatWidth - 5, 32);
    }
    r.removeFromTop (5);
    routingTitle.setBounds (r.removeFromTop (29));
    for (auto& destination : destinations)
    {
        row = r.removeFromTop (41).reduced (0, 4);
        destination.enabled.setBounds (row.removeFromLeft (80));
        destination.level.setBounds (row.removeFromRight (150));
        destination.output.setBounds (row.reduced (5, 0));
    }
}
} // namespace lm
