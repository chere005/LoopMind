#include "TrackHeader.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
TrackHeader::TrackHeader (Engine& e, ProjectInfo& info, int trackIndex)
    : engine (e), project (info), track (trackIndex)
{
    name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);
    name.setFont (juce::Font (juce::FontOptions (20.0f, juce::Font::bold)));
    name.setEditable (false, true, false);
    name.setTooltip ("Double-click to rename");
    name.onTextChange = [this]
    {
        project.trackNames[(size_t) track] = name.getText();
        if (onEdited) onEdited();
    };
    addAndMakeVisible (name);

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
        engine.trackParams (track).outputChannel.store ((id - 1) * 2);
        if (onEdited) onEdited();
    };
    addAndMakeVisible (input);
    addAndMakeVisible (output);

    styleToggle (arm, Palette::recording);
    styleToggle (monitor, Palette::accent);
    styleToggle (print, Palette::accent);
    styleToggle (mute, Palette::overdubbing);
    styleToggle (solo, Palette::selected.darker (0.3f));
    arm.setTooltip ("Armed tracks can record");
    monitor.setTooltip ("Software input monitoring through the track's FX (turn the interface's Direct Monitor off). Its level is the LIVE IN slider; this track's volume, mute and solo affect its loops only");
    print.setTooltip ("Print FX: record the processed (wet) signal. Off = record dry, play loops through the FX");

    arm.onClick = [this] { engine.trackParams (track).arm.store (arm.getToggleState()); };
    monitor.onClick = [this] { engine.trackParams (track).monitor.store (monitor.getToggleState()); };
    print.onClick = [this] { engine.trackParams (track).printFx.store (print.getToggleState()); };
    mute.onClick = [this] { engine.trackParams (track).mute.store (mute.getToggleState()); };
    solo.onClick = [this] { engine.trackParams (track).solo.store (solo.getToggleState()); };
    for (auto* b : { &arm, &monitor, &print, &mute, &solo })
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
    output.clear (juce::dontSendNotification);
    for (int i = 0; i + 1 < juce::jmax (2, outputNames.size()); i += 2)
        output.addItem ("Out " + juce::String (i + 1) + "/" + juce::String (i + 2), i / 2 + 1);
}

void TrackHeader::refresh()
{
    const auto& tp = engine.trackParams (track);

    if (name.getText() != project.trackNames[(size_t) track] && ! name.isBeingEdited())
        name.setText (project.trackNames[(size_t) track], juce::dontSendNotification);

    const auto inId = tp.inputChannel.load() * 2 + (tp.stereoInput.load() ? 2 : 1);
    if (input.getSelectedId() != inId)
        input.setSelectedId (inId, juce::dontSendNotification);
    const auto outId = tp.outputChannel.load() / 2 + 1;
    if (output.getSelectedId() != outId)
        output.setSelectedId (outId, juce::dontSendNotification);

    arm.setToggleState (tp.arm.load(), juce::dontSendNotification);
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
    auto r = getLocalBounds().toFloat().reduced (3.0f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (r, 8.0f);
    if (selectedTrack == track)
    {
        g.setColour (Palette::selected);
        g.drawRoundedRectangle (r.reduced (1.0f), 8.0f, 3.0f);
    }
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
    auto r = getLocalBounds().reduced (10, 8);
    const auto rowH = juce::jlimit (20, 34, (r.getHeight() - 16) / 4);

    auto row1 = r.removeFromTop (rowH + 4);
    solo.setBounds (row1.removeFromRight (rowH + 6));
    row1.removeFromRight (4);
    mute.setBounds (row1.removeFromRight (rowH + 6));
    name.setBounds (row1);

    r.removeFromTop (3);
    auto row2 = r.removeFromTop (rowH);
    input.setBounds (row2.removeFromLeft (row2.getWidth() * 3 / 5).reduced (0, 1));
    row2.removeFromLeft (4);
    output.setBounds (row2.reduced (0, 1));

    r.removeFromTop (3);
    auto row3 = r.removeFromTop (rowH);
    const auto w = row3.getWidth() / 4;
    arm.setBounds (row3.removeFromLeft (w - 3));
    row3.removeFromLeft (4);
    monitor.setBounds (row3.removeFromLeft (w - 3));
    row3.removeFromLeft (4);
    print.setBounds (row3);

    r.removeFromTop (3);
    auto row4 = r.removeFromTop (rowH);
    pan.setBounds (row4.removeFromRight (rowH + 4));
    volume.setBounds (row4);
}
} // namespace lm
