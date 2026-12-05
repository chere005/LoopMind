#include "TrackHeader.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
TrackHeader::TrackHeader (Engine& e, ProjectInfo& info, int trackIndex)
    : engine (e), project (info), track (trackIndex)
{
    name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);
    name.setFont (uiFont (19.0f, true));
    name.setEditable (false, true, false);
    name.setTooltip ("Double-click to rename");
    name.onTextChange = [this]
    {
        project.trackNames[(size_t) track] = name.getText();
        if (onEdited) onEdited();
    };
    addAndMakeVisible (name);
    fxSummary.setFont (uiFont (11.0f));
    fxSummary.setColour (juce::Label::textColourId, Palette::textDim);
    addAndMakeVisible (fxSummary);

    auto& tp = engine.trackParams (track);

    input.setTooltip ("Input channel(s) recorded on this track");
    input.onChange = [this]
    {
        const auto id = input.getSelectedId();
        if (id <= 0) return;
        auto& p = engine.trackParams (track);
        p.inputChannel.store ((id - 1) / 2);
        p.stereoInput.store (((id - 1) % 2) == 1);
        if (onEdited) onEdited();
    };
    output.setTooltip ("Output pair");
    output.onChange = [this]
    {
        const auto id = output.getSelectedId();
        if (id <= 0) return;
        auto& params = engine.trackParams (track);
        if (id <= kMixerOutputCount)
        {
            params.outputChannel.store ((id - 1) * 2);
            params.outputBus.store (kMixerHardware);
        }
        else
        {
            params.outputBus.store (id - kMixerOutputCount - 1);
        }
        if (onEdited) onEdited();
    };
    addAndMakeVisible (input);
    addAndMakeVisible (output);

    styleToggle (monitor, Palette::accent);
    styleToggle (print, Palette::accent);
    styleToggle (mute, Palette::overdubbing);
    styleToggle (solo, Palette::stopped.darker (0.45f));
    monitor.setTooltip ("Software input monitoring through the track's FX (turn the interface's Direct Monitor off). Its level is the LIVE IN slider; this track's volume, mute and solo affect its loops only");
    print.setTooltip ("Print FX: record the processed (wet) signal. Off = record dry, play loops through the FX");

    monitor.onClick = [this] { engine.trackParams (track).monitor.store (monitor.getToggleState()); };
    print.onClick = [this] { engine.trackParams (track).printFx.store (print.getToggleState()); };
    mute.onClick = [this] { engine.trackParams (track).mute.store (mute.getToggleState()); };
    solo.onClick = [this] { engine.trackParams (track).solo.store (solo.getToggleState()); };
    for (auto* b : { &monitor, &print, &mute, &solo })
        addAndMakeVisible (b);

    volume.setRange (0.0, 1.0);
    volume.setValue (tp.volume.load(), juce::dontSendNotification);
    volume.setTooltip ("Volume");
    volume.onValueChange = [this] { engine.trackParams (track).volume.store ((float) volume.getValue()); };
    addAndMakeVisible (volume);

    pan.setRange (-1.0, 1.0);
    pan.setValue (tp.pan.load(), juce::dontSendNotification);
    pan.setDoubleClickReturnValue (true, 0.0);
    pan.setTooltip ("Pan (double-click to centre)");
    pan.onValueChange = [this] { engine.trackParams (track).pan.store ((float) pan.getValue()); };
    addAndMakeVisible (pan);

    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);

    refresh();
}

void TrackHeader::styleToggle (juce::TextButton& b, juce::Colour onColour)
{
    b.setComponentID ("compact-control");
    b.setClickingTogglesState (true);
    b.setColour (juce::TextButton::buttonOnColourId, onColour);
}

void TrackHeader::setChannelNames (const juce::StringArray& inputs, const juce::StringArray& outputs)
{
    if (inputs == inputNames && outputs == outputNames)
        return;
    inputNames = inputs;
    outputNames = outputs;
    rebuildInputCombo();
    rebuildOutputCombo();
}

void TrackHeader::rebuildInputCombo()
{
    input.clear (juce::dontSendNotification);
    for (int i = 0; i < inputNames.size(); ++i)
    {
        input.addItem ("In " + juce::String (i + 1) + "  " + inputNames[i], i * 2 + 1);
        if (i + 1 < inputNames.size())
            input.addItem ("In " + juce::String (i + 1) + "+" + juce::String (i + 2) + " (stereo)", i * 2 + 2);
    }
    if (inputNames.isEmpty())
        input.addItem ("In 1", 1);
}

void TrackHeader::rebuildOutputCombo()
{
    busNames = project.busNames;
    output.clear (juce::dontSendNotification);
    const auto channels = juce::jlimit (2, kMaxDeviceChannels, outputNames.size());
    for (int i = 0; i < channels; i += 2)
    {
        auto label = "Out " + juce::String (i + 1);
        if (i + 1 < channels) label += "/" + juce::String (i + 2);
        output.addItem (label, i / 2 + 1);
    }
    output.addSeparator();
    for (int i = 0; i < kMixerBusCount; ++i)
        output.addItem (busNames[(size_t) i], kMixerOutputCount + i + 1);
}

void TrackHeader::refresh()
{
    const auto& tp = engine.trackParams (track);
    fxSummary.setText (engine.getTrackChain (track) != nullptr ? "Input FX" : "No effects", juce::dontSendNotification);

    if (name.getText() != project.trackNames[(size_t) track] && ! name.isBeingEdited())
        name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);

    const auto inId = tp.inputChannel.load() * 2 + (tp.stereoInput.load() ? 2 : 1);
    if (input.getSelectedId() != inId)
        input.setSelectedId (inId, juce::dontSendNotification);
    if (busNames != project.busNames)
        rebuildOutputCombo();
    const auto bus = tp.outputBus.load();
    const auto outId = bus == kMixerHardware ? tp.outputChannel.load() / 2 + 1 : kMixerOutputCount + bus + 1;
    if (output.getSelectedId() != outId)
        output.setSelectedId (outId, juce::dontSendNotification);

    monitor.setToggleState (tp.monitor.load(), juce::dontSendNotification);
    print.setToggleState (tp.printFx.load(), juce::dontSendNotification);
    mute.setToggleState (tp.mute.load(), juce::dontSendNotification);
    solo.setToggleState (tp.solo.load(), juce::dontSendNotification);

    if (! volume.isMouseButtonDown() && std::abs (volume.getValue() - tp.volume.load()) > 1.0e-4)
        volume.setValue (tp.volume.load(), juce::dontSendNotification);
    if (! pan.isMouseButtonDown() && std::abs (pan.getValue() - tp.pan.load()) > 1.0e-4)
        pan.setValue (tp.pan.load(), juce::dontSendNotification);

    repaint();
}

void TrackHeader::paint (juce::Graphics& g)
{
    const auto selectedTrack = engine.transport().selectedTrack.load();
    const auto r = getLocalBounds().toFloat().reduced (3.0f);
    g.setColour (selectedTrack == track ? Palette::panelLight : Palette::panel);
    g.fillRoundedRectangle (r, 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r, 8.0f, 1.0f);
    g.setColour (Palette::track (track));
    g.fillRoundedRectangle (r.withWidth (3.0f).reduced (0.0f, 7.0f), 1.5f);
}

void TrackHeader::mouseDown (const juce::MouseEvent&)
{
    Command c;
    c.type = Command::Type::Select;
    c.track = track;
    c.scene = engine.transport().selectedScene.load();
    engine.post (c);
}

void TrackHeader::resized()
{
    auto r = getLocalBounds().reduced (11, 6);
    name.setBounds (r.removeFromTop (23));
    fxSummary.setBounds (r.removeFromTop (14));

    auto buttons = r.removeFromTop (22);
    const auto cell = buttons.getWidth() / 4;
    for (auto* button : { &monitor, &mute, &solo, &print })
        button->setBounds (buttons.removeFromLeft (cell).reduced (1, 0));

    r.removeFromTop (2);
    auto channels = r.removeFromTop (20);
    input.setBounds (channels.removeFromLeft (channels.getWidth() * 3 / 5).reduced (1, 0));
    output.setBounds (channels.reduced (1, 0));

    r.removeFromTop (1);
    auto levels = r.removeFromTop (juce::jmin (25, r.getHeight()));
    pan.setBounds (levels.removeFromRight (27));
    volume.setBounds (levels);
}
} // namespace lm
