#include "StemEditor.h"
#include "LoopMindLookAndFeel.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
constexpr int kRowH = 32, kRowGap = 4, kCellGap = 12;

juce::String dbText (double db)
{
    if (db <= (double) SongLayout::kMinDb + 0.05)
        return "-inf dB";
    return (db > 0.05 ? "+" : "") + juce::String (db, 1) + " dB";
}

void styleToggle (juce::TextButton& b)
{
    b.setClickingTogglesState (true);
    b.setColour (juce::TextButton::buttonOnColourId, Palette::accent.darker (0.35f));
    b.setColour (juce::TextButton::textColourOnId, Palette::text);
}

void styleSlider (juce::Slider& s)
{
    s.setSliderStyle (juce::Slider::LinearHorizontal);
    s.setTextBoxStyle (juce::Slider::TextBoxRight, false, 66, 26);
    s.setColour (juce::Slider::trackColourId, Palette::accent);
    s.setColour (juce::Slider::textBoxTextColourId, Palette::text);
    s.setColour (juce::Slider::textBoxBackgroundColourId, Palette::panelLight);
    s.setColour (juce::Slider::textBoxOutlineColourId, Palette::line);
    s.setWantsKeyboardFocus (false);
}

void styleLabel (juce::Label& l)
{
    l.setEditable (false, true, false);
    l.setFont (monoFont (Type::body));
    l.setJustificationType (juce::Justification::centred);
    l.setColour (juce::Label::backgroundColourId, Palette::panelLight);
    l.setColour (juce::Label::outlineColourId, Palette::line);
    l.setColour (juce::Label::textColourId, Palette::text);
    l.setColour (juce::TextEditor::backgroundColourId, Palette::background);
    l.setColour (juce::TextEditor::textColourId, Palette::text);
}
} // namespace

StemEditor::StemEditor (Engine& e, ProjectInfo& p, SongModel& s) : engine (e), project (p), song (s), wave (e, s)
{
    setTitle ("Edit");
    setWantsKeyboardFocus (true);

    addAndMakeVisible (wave);
    wave.snapMode = [this] { return snapMode ? snapMode() : SongLayout::Snap::Bar; };
    wave.onLocate = [this] (int64_t at) { locate (at); };

    for (auto* b : { &prev, &next, &playItemButton, &loopItem, &zoomOut, &zoomIn, &fit, &closeButton, &reverse, &mute,
                     &normalizeButton, &reset, &split, &duplicate, &remove, &bounceButton })
    {
        b->setWantsKeyboardFocus (false);   // the space bar and Delete stay with the editor
        addAndMakeVisible (*b);
    }
    for (auto* b : { &loopItem, &reverse, &mute })
        styleToggle (*b);
    remove.setColour (juce::TextButton::textColourOffId, Palette::recording);
    bounceButton.setColour (juce::TextButton::textColourOffId, Palette::overdubbing);

    prev.setTooltip ("Previous item on this track");
    next.setTooltip ("Next item on this track");
    playItemButton.setTooltip ("Play Multitrack from the start of this item (Space stops)");
    loopItem.setTooltip ("Keep playing this item over and over");
    zoomOut.setTooltip ("Zoom out (Cmd + scroll, or pinch)");
    zoomIn.setTooltip ("Zoom in (Cmd + scroll, or pinch)");
    fit.setTooltip ("Fit the item in view");
    closeButton.setTooltip ("Hide this view (F11)");
    reverse.setTooltip ("Play the item backwards");
    mute.setTooltip ("Silence this item");
    normalizeButton.setTooltip ("Set the gain so the item's loudest sample hits -1 dBFS");
    reset.setTooltip ("Fades to 0, gain to 0 dB, reverse off");
    split.setTooltip ("Cut the item in two at the playhead (S)");
    duplicate.setTooltip ("A copy right after this item");
    remove.setTooltip ("Delete this item (Delete)");
    bounceButton.setTooltip ("Render the item (offset, repeats, reverse, fades, gain) into a new recording. One undo step.");

    prev.onClick = [this] { step (-1); };
    next.onClick = [this] { step (1); };
    playItemButton.onClick = [this]
    {
        if (engine.song().isPlaying())
            engine.song().stop();
        else
            playItem();
    };
    loopItem.onClick = [this] { setLoop (loopItem.getToggleState()); };
    zoomOut.onClick = [this] { wave.zoomBy (1.0 / 1.5); };
    zoomIn.onClick = [this] { wave.zoomBy (1.5); };
    fit.onClick = [this] { wave.fitItem(); };
    closeButton.onClick = [this] { if (onClose) onClose(); };
    reverse.onClick = [this] { const auto on = reverse.getToggleState(); editItem ([on] (SongItem& i) { i.reverse = on; }); };
    mute.onClick = [this] { const auto on = mute.getToggleState(); editItem ([on] (SongItem& i) { i.muted = on; }); };
    normalizeButton.onClick = [this] { normalize(); };
    reset.onClick = [this] { resetItem(); };
    split.onClick = [this] { splitAtPlayhead(); };
    duplicate.onClick = [this] { duplicateAfter(); };
    remove.onClick = [this] { deleteItem(); };
    bounceButton.onClick = [this] { bounce(); };

    // gain in dB (-inf at the bottom), fades in ms
    for (auto* sl : { &gain, &fadeIn, &fadeOut })
    {
        styleSlider (*sl);
        addAndMakeVisible (*sl);
        sl->onDragStart = [this] { song.beginGesture(); };
        sl->onDragEnd = [this] { song.endGesture(); };
    }
    gain.setRange ((double) SongLayout::kMinDb, (double) SongLayout::kMaxDb, 0.1);
    gain.setDoubleClickReturnValue (true, 0.0);
    gain.textFromValueFunction = [] (double v) { return dbText (v); };
    gain.valueFromTextFunction = [] (const juce::String& t)
    {
        const auto text = t.trim().toLowerCase();
        return text.startsWith ("-inf") || text.startsWith ("inf") ? (double) SongLayout::kMinDb : text.getDoubleValue();
    };
    gain.onValueChange = [this]
    {
        if (refreshing)
            return;
        const auto db = (float) gain.getValue();
        editItem ([db] (SongItem& i) { i.gain = SongLayout::dbToGain (db); });
    };
    for (auto* sl : { &fadeIn, &fadeOut })
    {
        sl->setTextValueSuffix (" ms");
        sl->setDoubleClickReturnValue (true, 0.0);
    }
    fadeIn.onValueChange = [this]
    {
        if (refreshing)
            return;
        const auto n = (int64_t) std::llround (fadeIn.getValue() * rate() / 1000.0);
        editItem ([n] (SongItem& i) { i.fadeIn = n; });
    };
    fadeOut.onValueChange = [this]
    {
        if (refreshing)
            return;
        const auto n = (int64_t) std::llround (fadeOut.getValue() * rate() / 1000.0);
        editItem ([n] (SongItem& i) { i.fadeOut = n; });
    };

    for (auto* l : { &startLabel, &lengthLabel })
    {
        styleLabel (*l);
        addAndMakeVisible (*l);
    }
    startLabel.setTooltip ("Where the item starts: bar.beat (3.2), or seconds (6.5s)");
    lengthLabel.setTooltip ("How long the item is: \"2 bars 1 beat\", \"3 beats\", the short 2.1 (bars.beats), or seconds (6.5s)");
    startLabel.onTextChange = [this]
    {
        int64_t at = 0;
        if (parseTime (startLabel.getText(), true, at))
            editItem ([at] (SongItem& i) { i.start = at; });
        refresh();
    };
    lengthLabel.onTextChange = [this]
    {
        int64_t len = 0;
        if (parseTime (lengthLabel.getText(), false, len))
            editItem ([len] (SongItem& i) { i.length = len; });
        refresh();
    };

    listener = song.addListener ([this] { songChanged(); });
    setControlsVisible (false);
    startTimerHz (30);
}

StemEditor::~StemEditor()
{
    stopTimer();
    song.removeListener (listener);
}

//==============================================================================
void StemEditor::showItem (int itemId)
{
    item = itemId;
    wave.setItem (itemId, true);
    refresh();
    grabKeyboardFocus();
}

void StemEditor::songChanged()
{
    wave.songChanged();
    refresh();
}

std::vector<int> StemEditor::trackItems() const
{
    std::vector<int> ids;
    const auto* it = song.find (item);
    if (it == nullptr)
        return ids;
    std::vector<const SongItem*> list;
    for (const auto& other : song.items())
        if (other.track == it->track)
            list.push_back (&other);
    std::stable_sort (list.begin(), list.end(), [] (const SongItem* a, const SongItem* b)
                      { return a->start != b->start ? a->start < b->start : a->id < b->id; });
    for (const auto* o : list)
        ids.push_back (o->id);
    return ids;
}

void StemEditor::step (int by)
{
    const auto ids = trackItems();
    const auto at = std::find (ids.begin(), ids.end(), item);
    if (at == ids.end())
        return;
    const auto to = (int) (at - ids.begin()) + by;
    if (to >= 0 && to < (int) ids.size())
        showItem (ids[(size_t) to]);
}

void StemEditor::setControlsVisible (bool on)
{
    for (juce::Component* c : std::initializer_list<juce::Component*> {
             &wave, &prev, &next, &playItemButton, &loopItem, &zoomOut, &zoomIn, &fit, &reverse, &mute, &normalizeButton,
             &reset, &split, &duplicate, &remove, &bounceButton, &gain, &fadeIn, &fadeOut, &startLabel, &lengthLabel })
        c->setVisible (on);
    closeButton.setVisible (true);
}

void StemEditor::refresh()
{
    const auto* it = song.find (item);
    if (it == nullptr)
    {
        if (item != -1)
            item = -1;
        wave.setItem (-1, false);
        setControlsVisible (false);
        repaint();
        return;
    }
    const bool wasVisible = wave.isVisible();
    if (! wasVisible)
        setControlsVisible (true);

    const juce::ScopedValueSetter<bool> guard (refreshing, true);
    gain.setValue ((double) SongLayout::gainToDb (it->gain), juce::dontSendNotification);
    const auto maxMs = std::max (10.0, std::floor ((double) it->length * 1000.0 / rate()));
    for (auto* s : { &fadeIn, &fadeOut })
    {
        s->setRange (0.0, maxMs, 1.0);
        s->setSkewFactorFromMidPoint (std::min (400.0, maxMs * 0.25));
    }
    fadeIn.setValue ((double) it->fadeIn * 1000.0 / rate(), juce::dontSendNotification);
    fadeOut.setValue ((double) it->fadeOut * 1000.0 / rate(), juce::dontSendNotification);
    startLabel.setText (startText (*it), juce::dontSendNotification);
    lengthLabel.setText (lengthText (*it), juce::dontSendNotification);
    reverse.setToggleState (it->reverse, juce::dontSendNotification);
    mute.setToggleState (it->muted, juce::dontSendNotification);

    const auto ids = trackItems();
    const auto at = std::find (ids.begin(), ids.end(), item);
    const auto index = (int) (at - ids.begin());
    prev.setEnabled (index > 0);
    next.setEnabled (index + 1 < (int) ids.size());
    split.setEnabled (shownPosition > it->start && shownPosition < it->end());
    if (! wasVisible)
        resized();
    repaint();
}

//==============================================================================
juce::String StemEditor::startText (const SongItem& i) const
{
    const auto [bar, beat] = SongLayout::barBeat (i.start, song.barSamples(), song.beatSamples());
    return juce::String (bar) + "." + juce::String (beat);
}

juce::String StemEditor::lengthText (const SongItem& i) const
{
    // "2 bars", "3 beats", "1 bar 2 beats" (never a decimal-looking 1.2)
    const auto bar = song.barSamples(), beat = song.beatSamples();
    const auto bars = i.length / bar, beats = (i.length % bar) / beat;
    juce::String text;
    if (bars > 0)
        text = juce::String (bars) + (bars == 1 ? " bar" : " bars");
    if (beats > 0 || bars == 0)
        text += (text.isEmpty() ? "" : " ") + juce::String (beats) + (beats == 1 ? " beat" : " beats");
    return text;
}

juce::String StemEditor::secondsText (int64_t samples) const
{
    return juce::String ((double) samples / rate(), 3) + " s";
}

bool StemEditor::parseTime (const juce::String& text, bool isStart, int64_t& out) const
{
    const auto t = text.trim().toLowerCase();
    if (t.isEmpty())
        return false;
    if (t.endsWithChar ('s'))
    {
        const auto secs = t.dropLastCharacters (1).trim().getDoubleValue();
        if (secs < 0.0 || (! isStart && secs <= 0.0))
            return false;
        out = (int64_t) std::llround (secs * rate());
        return true;
    }
    if (! isStart && t.containsAnyOf ("abeirst"))
    {
        // "1 bar 2 beats", "3 beats", "2bars": each number with the unit after it
        int64_t bars = 0, beats = 0;
        auto rest = t;
        bool any = false;
        while (rest.isNotEmpty())
        {
            rest = rest.trimStart();
            const auto digits = rest.initialSectionContainingOnly ("0123456789");
            if (digits.isEmpty())
                return false;
            rest = rest.substring (digits.length()).trimStart();
            const auto unit = rest.initialSectionNotContaining (" 0123456789");
            rest = rest.substring (unit.length());
            if (unit.startsWith ("bar"))
                bars += digits.getLargeIntValue();
            else if (unit.startsWith ("beat"))
                beats += digits.getLargeIntValue();
            else
                return false;
            any = true;
        }
        out = bars * song.barSamples() + beats * song.beatSamples();
        return any && out > 0;
    }
    const auto parts = juce::StringArray::fromTokens (t, ".:, ", "");
    if (parts.isEmpty() || parts.size() > 2 || ! parts[0].containsOnly ("0123456789") || (parts.size() == 2 && ! parts[1].containsOnly ("0123456789")))
        return false;
    const auto a = (int64_t) parts[0].getLargeIntValue();
    const auto b = parts.size() == 2 ? (int64_t) parts[1].getLargeIntValue() : (isStart ? 1 : 0);
    if (isStart)
    {
        if (a < 1 || b < 1)
            return false;
        out = (a - 1) * song.barSamples() + (b - 1) * song.beatSamples();
    }
    else
    {
        out = a * song.barSamples() + b * song.beatSamples();
        if (out <= 0)
            return false;
    }
    return true;
}

//==============================================================================
void StemEditor::editItem (const std::function<void (SongItem&)>& change)
{
    if (const auto* it = song.find (item))
    {
        auto copy = *it;
        change (copy);
        song.update (copy);
    }
}

void StemEditor::normalize()
{
    if (const auto* it = song.find (item))
    {
        const auto g = SongLayout::normalizeGain (SongLayout::playedPeak (*it), -1.0f, it->gain);
        editItem ([g] (SongItem& i) { i.gain = g; });
    }
}

void StemEditor::resetItem()
{
    editItem ([] (SongItem& i)
    {
        i.fadeIn = i.fadeOut = 0;
        i.gain = 1.0f;
        i.reverse = false;
    });
}

void StemEditor::splitAtPlayhead()
{
    if (const auto* it = song.find (item); it != nullptr && shownPosition > it->start && shownPosition < it->end())
        song.split (item, shownPosition);
}

void StemEditor::duplicateAfter()
{
    if (const auto* it = song.find (item))
        song.duplicate (item, it->end(), -1);
}

void StemEditor::deleteItem()
{
    const auto ids = trackItems();
    const auto at = std::find (ids.begin(), ids.end(), item);
    if (at == ids.end())
        return;
    const auto index = (int) (at - ids.begin());
    const auto after = index + 1 < (int) ids.size() ? ids[(size_t) index + 1] : index > 0 ? ids[(size_t) index - 1] : -1;
    song.remove (item);   // the change callback shows the empty state
    if (after > 0)
        showItem (after);
}

void StemEditor::bounce()
{
    if (const auto* it = song.find (item))
        if (auto take = SongLayout::renderItem (*it))
            song.replaceTake (item, take);
}

//==============================================================================
void StemEditor::locate (int64_t sample)
{
    sample = std::max<int64_t> (0, sample);
    engine.song().locate (sample);
    pendingLocate = sample;
    shownPosition = sample;
    wave.setPlayhead (sample, false);
    if (const auto* it = song.find (item))
        split.setEnabled (sample > it->start && sample < it->end());
}

void StemEditor::playItem()
{
    if (const auto* it = song.find (item))
    {
        locate (it->start);
        engine.song().play();
    }
}

void StemEditor::togglePlay()
{
    auto& sp = engine.song();
    if (sp.isPlaying())
        sp.stop();
    else
        sp.play();
}

void StemEditor::setLoop (bool on)
{
    // looping the last item needs the song to run on past its end
    engine.song().setStopAtEnd (on ? false : (stopAtEndWanted ? stopAtEndWanted() : true));
    if (on && ! engine.song().isPlaying())
        playItem();
}

void StemEditor::timerCallback()
{
    const auto playing = engine.song().isPlaying();
    auto pos = engine.song().position();
    if (pendingLocate >= 0)
    {
        if (playing || pos == pendingLocate)
            pendingLocate = -1;
        else
            pos = pendingLocate;   // the audio thread has not taken the locate yet
    }
    if (playing != wasPlaying)
    {
        wasPlaying = playing;
        playItemButton.setButtonText (playing ? "Stop" : "Play item");
    }
    const auto* it = song.find (item);
    if (it != nullptr && loopItem.getToggleState() && playing && pendingLocate < 0 && pos >= it->end())
    {
        locate (it->start);
        return;
    }
    if (pos == shownPosition)
        return;
    shownPosition = pos;
    wave.setPlayhead (pos, playing);
    if (it != nullptr)
        split.setEnabled (pos > it->start && pos < it->end());
}

bool StemEditor::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    if (mods.isCommandDown() || (mods.isAnyModifierKeyDown() && ! mods.isShiftDown()))
        return false;   // undo and friends belong to the main window
    if (item < 0)
        return false;
    if (code == juce::KeyPress::spaceKey) { togglePlay(); return true; }
    if (code == juce::KeyPress::deleteKey || code == juce::KeyPress::backspaceKey) { deleteItem(); return true; }
    if (code == juce::KeyPress::homeKey)
    {
        if (const auto* it = song.find (item))
            locate (it->start);
        return true;
    }
    if (code == 'S' && ! mods.isShiftDown()) { splitAtPlayhead(); return true; }
    return false;
}

//==============================================================================
void StemEditor::layoutControls (juce::Rectangle<int> area, bool measureOnly, int& rows)
{
    std::vector<Cell> cells;
    cells.push_back ({ &gain, "Gain", 40, 160, 0, 0 });
    cells.push_back ({ &fadeIn, "Fade in", 54, 100, 0, 0 });
    cells.push_back ({ &fadeOut, "Fade out", 64, 100, 0, 0 });
    cells.push_back ({ &startLabel, "Start", 40, 56, 64, 1 });
    cells.push_back ({ &lengthLabel, "Length", 52, 112, 64, 2 });
    cells.push_back ({ &reverse, {}, 0, 84, 0, 0, true });   // the toggles and actions start a row of their own
    cells.push_back ({ &mute, {}, 0, 66, 0, 0 });
    cells.push_back ({ &normalizeButton, {}, 0, 92, 0, 0 });
    cells.push_back ({ &reset, {}, 0, 66, 0, 0 });
    cells.push_back ({ &split, {}, 0, 70, 0, 0 });
    cells.push_back ({ &duplicate, {}, 0, 92, 0, 0 });
    cells.push_back ({ &remove, {}, 0, 72, 0, 0 });
    cells.push_back ({ &bounceButton, {}, 0, 108, 0, 0 });

    placed.clear();
    int x = area.getX(), y = area.getY();
    rows = 1;
    for (const auto& c : cells)
    {
        const auto w = c.captionW + c.compW + c.trailW;
        if (x > area.getX() && (c.newRow || x + w > area.getRight()))
        {
            x = area.getX();
            y += kRowH + kRowGap;
            ++rows;
        }
        if (! measureOnly)
        {
            Placed p;
            p.caption = { x, y, c.captionW, kRowH };
            p.text = c.caption;
            p.trail = { x + c.captionW + c.compW + 6, y, c.trailW - 6, kRowH };
            p.kind = c.trail;
            placed.push_back (p);
            c.comp->setBounds (x + c.captionW, y + 1, c.compW, kRowH - 2);
        }
        x += w + kCellGap;
    }
}

void StemEditor::resized()
{
    panel = getLocalBounds().reduced (6);
    auto inner = panel.reduced (12, 6);
    const bool wide = inner.getWidth() >= 880;
    const auto row = 28;

    auto row1 = inner.removeFromTop (row);
    closeButton.setBounds (row1.removeFromRight (64));
    row1.removeFromRight (10);
    const auto zoomRow = [this] (juce::Rectangle<int>& r)
    {
        fit.setBounds (r.removeFromRight (44));
        r.removeFromRight (4);
        zoomIn.setBounds (r.removeFromRight (32));
        r.removeFromRight (4);
        zoomOut.setBounds (r.removeFromRight (32));
        r.removeFromRight (14);
    };
    if (wide)
    {
        zoomRow (row1);
        loopItem.setBounds (row1.removeFromRight (92));
        row1.removeFromRight (6);
        playItemButton.setBounds (row1.removeFromRight (92));
        row1.removeFromRight (14);
    }
    next.setBounds (row1.removeFromRight (34));
    row1.removeFromRight (4);
    prev.setBounds (row1.removeFromRight (34));
    row1.removeFromRight (8);
    counterArea = row1.removeFromRight (96);
    titleArea = row1;
    if (! wide)
    {
        inner.removeFromTop (6);
        auto row2 = inner.removeFromTop (row);
        playItemButton.setBounds (row2.removeFromLeft (92));
        row2.removeFromLeft (6);
        loopItem.setBounds (row2.removeFromLeft (92));
        zoomRow (row2);
    }
    inner.removeFromTop (6);

    // the control strip along the bottom: as many rows as the width needs
    int rows = 1;
    layoutControls ({ inner.getX(), 0, inner.getWidth(), 0 }, true, rows);
    const auto stripH = rows * kRowH + (rows - 1) * kRowGap;
    stripArea = inner.removeFromBottom (stripH);
    inner.removeFromBottom (6);
    layoutControls (stripArea, false, rows);
    wave.setBounds (inner);
}

void StemEditor::paint (juce::Graphics& g)
{
    const auto r = panel.toFloat();
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (r, 10.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (r.reduced (0.5f), 10.0f, 1.0f);

    const auto* it = song.find (item);
    if (it == nullptr)
    {
        g.setColour (Palette::textDim);
        g.setFont (uiFont (Type::label, true));
        drawFitted (g, "Double-click a clip in Multitrack to edit it", panel.reduced (30, 40), juce::Justification::centred, 2);
        g.setColour (Palette::textQuiet);
        g.setFont (uiFont (Type::small, true));
        g.drawText ("TRACK", panel.getX() + 14, panel.getY() + 10, 80, 24, juce::Justification::centredLeft, false);
        return;
    }

    // title: the track's colour, the item's name, the track
    const auto c = Palette::track (it->track);
    g.setColour (c);
    g.fillRoundedRectangle ((float) titleArea.getX(), (float) titleArea.getY() + 2.0f, 6.0f, (float) titleArea.getHeight() - 4.0f, 2.0f);
    auto title = titleArea.withTrimmedLeft (16);
    const auto name = SongNames::item (project, *it);
    const auto trackLine = juce::String ("Track ") + juce::String (it->track + 1)
                           + (SongNames::songTrack (project, it->track) != name ? juce::String::fromUTF8 (" \xc2\xb7 ") + SongNames::songTrack (project, it->track) : juce::String());
    g.setFont (uiFont (Type::label, true));
    const auto nameW = std::min (title.getWidth(), juce::GlyphArrangement::getStringWidthInt (g.getCurrentFont(), name) + 10);
    g.setColour (Palette::text);
    g.drawText (name, title.removeFromLeft (nameW), juce::Justification::centredLeft, true);
    if (title.getWidth() > 40)
    {
        g.setColour (Palette::textDim);
        g.setFont (uiFont (Type::small));
        g.drawText (trackLine, title, juce::Justification::centredLeft, true);
    }
    const auto ids = trackItems();
    const auto index = (int) (std::find (ids.begin(), ids.end(), item) - ids.begin());
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::small, true));
    g.drawText ("Item " + juce::String (index + 1) + " of " + juce::String ((int) ids.size()), counterArea, juce::Justification::centredRight, false);

    // control captions and the seconds beside Start / Length
    for (const auto& p : placed)
    {
        if (p.text.isNotEmpty())
        {
            g.setColour (Palette::textDim);
            g.setFont (uiFont (Type::small, true));
            g.drawText (p.text, p.caption, juce::Justification::centredLeft, false);
        }
        if (p.kind != 0)
        {
            g.setColour (Palette::textQuiet);
            g.setFont (monoFont (Type::caption));
            g.drawText (secondsText (p.kind == 1 ? it->start : it->length), p.trail, juce::Justification::centredLeft, false);
        }
    }
}
} // namespace lm
