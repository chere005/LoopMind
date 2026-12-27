#include "ClickRow.h"

namespace lm
{
ClickRow::ClickRow (Engine& e, bool forSong) : engine (e), song (forSong)
{
    setTitle (song ? "Multitrack click" : "Click track");
    if (song)
        setTooltip ("The click along the song. It is never in a mixdown, stems or any other export.");
    level.setRange (-60.0, 6.0, 0.1);
    level.setDoubleClickReturnValue (true, metronomeDbFromGain (0.5f));
    level.setTextValueSuffix (" dB");
    level.setPopupDisplayEnabled (true, false, nullptr);
    level.setTitle ("Click level");
    level.setTooltip ("Click level: the same one as in the mixer and the click's settings");
    level.setColour (juce::Slider::trackColourId, Palette::accent);
    level.onValueChange = [this]
    {
        Command c;
        c.type = Command::Type::SetMetronomeLevel;
        c.value = metronomeGainFromDb ((float) level.getValue());
        engine.post (c);
        if (onEdited) onEdited();
    };
    const auto toggle = [this] (juce::TextButton& b, const char* title, const char* tip, juce::Colour colour)
    {
        b.setComponentID ("compact-control");
        b.setClickingTogglesState (true);
        b.setTitle (title);
        b.setTooltip (tip);
        b.setColour (juce::TextButton::buttonOnColourId, colour.darker (0.23f));
        addAndMakeVisible (b);
    };
    toggle (solo, "Solo click", "Solo the click: the loops go silent", Palette::playing);
    toggle (mute, "Mute click", song ? "Mute the click for the song. Loops keeps its own, scene by scene."
                                     : "Mute the click in the scene that plays. A count-in still clicks.", Palette::muted);
    solo.onClick = [this]
    {
        engine.clickTrack().solo.store (solo.getToggleState());
        if (onEdited) onEdited();
    };
    mute.onClick = [this]
    {
        if (song)
            engine.setSongClickOn (! mute.getToggleState());
        else
            engine.setClickMuted (mute.getToggleState());
        if (onEdited) onEdited();
    };
    more.setTooltip ("Click track menu");
    more.setTitle ("Click track menu");
    more.onClick = [this] { showMenu(); };
    for (auto* c : std::initializer_list<juce::Component*> { &level, &solo, &mute, &more })
    {
        c->setWantsKeyboardFocus (false);
        addAndMakeVisible (c);
    }
    solo.setVisible (! song);
    more.setVisible (! song);
    refresh();
}

void ClickRow::refresh()
{
    constexpr auto quiet = juce::dontSendNotification;
    if (! level.isMouseButtonDown())
        level.setValue (metronomeDbFromGain (engine.transport().metronomeLevel.load()), quiet);
    mute.setToggleState (song ? ! engine.songClickOn() : ! engine.transport().metronomeOn.load(), quiet);
    solo.setToggleState (engine.clickTrack().solo.load(), quiet);
}

void ClickRow::paint (juce::Graphics& g)
{
    g.setColour (Palette::panel);
    g.fillRect (getLocalBounds().reduced (0, 2));
    g.setColour (mute.getToggleState() ? Palette::textQuiet : Palette::text);
    drawTrackIcon (g, TrackIcon::Click, { 20.0f, (float) (getHeight() / 2) });
    g.setFont (uiFont (Type::small, true));
    drawFitted (g, "Click", { 34, 0, 36, getHeight() }, juce::Justification::centredLeft);
}

void ClickRow::resized()
{
    auto r = getLocalBounds().withWidth (juce::jmin (headerWidth, getWidth())).reduced (6, 5);
    for (auto* b : std::initializer_list<juce::Component*> { &more, &mute, &solo })
        if (b->isVisible())
        {
            b->setBounds (r.removeFromRight (26));
            r.removeFromRight (4);
        }
    r.removeFromLeft (66);
    level.setBounds (r);
}

void ClickRow::mouseDown (const juce::MouseEvent& e)
{
    if (e.mods.isPopupMenu())
        showMenu();
}

void ClickRow::showMenu()
{
    juce::PopupMenu m;
    m.addItem (1, "Delete click track");
    m.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (song ? static_cast<juce::Component*> (this) : &more),
                     [safe = juce::Component::SafePointer<ClickRow> (this)] (int result)
    {
        if (safe != nullptr && result == 1 && safe->onDelete)
            safe->onDelete();
    });
}
} // namespace lm
