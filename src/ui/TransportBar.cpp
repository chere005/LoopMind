#include "TransportBar.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
    struct TimeSig { int num, den; const char* text; };
    const TimeSig kTimeSigs[] = { { 4, 4, "4/4" }, { 3, 4, "3/4" }, { 2, 4, "2/4" }, { 5, 4, "5/4" },
                                  { 6, 8, "6/8" }, { 7, 8, "7/8" }, { 12, 8, "12/8" } };
}

TransportBar::TransportBar (Engine& e) : engine (e)
{
    play.setClickingTogglesState (false);
    play.onClick = [this]
    {
        if (engine.transport().running.load())
            post (Command::Type::StopAll);
        else
            post (Command::Type::TransportPlay);
    };

    tempo.setRange (20.0, 400.0, 0.01);
    tempo.setNumDecimalPlacesToDisplay (2);
    tempo.setTextValueSuffix (" BPM");
    tempo.setTextBoxStyle (juce::Slider::TextBoxLeft, false, 110, 28);
    tempo.onValueChange = [this] { post (Command::Type::SetTempo, 0, tempo.getValue()); };

    tap.onClick = [this] { engine.postAction (Action::TapTempo); };

    for (int i = 0; i < (int) std::size (kTimeSigs); ++i)
        timeSig.addItem (kTimeSigs[i].text, i + 1);
    timeSig.onChange = [this]
    {
        const auto i = timeSig.getSelectedId() - 1;
        if (i >= 0) post (Command::Type::SetTimeSignature, kTimeSigs[i].num, 0.0, kTimeSigs[i].den);
    };

    metronome.setClickingTogglesState (true);
    metronome.setColour (juce::TextButton::buttonOnColourId, Palette::accent);
    metronome.onClick = [this] { post (Command::Type::SetMetronome, metronome.getToggleState() ? 1 : 0); };
    metronomeLevel.setRange (0.0, 1.0);
    metronomeLevel.setTooltip ("Metronome level");
    metronomeLevel.onValueChange = [this] { post (Command::Type::SetMetronomeLevel, 0, metronomeLevel.getValue()); };

    inputMonitor.setRange (0.0, 1.0);
    inputMonitor.setTooltip ("Live input monitoring level (the guitar you hear while playing). Independent of the "
                             "loop tracks' volume, mute and solo.");
    inputMonitor.onValueChange = [this]
    {
        engine.setInputMonitorLevel ((float) inputMonitor.getValue());
        if (onInputMonitorLevelChanged) onInputMonitorLevelChanged ((float) inputMonitor.getValue());
    };
    inputMonitorLabel.setFont (juce::Font (juce::FontOptions (14.0f, juce::Font::bold)));
    inputMonitorLabel.setColour (juce::Label::textColourId, Palette::textDim);
    inputMonitorLabel.setJustificationType (juce::Justification::centredRight);
    inputMonitorLabel.setTooltip (inputMonitor.getTooltip());

    countIn.addItem ("No count-in", 1);
    countIn.addItem ("Count-in 1 bar", 2);
    countIn.addItem ("Count-in 2 bars", 3);
    countIn.onChange = [this] { post (Command::Type::SetCountIn, countIn.getSelectedId() - 1); };

    quantize.addItem ("Quantize: off", 1);
    quantize.addItem ("Quantize: beat", 2);
    quantize.addItem ("Quantize: bar", 3);
    quantize.addItem ("Quantize: loop", 4);
    quantize.onChange = [this] { post (Command::Type::SetQuantize, quantize.getSelectedId() - 1); };

    mode.addItem ("Free mode", 1);
    mode.addItem ("Tempo mode", 2);
    mode.setTooltip ("Free: the first loop sets the length and tempo. Tempo: loops are whole bars.");
    mode.onChange = [this] { post (Command::Type::SetMode, mode.getSelectedId() - 1); };

    freeBars.addItem ("First loop: auto bars", 1);
    for (int b : { 1, 2, 4, 8 })
        freeBars.addItem ("First loop = " + juce::String (b) + (b == 1 ? " bar" : " bars"), b + 1);
    freeBars.setTooltip ("Free mode: how many bars the first loop is, to derive the tempo");
    freeBars.onChange = [this] { post (Command::Type::SetFreeBars, freeBars.getSelectedId() == 1 ? 0 : freeBars.getSelectedId() - 1); };

    position.setFont (juce::Font (juce::FontOptions (26.0f, juce::Font::bold)));
    position.setJustificationType (juce::Justification::centred);
    for (auto* l : { &cpu, &latency, &midi, &expression })
    {
        l->setFont (juce::Font (juce::FontOptions (15.0f)));
        l->setColour (juce::Label::textColourId, Palette::textDim);
    }
    expression.setTooltip ("Expression pedal target (toe switch flips it)");

    newButton.onClick = [this] { if (onNew) onNew(); };
    openButton.onClick = [this] { if (onOpen) onOpen(); };
    saveButton.onClick = [this] { if (onSave) onSave(); };
    settingsButton.onClick = [this] { if (onSettings) onSettings(); };
    midiButton.onClick = [this] { if (onMidi) onMidi(); };

    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &play, &tempo, &tap, &timeSig, &metronome, &metronomeLevel, &countIn, &quantize, &mode, &freeBars,
             &position, &cpu, &latency, &midi, &expression, &inputMonitor, &inputMonitorLabel, &newButton, &openButton, &saveButton, &settingsButton, &midiButton })
    {
        addAndMakeVisible (c);
        c->setWantsKeyboardFocus (false);
        c->setMouseClickGrabsKeyboardFocus (false);
    }

    refresh (0.0, {}, {}, true);
}

void TransportBar::post (Command::Type type, int64_t i64, double value, int channels)
{
    Command c;
    c.type = type;
    c.i64 = i64;
    c.value = value;
    c.channels = channels;
    engine.post (c);
}

void TransportBar::refresh (double cpuUsage, const juce::String& latencyText, const juce::String& midiText, bool midiOk)
{
    const auto& ts = engine.transport();
    const auto running = ts.running.load();
    play.setButtonText (running || ts.stopping.load() ? "STOP" : "PLAY");
    play.setColour (juce::TextButton::buttonColourId, running ? Palette::playing.darker (0.2f) : Palette::panelLight);

    if (! tempo.isMouseButtonDown() && std::abs (tempo.getValue() - ts.bpm.load()) > 0.005)
        tempo.setValue (ts.bpm.load(), juce::dontSendNotification);

    for (int i = 0; i < (int) std::size (kTimeSigs); ++i)
        if (kTimeSigs[i].num == ts.numerator.load() && kTimeSigs[i].den == ts.denominator.load()
             && timeSig.getSelectedId() != i + 1)
            timeSig.setSelectedId (i + 1, juce::dontSendNotification);

    metronome.setToggleState (ts.metronomeOn.load(), juce::dontSendNotification);
    if (! metronomeLevel.isMouseButtonDown())
        metronomeLevel.setValue (ts.metronomeLevel.load(), juce::dontSendNotification);
    if (! inputMonitor.isMouseButtonDown())
        inputMonitor.setValue (engine.getInputMonitorLevel(), juce::dontSendNotification);
    countIn.setSelectedId (ts.countInBars.load() + 1, juce::dontSendNotification);
    quantize.setSelectedId (ts.quantize.load() + 1, juce::dontSendNotification);
    mode.setSelectedId (ts.mode.load() + 1, juce::dontSendNotification);
    freeBars.setSelectedId (ts.freeBars.load() == 0 ? 1 : ts.freeBars.load() + 1, juce::dontSendNotification);
    freeBars.setEnabled (ts.mode.load() == (int) LoopMode::Free);

    // bar.beat position
    const auto sr = engine.getSampleRate();
    if (sr > 0 && running)
    {
        const auto beatLen = sr * 60.0 / ts.bpm.load() * 4.0 / (double) ts.denominator.load();
        const auto beats = std::floor ((double) (ts.position.load() - ts.origin.load()) / beatLen);
        const auto num = ts.numerator.load();
        auto bar = (int) std::floor (beats / num);
        auto beat = (int) (beats - (double) bar * num);
        position.setText (juce::String (bar + 1) + "." + juce::String (beat + 1), juce::dontSendNotification);
        position.setColour (juce::Label::textColourId, ts.countingIn.load() ? Palette::recording : Palette::text);
    }
    else
    {
        position.setText ("-.-", juce::dontSendNotification);
    }

    cpu.setText ("CPU " + juce::String (juce::roundToInt (cpuUsage * 100.0)) + "%", juce::dontSendNotification);
    latency.setText (latencyText, juce::dontSendNotification);
    midi.setText (midiText, juce::dontSendNotification);
    midi.setColour (juce::Label::textColourId, midiOk ? Palette::playing : Palette::recording);
    expression.setText (ts.expressionTarget.load() == (int) ExpressionTarget::TrackVolume ? "EXP: track volume"
                                                                                          : "EXP: overdub feedback",
                        juce::dontSendNotification);
}

void TransportBar::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
    g.setColour (Palette::panelLight);
    g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
}

void TransportBar::resized()
{
    auto r = getLocalBounds().reduced (8, 6);
    auto top = r.removeFromTop (r.getHeight() / 2).reduced (0, 3);
    auto bottom = r.reduced (0, 3);

    play.setBounds (top.removeFromLeft (96));
    top.removeFromLeft (8);
    position.setBounds (top.removeFromLeft (90));
    top.removeFromLeft (8);
    tempo.setBounds (top.removeFromLeft (200));
    top.removeFromLeft (6);
    tap.setBounds (top.removeFromLeft (64));
    top.removeFromLeft (10);
    timeSig.setBounds (top.removeFromLeft (80));
    top.removeFromLeft (10);
    metronome.setBounds (top.removeFromLeft (80));
    top.removeFromLeft (4);
    metronomeLevel.setBounds (top.removeFromLeft (90));
    top.removeFromLeft (10);
    countIn.setBounds (top.removeFromLeft (150));
    top.removeFromLeft (8);
    quantize.setBounds (top.removeFromLeft (150));
    top.removeFromLeft (8);
    mode.setBounds (top.removeFromLeft (130));
    top.removeFromLeft (8);
    freeBars.setBounds (top.removeFromLeft (juce::jmin (200, top.getWidth())));

    newButton.setBounds (bottom.removeFromLeft (70));
    bottom.removeFromLeft (6);
    openButton.setBounds (bottom.removeFromLeft (70));
    bottom.removeFromLeft (6);
    saveButton.setBounds (bottom.removeFromLeft (70));
    bottom.removeFromLeft (16);
    settingsButton.setBounds (bottom.removeFromLeft (150));
    bottom.removeFromLeft (6);
    midiButton.setBounds (bottom.removeFromLeft (120));
    bottom.removeFromLeft (12);
    inputMonitorLabel.setBounds (bottom.removeFromLeft (62));
    bottom.removeFromLeft (4);
    inputMonitor.setBounds (bottom.removeFromLeft (110));
    bottom.removeFromLeft (12);
    expression.setBounds (bottom.removeFromLeft (175));
    midi.setBounds (bottom.removeFromLeft (190));
    cpu.setBounds (bottom.removeFromRight (90));
    latency.setBounds (bottom);
}
} // namespace lm
