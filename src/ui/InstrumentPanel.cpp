#include "InstrumentPanel.h"
#include "LoopMindLookAndFeel.h"
#include "../model/InstrumentTracks.h"
#include "../instruments/KeyboardHub.h"

namespace lm
{
namespace InstrumentUi
{
std::function<std::vector<std::pair<juce::String, juce::String>>()> keyboards;
std::function<int()> lastPreset;
std::function<void (int)> presetChosen;
std::function<void (const juce::String&)> showMessage;
std::function<juce::StringArray()> pluginInstruments;
std::function<bool (Engine&, ProjectInfo&, int, int)> choosePlugin;
std::function<void (int)> openPluginEditor;
std::function<int (int)> playingPlugin;

static juce::StringArray pluginNames()
{
    return pluginInstruments ? pluginInstruments() : juce::StringArray();
}

void addPresetItems (juce::PopupMenu& menu, int firstId, int current)
{
    juce::String category;
    for (int i = 0; i < InstrumentPresets::count(); ++i)
    {
        const auto& p = InstrumentPresets::get (i);
        if (category != p.category)
        {
            category = p.category;
            menu.addSectionHeader (category);
        }
        menu.addItem (firstId + i, p.name, true, i == current);
    }
    const auto plugins = pluginNames();
    if (! plugins.isEmpty())
        menu.addSectionHeader ("Plugin instruments");
    for (int i = 0; i < plugins.size(); ++i)
        menu.addItem (firstId + kPluginItemOffset + i, plugins[i]);
}

void addPresetItems (juce::ComboBox& combo, int firstId)
{
    juce::String category;
    for (int i = 0; i < InstrumentPresets::count(); ++i)
    {
        const auto& p = InstrumentPresets::get (i);
        if (category != p.category)
        {
            category = p.category;
            combo.addSectionHeading (category);
        }
        combo.addItem (p.name, firstId + i);
    }
    const auto plugins = pluginNames();
    if (! plugins.isEmpty())
        combo.addSectionHeading ("Plugin instruments");
    for (int i = 0; i < plugins.size(); ++i)
        combo.addItem (plugins[i], firstId + kPluginItemOffset + i);
}
} // namespace InstrumentUi

InstrumentPanel::InstrumentPanel (Engine& e, ProjectInfo& info, int t) : engine (e), project (info), track (t)
{
    title.setFont (uiFont (Type::label, true));
    title.setColour (juce::Label::textColourId, Palette::track (track));
    addAndMakeVisible (title);

    preset.setTooltip ("Instrument preset");
    InstrumentUi::addPresetItems (preset, 1);
    preset.onChange = [this] { if (preset.getSelectedId() > 0) choosePreset (preset.getSelectedId() - 1); };
    addAndMakeVisible (preset);
    editPlugin.setTooltip ("Open the plugin's own editor");
    editPlugin.onClick = [this] { if (InstrumentUi::openPluginEditor) InstrumentUi::openPluginEditor (track); };
    addChildComponent (editPlugin);

    midiLabel.setText ("Played by", juce::dontSendNotification);
    midiLabel.setColour (juce::Label::textColourId, Palette::textDim);
    midiLabel.setFont (uiFont (Type::small));
    addAndMakeVisible (midiLabel);
    midiIn.setTooltip ("All keyboards: the keyboard plays the selected instrument track (and keeps playing it "
                       "while an audio track is selected). A specific keyboard always plays this track.");
    midiIn.onChange = [this]
    {
        const auto id = midiIn.getSelectedId();
        if (id <= 0) return;
        const auto name = id == 1 ? juce::String() : midiIn.getItemText (midiIn.indexOfItemId (id));
        project.trackMidiInputs[(size_t) track] = name;
        engine.setTrackMidiInput (track, name.isEmpty() ? 0u : midiDeviceId (name));
        if (onEdited) onEdited();
    };
    addAndMakeVisible (midiIn);

    for (int i = 0; i < kInstrumentMacros; ++i)
    {
        auto& knob = knobs[(size_t) i];
        knob.setSliderStyle (juce::Slider::RotaryHorizontalVerticalDrag);
        knob.setTextBoxStyle (juce::Slider::NoTextBox, false, 0, 0);
        knob.setRange (0.0, 1.0);
        knob.setColour (juce::Slider::rotarySliderFillColourId, Palette::track (track));
        knob.setPopupDisplayEnabled (true, false, nullptr);
        knob.onValueChange = [this, i]
        {
            if (auto* inst = engine.getTrackInstrument (track))
                inst->setMacro (i, (float) knobs[(size_t) i].getValue());
            if (onEdited) onEdited();
        };
        addAndMakeVisible (knob);
        auto& name = knobNames[(size_t) i];
        name.setJustificationType (juce::Justification::centred);
        name.setFont (uiFont (Type::small));
        name.setColour (juce::Label::textColourId, Palette::textDim);
        addAndMakeVisible (name);
    }

    pan.onChange = [this] (float value)
    {
        engine.setPlayPan (track, value);
        if (onEdited) onEdited();
    };
    addAndMakeVisible (pan);

    hint.setFont (uiFont (Type::caption));
    hint.setColour (juce::Label::textColourId, Palette::textQuiet);
    hint.setText ("Knobs K1-K5 of the keyboard follow these. Sustain pedal, pitch bend and mod wheel work.",
                  juce::dontSendNotification);
    addAndMakeVisible (hint);

    refresh();
    setSize (470, 274);
    startTimerHz (10);
}

void InstrumentPanel::choosePreset (int index)
{
    if (index >= InstrumentUi::kPluginItemOffset)
    {
        if (InstrumentUi::choosePlugin && InstrumentUi::choosePlugin (engine, project, track, index - InstrumentUi::kPluginItemOffset))
        {
            shownPreset = -1;
            shownName.clear();
            refresh();
            if (onEdited) onEdited();
        }
        return;
    }
    if (auto* inst = engine.getTrackInstrument (track); inst != nullptr && ! inst->isPlugin() && inst->getPresetIndex() == index)
        return;
    // an audio track becoming an instrument track goes through chooseSlot: its FX and MON are kept
    // for "Back to an audio input", and its input's MON is handed on
    if (engine.getTrackInstrument (track) == nullptr)
        InstrumentTracks::chooseSlot (engine, project, track, index);
    else
        InstrumentTracks::setInstrument (engine, project, track, index, nullptr, false);
    if (InstrumentUi::presetChosen) InstrumentUi::presetChosen (index);
    shownPreset = -1;
    refresh();
    if (onEdited) onEdited();
}

void InstrumentPanel::refresh()
{
    auto* inst = engine.getTrackInstrument (track);
    title.setText ((project.trackNames[(size_t) track].isEmpty() ? "Track " + juce::String (track + 1)
                                                                  : project.trackNames[(size_t) track])
                       + (inst != nullptr ? "  -  instrument" : "  -  audio input"),
                   juce::dontSendNotification);
    if (inst == nullptr)
        return;

    const auto index = inst->getPresetIndex();
    const auto name = juce::String::fromUTF8 (inst->displayName());
    if (inst->isPlugin())
    {
        if (preset.getText() != name)
            preset.setText (name, juce::dontSendNotification);
    }
    else if (preset.getSelectedId() != index + 1)
        preset.setSelectedId (index + 1, juce::dontSendNotification);
    if (editPlugin.isVisible() != inst->isPlugin())
    {
        editPlugin.setVisible (inst->isPlugin());
        resized();
    }
    if (index != shownPreset || name != shownName)
    {
        shownPreset = index;
        shownName = name;
        for (int i = 0; i < kInstrumentMacros; ++i)
        {
            const auto macro = juce::String::fromUTF8 (inst->macroName (i));
            const bool used = macro.isNotEmpty() && macro != "-";
            knobNames[(size_t) i].setText (used ? macro : juce::String(), juce::dontSendNotification);
            knobs[(size_t) i].setVisible (used);
        }
    }
    for (int i = 0; i < kInstrumentMacros; ++i)
        if (! knobs[(size_t) i].isMouseButtonDown())
            knobs[(size_t) i].setValue (inst->getMacro (i), juce::dontSendNotification);
    pan.show (engine.trackParams (track).playPan.load());

    // keyboards: All + each connected one (+ the saved one if it is unplugged)
    juce::StringArray names;
    if (InstrumentUi::keyboards)
        for (const auto& k : InstrumentUi::keyboards())
            names.add (k.first);
    const auto& chosen = project.trackMidiInputs[(size_t) track];
    if (chosen.isNotEmpty())
        names.addIfNotAlreadyThere (chosen);
    juce::StringArray current;
    for (int i = 1; i < midiIn.getNumItems(); ++i)
        current.add (midiIn.getItemText (i));
    if (current != names || midiIn.getNumItems() == 0)
    {
        midiIn.clear (juce::dontSendNotification);
        midiIn.addItem ("All keyboards", 1);
        for (int i = 0; i < names.size(); ++i)
            midiIn.addItem (names[i], i + 2);
    }
    const auto id = chosen.isEmpty() ? 1 : names.indexOf (chosen) + 2;
    if (midiIn.getSelectedId() != id)
        midiIn.setSelectedId (id, juce::dontSendNotification);
}

void InstrumentPanel::timerCallback() { refresh(); }

void InstrumentPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::panel);
}

void InstrumentPanel::resized()
{
    auto r = getLocalBounds().reduced (12, 10);
    title.setBounds (r.removeFromTop (24));
    r.removeFromTop (4);
    auto row = r.removeFromTop (28);
    preset.setBounds (row.removeFromLeft (row.getWidth() / 2).reduced (0, 1));
    row.removeFromLeft (10);
    midiLabel.setBounds (row.removeFromLeft (64));
    midiIn.setBounds (row.reduced (0, 1));
    r.removeFromTop (8);
    hint.setBounds (r.removeFromBottom (20));
    if (editPlugin.isVisible())
        editPlugin.setBounds (r.removeFromTop (26).removeFromLeft (130).reduced (0, 1));
    pan.setBounds (r.removeFromTop (PlayPanSlider::kHeight));
    auto names = r.removeFromBottom (20);
    const auto w = r.getWidth() / kInstrumentMacros;
    for (int i = 0; i < kInstrumentMacros; ++i)
    {
        knobs[(size_t) i].setBounds (r.removeFromLeft (w).reduced (8, 0));
        knobNames[(size_t) i].setBounds (names.removeFromLeft (w));
    }
}

void InstrumentPanel::show (Engine& engine, ProjectInfo& info, int track, juce::Component& target, std::function<void()> onEdited)
{
    auto panel = std::make_unique<InstrumentPanel> (engine, info, track);
    panel->onEdited = std::move (onEdited);
    juce::CallOutBox::launchAsynchronously (std::move (panel), target.getScreenBounds(), nullptr);
}
} // namespace lm
