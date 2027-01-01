#include "KeysBoard.h"
#include "LoopMindLookAndFeel.h"
#include "../model/InstrumentTracks.h"
#include "../model/SongModel.h"
#include "../engine/VolumeLaw.h"

namespace lm
{
namespace
{
juce::String trackLabel (const ProjectInfo& project, int t)
{
    const auto& name = project.trackNames[(size_t) t];
    return name.isNotEmpty() ? name : "Track " + juce::String (t + 1);
}

juce::String noteName (int note)
{
    return juce::MidiMessage::getMidiNoteName (note, true, true, 3);
}

int findPadsTrack (const Engine& engine)
{
    const auto n = engine.transport().numTracks.load();
    const auto sel = engine.transport().selectedTrack.load();
    if (auto* inst = engine.getTrackInstrument (sel); inst != nullptr && inst->isPads())
        return sel;
    for (int t = 0; t < n; ++t)
        if (auto* inst = engine.getTrackInstrument (t); inst != nullptr && inst->isPads())
            return t;
    return -1;
}

juce::Rectangle<float> rel (juce::Rectangle<float> r, float x, float y, float w, float h)
{
    return { r.getX() + x * r.getWidth(), r.getY() + y * r.getHeight(), w * r.getWidth(), h * r.getHeight() };
}

/** Lay `count` cells out in `rows` rows across `area`. */
juce::Rectangle<float> cell (juce::Rectangle<float> area, int index, int count, int rows)
{
    rows = std::max (1, rows);
    const auto cols = std::max (1, (count + rows - 1) / rows);
    const auto w = area.getWidth() / (float) cols, h = area.getHeight() / (float) rows;
    return { area.getX() + w * (float) (index % cols), area.getY() + h * (float) (index / cols), w, h };
}

/** How many lines `text` takes wrapped to `width` (whole words only); 0 when a word is wider than the width. */
int wrappedLines (const juce::Font& font, const juce::String& text, float width)
{
    int lines = 1;
    float used = 0.0f;
    const auto space = juce::GlyphArrangement::getStringWidth (font, " ");
    for (const auto& word : juce::StringArray::fromTokens (text, " ", ""))
    {
        const auto w = juce::GlyphArrangement::getStringWidth (font, word);
        if (w > width)
            return 0;
        if (used > 0.0f && used + space + w > width)
        {
            ++lines;
            used = w;
        }
        else
            used += (used > 0.0f ? space : 0.0f) + w;
    }
    return lines;
}

/** The short on-control label of what a control does now: several spellings, longest first (the first that
    fits the control is drawn, so it always fits), tinted with the track's colour when it names a track. */
struct ShortLabel
{
    juce::StringArray options;
    juce::Colour colour;
    bool tinted = false;
};

ShortLabel shortLabelFor (const Engine& engine, const KeyControlConfig& cfg)
{
    ShortLabel s;
    const auto track = [&s] (int t)
    {
        s.options.add ("T" + juce::String (t + 1));
        s.options.add (juce::String (t + 1));   // a narrow control: the number alone, in the track's colour
        s.colour = Palette::track (std::clamp (t, 0, kMaxTracks - 1));
        s.tinted = true;
    };
    switch (cfg.target)
    {
        case KeyTarget::None:                s.options.add ("-"); break;
        case KeyTarget::TrackVolume:         track (cfg.param); break;
        case KeyTarget::MasterVolume:        s.options = { "Master", "Mst" }; break;
        case KeyTarget::InputMonitor:        s.options = { "Mon" }; break;
        case KeyTarget::SelectedTrackVolume: s.options = { "Sel vol", "Sel" }; break;
        case KeyTarget::SelectedTrackPan:    s.options = { "Pan" }; break;
        case KeyTarget::PadBankNext:
        case KeyTarget::PadBankPrev:         s.options = { "Bank", "Bnk" }; break;
        case KeyTarget::TrackSelect:         s.options = { "Track", "Trk" }; break;
        case KeyTarget::Action:
        {
            const auto a = cfg.param;
            const auto arrowUp = juce::String::fromUTF8 ("\xe2\x96\xb6");     // play triangle
            const auto square = juce::String::fromUTF8 ("\xe2\x96\xa0");      // stop square
            if (a >= (int) Action::CycleTrack1 && a < (int) Action::CycleTrack1 + kNumDirectCycleTracks)
                track (a - (int) Action::CycleTrack1);
            else if (a == (int) Action::PlayStopAll) s.options = { "Play/Stop", "Play", arrowUp };
            else if (a == (int) Action::StopAll)     s.options = { "Stop", square };
            else if (a == (int) Action::Cycle)       s.options = { "Rec", "R" };
            else if (a == (int) Action::NextTrackOrNew) s.options = { "Next trk", "Next", "Trk+" };
            else if (a >= 0 && a < (int) Action::Count)
            {
                const juce::String name (actionName ((Action) a));
                s.options = { name.upToFirstOccurrenceOf (" ", false, false), name.substring (0, 3) };
            }
            else s.options.add ("-");
            break;
        }
        case KeyTarget::Macro:
        {
            const auto* inst = engine.getTrackInstrument (engine.keyboardHub().getFocusTrack());
            juce::String name = engine.vocoderKeysTrack() >= 0 ? juce::String (vocoderKnobName (cfg.param))
                              : inst != nullptr && cfg.param >= 0 && cfg.param < kInstrumentMacros ? juce::String (inst->macroName (cfg.param)) : juce::String();
            if (name.isEmpty() || name == "-")
                s.options.add ("M" + juce::String (cfg.param + 1));
            else
            {
                s.options.add (name);
                s.options.add (name.upToFirstOccurrenceOf (" ", false, false));
                s.options.add (name.substring (0, 4));
            }
            break;
        }
        case KeyTarget::Count: s.options.add ("-"); break;
    }
    return s;
}

/** The first spelling that fits `width` whole; else the last one cut by characters (never dots). */
juce::String fitLabel (const juce::Font& font, const ShortLabel& label, float width)
{
    for (const auto& o : label.options)
        if (o.isNotEmpty() && juce::GlyphArrangement::getStringWidth (font, o) <= width)
            return o;
    auto text = label.options.isEmpty() ? juce::String() : label.options[label.options.size() - 1];
    while (text.length() > 1 && juce::GlyphArrangement::getStringWidth (font, text) > width)
        text = text.dropLastCharacters (1);
    return text;
}

/** "-6 dB" for a volume fader position, "50%" otherwise; empty when the target has no value. */
juce::String valueText (const KeyControlConfig& cfg, float position, bool shortForm)
{
    if (position < 0.0f)
        return {};
    if (cfg.target == KeyTarget::TrackVolume || cfg.target == KeyTarget::MasterVolume || cfg.target == KeyTarget::SelectedTrackVolume)
    {
        const auto gain = VolumeLaw::faderToGain (position);
        if (gain <= 1.0e-4f)
            return juce::String::fromUTF8 ("\xe2\x88\x92\xe2\x88\x9e");
        const auto db = juce::roundToInt (juce::Decibels::gainToDecibels (gain, -200.0f));
        const auto num = (db > 0 ? "+" : "") + juce::String (db);
        return shortForm ? num : num + " dB";
    }
    return juce::String (juce::roundToInt (position * 100.0f)) + "%";
}

/** The caption classes (0 knobs, 1 faders, 2 buttons under the faders, 3 buttons): each shows all together
    or not at all, never some faders' captions and not others'. */
int captionClass (const KeyLayoutControl& c)
{
    if (c.underFaders) return 2;
    switch (c.kind)
    {
        case KeyControlKind::Fader:   return 1;
        case KeyControlKind::Button:  return 3;
        default:                      return 0;
    }
}
} // namespace

juce::String describeKeyControl (const Engine& engine, const ProjectInfo& project, int control, int profile)
{
    const auto& hub = engine.keyboardHub();
    const auto k = hub.getControl (control, profile);
    switch (k.target)
    {
        case KeyTarget::None:                return "-";
        case KeyTarget::TrackVolume:         return trackLabel (project, k.param) + " vol";
        case KeyTarget::MasterVolume:        return "Master";
        case KeyTarget::InputMonitor:        return "Input monitor";
        case KeyTarget::SelectedTrackVolume: return "Selected vol";
        case KeyTarget::SelectedTrackPan:    return "Pan";
        case KeyTarget::PadBankNext:         return hub.layoutOf (profile).controls[(size_t) control].kind == KeyControlKind::Encoder
                                                     ? "Pad sounds" : "Pad sounds +";
        case KeyTarget::PadBankPrev:         return "Pad sounds -";
        case KeyTarget::TrackSelect:         return "Select track";
        case KeyTarget::Action:              return k.param < (int) Action::Count ? actionName ((Action) k.param) : "-";
        case KeyTarget::Macro:
        {
            if (engine.vocoderKeysTrack() >= 0 && k.param < VocoderKnob::Count)
                return vocoderKnobName (k.param);
            const auto focus = hub.getFocusTrack();
            if (auto* inst = engine.getTrackInstrument (focus); inst != nullptr && k.param < kInstrumentMacros)
                return inst->macroName (k.param);
            return "Macro " + juce::String (k.param + 1);
        }
        case KeyTarget::Count: break;
    }
    return "-";
}

//==============================================================================
KeysDiagram::KeysDiagram (Engine& e, ProjectInfo& p) : engine (e), project (p)
{
    setOpaque (false);
}

void KeysDiagram::setProfile (int p)
{
    if (p == profile)
        return;
    profile = p;
    const auto& hub = engine.keyboardHub();
    for (int i = 0; i < kMaxPads; ++i) lastPadHits[(size_t) i] = hub.getPadHits (i, profile);
    for (int c = 0; c < kMaxKeyControls; ++c) lastControlHits[(size_t) c] = hub.getControlHits (c, profile);
    lastNoteHits = hub.getNoteHits (profile);
    padBankShown = 0;
    layout();
    repaint();
}

void KeysDiagram::visibilityChanged()
{
    if (isShowing()) startTimerHz (20);
    else stopTimer();
}

void KeysDiagram::timerCallback()
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    const auto& hub = engine.keyboardHub();
    if (hub.getLayout (profile) != shownLayout)
        layout();
    const auto perBank = std::max (1, hub.layoutOf (profile).padsPerBank);
    for (int p = 0; p < kMaxPads; ++p)
        if (const auto hits = hub.getPadHits (p, profile); hits != lastPadHits[(size_t) p])
        {
            lastPadHits[(size_t) p] = hits;
            padFlash[(size_t) p] = now + 180.0;
            padBankShown = p / perBank;
        }
    for (int c = 0; c < kMaxKeyControls; ++c)
        if (const auto hits = hub.getControlHits (c, profile); hits != lastControlHits[(size_t) c])
        {
            lastControlHits[(size_t) c] = hits;
            controlFlash[(size_t) c] = now + 250.0;
        }
    if (const auto hits = hub.getNoteHits (profile); hits != lastNoteHits)
    {
        lastNoteHits = hits;
        noteFlash = now + 300.0;
    }
    repaint();
}

void KeysDiagram::resized() { layout(); }

void KeysDiagram::setSongNotes (bool toSong)
{
    if (songNotes == toSong)
        return;
    songNotes = toSong;
    layout();
    repaint();
}

/** Width over height of the drawing. */
static float diagramAspect (KeyboardStyle style) noexcept { return style == KeyboardStyle::MiniLab ? 2.2f : 2.5f; }

float KeysDiagram::aspect() const { return diagramAspect (engine.keyboardHub().layoutOf (profile).style); }

void KeysDiagram::layout()
{
    const auto& l = engine.keyboardHub().layoutOf (profile);
    shownLayout = engine.keyboardHub().getLayout (profile);
    auto r = getLocalBounds().toFloat().reduced (4.0f);
    if (songNotes)
    {
        body = r;
        stripArea = r.removeFromLeft (42.0f);
        keyArea = r;
        controlRects = {};
        padArea = {};
        return;
    }
    const auto aspect = diagramAspect (l.style);
    const bool keyStep = l.style == KeyboardStyle::KeyStep37 || l.style == KeyboardStyle::KeyStep;
    if (r.getWidth() / std::max (1.0f, r.getHeight()) > aspect)
        r = r.withSizeKeepingCentre (r.getHeight() * aspect, r.getHeight());
    else
        r = r.withSizeKeepingCentre (r.getWidth(), r.getWidth() / aspect);
    body = r;

    juce::Rectangle<float> faders, knobs, buttons, encoders;
    int buttonRows = 1;
    if (l.style == KeyboardStyle::MiniLab)
    {
        // a small screen with the main encoder on the left, eight encoders over two rows of
        // four pads, four faders, then the Shift + pad transport
        displayArea = rel (body, 0.03f, 0.06f, 0.17f, 0.20f);
        encoders = rel (body, 0.03f, 0.29f, 0.17f, 0.27f);
        knobs = rel (body, 0.22f, 0.04f, 0.38f, 0.32f);
        padArea = rel (body, 0.22f, 0.37f, 0.34f, 0.20f);
        faders = rel (body, 0.62f, 0.04f, 0.20f, 0.32f);
        buttons = rel (body, 0.84f, 0.04f, 0.14f, 0.53f);
        buttonRows = 5;   // Main click, Loop, Stop, Play, Rec
    }
    else if (l.style == KeyboardStyle::KeyStep37)
    {
        // the bank chart: 4 rows (banks A-D, as the unit's MIDI CC button steps them) of 4 knobs
        displayArea = {};
        padArea = {};
        knobs = rel (body, 0.09f, 0.115f, 0.89f, 0.45f);
    }
    else if (l.style == KeyboardStyle::KeyStep)
    {
        // no knobs: the Record / Play / Stop / Hold buttons on the right, the explanation on the left
        displayArea = rel (body, 0.025f, 0.07f, 0.50f, 0.47f);
        padArea = {};
        buttons = rel (body, 0.56f, 0.08f, 0.42f, 0.47f);
        buttonRows = 2;
    }
    else
    {
        // as on the Oxygen: faders over their buttons, knobs over the transport, pads
        displayArea = {};
        faders = rel (body, 0.025f, 0.05f, 0.36f, 0.50f);
        knobs = rel (body, 0.405f, 0.07f, 0.27f, 0.32f);
        buttons = rel (body, 0.405f, 0.42f, 0.27f, 0.13f);
        encoders = rel (body, 0.405f, 0.42f, 0.10f, 0.13f);
        padArea = rel (body, 0.695f, 0.05f, 0.28f, 0.50f);
    }

    // buttons under the faders (the Oxygen MKV's fader buttons) take a row of their own
    int faderButtons = 0, faderButtonsSeen = 0;
    for (int c = 0; c < l.numControls; ++c)
        faderButtons += l.controls[(size_t) c].underFaders ? 1 : 0;
    juce::Rectangle<float> faderButtonRow;
    if (faderButtons > 0)
        faderButtonRow = faders.removeFromBottom (faders.getHeight() * 0.22f);

    int counts[4] {}, seen[4] {};
    for (int c = 0; c < l.numControls; ++c)
        if (! l.controls[(size_t) c].underFaders)
            ++counts[(int) l.controls[(size_t) c].kind];
    controlRects = {};
    for (int c = 0; c < l.numControls; ++c)
    {
        if (l.controls[(size_t) c].underFaders)
        {
            controlRects[(size_t) c] = cell (faderButtonRow, faderButtonsSeen++, faderButtons, 1).reduced (2.0f, 0.0f);
            continue;
        }
        const auto kind = (int) l.controls[(size_t) c].kind;
        const auto i = seen[kind]++;
        switch (l.controls[(size_t) c].kind)
        {
            case KeyControlKind::Fader:   controlRects[(size_t) c] = cell (faders, i, counts[kind], 1).reduced (2.0f, 0.0f); break;
            case KeyControlKind::Knob:    controlRects[(size_t) c] = cell (knobs, i, counts[kind], l.style == KeyboardStyle::KeyStep37 ? 4 : (counts[kind] > 4 ? 2 : 1)).reduced (l.style == KeyboardStyle::KeyStep37 ? 2.0f : 3.0f); break;
            case KeyControlKind::Button:  controlRects[(size_t) c] = cell (buttons, i, counts[kind], buttonRows).reduced (2.0f); break;
            case KeyControlKind::Encoder: controlRects[(size_t) c] = cell (encoders, i, counts[kind], 1).reduced (3.0f); break;
        }
    }

    const auto shownPads = l.hasPads() ? std::clamp (l.padsPerBank, 1, 8) : 0;
    padRects = {};
    (void) keyStep;
    const auto padGrid = padArea.withTrimmedTop (padArea.getHeight() * (l.style == KeyboardStyle::MiniLab ? 0.0f : 0.16f));
    for (int p = 0; p < shownPads; ++p)
    {
        {
            const auto cols = (shownPads + 1) / 2;
            // pads 1-4 on the bottom row and 5-8 on top, or the other way round, as on the hardware
            const auto col = p % cols, row = p / cols;
            const bool top = l.padsTopRowFirst ? row == 0 : row != 0;
            padRects[(size_t) p] = rel (padGrid, (float) col / (float) cols, top ? 0.0f : 0.5f, 1.0f / (float) cols, 0.48f).reduced (4.0f);
        }
    }
    stripArea = rel (body, 0.025f, 0.64f, 0.06f, 0.33f);
    keyArea = rel (body, 0.095f, 0.64f, 0.88f, 0.33f);
}

/** `text` centred in `area` when it fits whole at the current font; nothing otherwise (never cut to dots). */
void drawNameIfFits (juce::Graphics& g, const juce::String& text, juce::Rectangle<float> area, juce::Justification just = juce::Justification::centred)
{
    if (juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), text) <= area.getWidth())
        g.drawText (text, area.toNearestInt(), just, false);
}

/** A knob's diameter: what the cell leaves after two lines of caption (never more than the cell is wide). */
float knobSize (juce::Rectangle<float> cell, const juce::Font& captionFont)
{
    return std::min (cell.getWidth(), std::max (cell.getHeight() * 0.4f, cell.getHeight() - 2.0f * captionFont.getHeight() - 2.0f));
}

KeysDiagram::Caption KeysDiagram::captionOf (int c, float unit) const
{
    const auto& lc = engine.keyboardHub().layoutOf (profile).controls[(size_t) c];
    const auto r = controlRects[(size_t) c];
    const auto font = [unit] (float size) { return uiFont (std::max (Type::minimumUi, size * unit), true); };
    if (lc.kind == KeyControlKind::Knob || lc.kind == KeyControlKind::Encoder)
    {
        const auto size = knobSize (r, font (Type::caption));
        return { r.withTop (r.getY() + size + 2.0f), font (Type::caption), 2 };
    }
    if (lc.kind == KeyControlKind::Button)
        return { r.withTop (r.getY() + r.getHeight() * 0.45f + 2.0f), font (Type::caption), 2 };
    return { r.withTop (r.getBottom() - r.getHeight() * 0.22f), font (Type::caption), 3 };
}

void KeysDiagram::planCaptions (float unit)
{
    // a class of controls (knobs, faders, buttons) shows its captions only when all of them fit whole at a readable
    // size, never cut to fragments; otherwise the names stay and the captions are in the tooltip and the menu
    const auto& l = engine.keyboardHub().layoutOf (profile);
    captionShown.fill (true);
    for (int c = 0; c < l.numControls && l.style != KeyboardStyle::KeyStep37; ++c)
    {
        const auto cap = captionOf (c, unit);
        const auto text = describeKeyControl (engine, project, c, profile);
        const auto lines = wrappedLines (cap.font, text, cap.area.getWidth() * 0.96f);
        const bool fits = lines > 0 && lines <= cap.maxLines && (float) lines * cap.font.getHeight() <= cap.area.getHeight() + 1.0f;   // a word wider than the cell: 0 lines
        if (! fits)
            captionShown[(size_t) captionClass (l.controls[(size_t) c])] = false;
    }
}

juce::String KeysDiagram::getTooltip()
{
    const auto p = getMouseXYRelative().toFloat();
    const auto& l = engine.keyboardHub().layoutOf (profile);
    for (int c = 0; c < l.numControls; ++c)
        if (controlRects[(size_t) c].contains (p))
        {
            const auto cfg = engine.keyboardHub().getControl (c, profile);
            const bool undo = l.controls[(size_t) c].kind == KeyControlKind::Button && cfg.target == KeyTarget::Action
                           && cfg.param >= (int) Action::CycleTrack1 && cfg.param <= (int) Action::CycleTrack8
                           && ! l.controls[(size_t) c].tapHold && cfg.binding.type != KeyBinding::Mmc;
            return juce::String (l.controls[(size_t) c].name) + ": " + describeKeyControl (engine, project, c, profile)
                   + (undo ? " (hold 600 ms to undo, click to change)" : " (click to change)");
        }
    if (padArea.contains (p))
        return "Pads: click for the pad sounds, learn and mapping";
    return {};
}

void KeysDiagram::paintControl (juce::Graphics& g, int c, double now, float unit)
{
    const auto& hub = engine.keyboardHub();
    const auto& lc = hub.layoutOf (profile).controls[(size_t) c];
    const auto r = controlRects[(size_t) c];
    const bool lit = now < controlFlash[(size_t) c];
    const auto value = hub.getControlValue (c, profile);
    // what the control's target is set to now (the sound's value), and where the hardware is: the
    // arc / fill shows the target; a tick marks the hardware while it differs (pickup pending)
    const auto cfg = hub.getControl (c, profile);
    const auto targetValue = lc.kind == KeyControlKind::Encoder ? -1.0f : engine.getKeyTargetValue (cfg.target, cfg.param);
    const float hardware = value >= 0 ? (float) value / 127.0f : -1.0f;
    const float shown = targetValue >= 0.0f ? targetValue : hardware;
    const bool pickupPending = targetValue >= 0.0f && hardware >= 0.0f && std::abs (targetValue - hardware) > 0.02f;
    const auto label = describeKeyControl (engine, project, c, profile);
    const auto bound = hub.getControl (c, profile).binding.type != KeyBinding::None;
    auto font = [unit] (float size, bool strong = false) { return uiFont (std::max (Type::minimumUi, size * unit), strong); };
    const auto caption = captionOf (c, unit);
    const bool showCaption = captionShown[(size_t) captionClass (lc)];
    const auto drawCaption = [&]
    {
        if (! showCaption)
            return;
        g.setColour (bound ? Palette::text : Palette::textQuiet);
        g.setFont (caption.font);
        const auto lines = std::min (caption.maxLines, (int) (caption.area.getHeight() / caption.font.getHeight()));
        if (lines >= 1)
            drawFitted (g, label, caption.area.toNearestInt(), juce::Justification::centredTop, lines);
    };

    if (hub.layoutOf (profile).style == KeyboardStyle::KeyStep37)
    {
        // a bank-chart cell: a small knob (the target's level, the hardware tick while a pickup is pending),
        // what the knob does, and its name
        const auto size = std::min (r.getHeight() - 6.0f, r.getWidth() * 0.3f);
        const auto knob = juce::Rectangle<float> (size, size).withCentre ({ r.getX() + 4.0f + size * 0.5f, r.getCentreY() });
        g.setColour (Palette::panelLight);
        g.fillRoundedRectangle (r, 5.0f * unit);
        g.setColour (lit ? Palette::selected : Palette::line);
        g.drawRoundedRectangle (r, 5.0f * unit, lit ? 2.0f : 1.0f);
        g.setColour (Palette::background);
        g.fillEllipse (knob);
        const auto pi = juce::MathConstants<float>::pi;
        if (shown >= 0.0f)
        {
            juce::Path arc;
            arc.addCentredArc (knob.getCentreX(), knob.getCentreY(), size * 0.42f, size * 0.42f, 0.0f,
                               -pi * 0.75f, -pi * 0.75f + shown * pi * 1.5f, true);
            g.setColour (Palette::accent);
            g.strokePath (arc, juce::PathStrokeType (3.0f * unit));
            if (pickupPending)
            {
                const auto angle = -pi * 0.75f + hardware * pi * 1.5f;
                g.setColour (Palette::overdubbing);
                g.drawLine ({ knob.getCentre().getPointOnCircumference (size * 0.33f, angle),
                              knob.getCentre().getPointOnCircumference (size * 0.5f, angle) }, 2.0f * unit);
            }
        }
        const auto text = r.withTrimmedLeft (size + 10.0f).withTrimmedRight (3.0f);
        const auto nameFont = font (Type::caption);
        g.setFont (font (Type::small, true));
        const auto shortLabel = shortLabelFor (engine, cfg);
        g.setColour (bound ? (shortLabel.tinted ? shortLabel.colour : Palette::text) : Palette::textDim);
        drawFitted (g, label, text.withHeight (text.getHeight() * 0.55f).toNearestInt(), juce::Justification::bottomLeft, 1);
        g.setFont (nameFont);
        g.setColour (Palette::textQuiet);
        const auto numbers = bound ? juce::String (lc.name) + "  CC " + juce::String ((int) cfg.binding.number) : juce::String (lc.name) + "  (no CC)";
        drawFitted (g, numbers, text.withTrimmedTop (text.getHeight() * 0.58f).toNearestInt(), juce::Justification::topLeft, 1);
    }
    else if (lc.kind == KeyControlKind::Knob || lc.kind == KeyControlKind::Encoder)
    {
        const auto size = knobSize (r, font (Type::caption, true));
        const auto knob = juce::Rectangle<float> (size, size).withCentre ({ r.getCentreX(), r.getY() + size * 0.5f + 2.0f });
        g.setColour (Palette::panelLight);
        g.fillEllipse (knob);
        g.setColour (lit ? Palette::selected : Palette::line);
        g.drawEllipse (knob, 1.5f);
        const auto pi = juce::MathConstants<float>::pi;
        if (lc.kind == KeyControlKind::Encoder)
        {
            // endless: a dot that turns with every step
            const auto angle = (float) hub.getControlHits (c, profile) * 0.35f;
            const auto dot = knob.getCentre().getPointOnCircumference (size * 0.36f, angle);
            g.setColour (Palette::accent);
            g.fillEllipse (juce::Rectangle<float> (5.0f * unit, 5.0f * unit).withCentre (dot));
        }
        else if (shown >= 0.0f)
        {
            juce::Path arc;
            arc.addCentredArc (knob.getCentreX(), knob.getCentreY(), size * 0.42f, size * 0.42f, 0.0f,
                               -pi * 0.75f, -pi * 0.75f + shown * pi * 1.5f, true);
            g.setColour (Palette::accent);
            g.strokePath (arc, juce::PathStrokeType (3.0f * unit));
            if (pickupPending)
            {
                // the hardware knob is elsewhere: a tick on the rim at its position
                const auto angle = -pi * 0.75f + hardware * pi * 1.5f;   // from 12 o'clock, like the arc
                g.setColour (Palette::overdubbing);
                g.drawLine ({ knob.getCentre().getPointOnCircumference (size * 0.33f, angle),
                              knob.getCentre().getPointOnCircumference (size * 0.5f, angle) }, 2.0f * unit);
            }
        }
        g.setColour (Palette::textDim);
        g.setFont (font (Type::caption));
        drawNameIfFits (g, juce::String (lc.name), knob.reduced (1.0f));
        if (! showCaption)
        {
            // the long caption does not fit: what the knob does, short, in its place (spellings that fit whole)
            const auto labelFont = font (Type::caption, true);
            const auto label = shortLabelFor (engine, cfg);
            g.setColour (bound ? (label.tinted ? label.colour : Palette::text) : Palette::textDim);
            g.setFont (labelFont);
            g.drawText (fitLabel (labelFont, label, r.getWidth() + 2.0f), r.withTop (r.getY() + size + 2.0f).expanded (1.0f, 0.0f).toNearestInt(),
                        juce::Justification::centredTop, false);
        }
        drawCaption();
    }
    else if (lc.kind == KeyControlKind::Button)
    {
        const auto button = r.withHeight (r.getHeight() * 0.45f);
        g.setColour (lit ? Palette::accent : Palette::panelLight);
        g.fillRoundedRectangle (button, 4.0f * unit);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (button, 4.0f * unit, 1.0f);
        {
            const auto labelFont = font (Type::caption, true);
            const auto label = shortLabelFor (engine, cfg);
            g.setColour (lit ? Palette::background : (label.tinted ? label.colour : (bound ? Palette::text : Palette::textDim)));
            g.setFont (labelFont);
            g.drawText (fitLabel (labelFont, label, button.getWidth() - 3.0f), button.toNearestInt(), juce::Justification::centred, false);
        }
        drawCaption();
    }
    else
    {
        const auto labelFont = uiFont (std::max (Type::minimumUi, Type::caption * unit), true);
        const auto lineHeight = labelFont.getHeight() + 1.0f;
        const auto label = shortLabelFor (engine, cfg);
        const auto levelColour = label.tinted ? label.colour : Palette::accent;
        const auto captionHeight = showCaption ? r.getHeight() * 0.22f : 0.0f;
        const auto text = valueText (cfg, targetValue, false);
        // the value as text under the slot when the slot stays tall enough and the text fits the cell
        const auto slotRoom = r.getHeight() - lineHeight - captionHeight - 6.0f;
        const auto valueShown = text.isNotEmpty() && slotRoom - lineHeight > 36.0f * unit;
        const auto slot = r.withTrimmedTop (lineHeight + 2.0f).withTrimmedBottom (captionHeight + 2.0f + (valueShown ? lineHeight : 0.0f));
        const auto slotWidth = std::clamp (r.getWidth() * 0.42f, 7.0f, 18.0f * unit);
        const auto track = slot.withSizeKeepingCentre (slotWidth, slot.getHeight());
        g.setColour (Palette::background);
        g.fillRoundedRectangle (track, 3.0f);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (track, 3.0f, 1.0f);
        const bool hasLevel = shown >= 0.0f;
        const auto v = hasLevel ? shown : 0.5f;
        const auto capY = slot.getBottom() - v * slot.getHeight();
        if (hasLevel && v > 0.0f)
        {
            g.setColour (levelColour.withAlpha (0.85f));
            g.fillRoundedRectangle (track.withTop (std::min (capY, track.getBottom() - 2.0f)).reduced (1.5f, 0.0f).withBottom (track.getBottom() - 1.0f), 2.0f);
        }
        const auto capSize = juce::Rectangle<float> (std::min (r.getWidth() * 0.92f, 32.0f * unit), std::max (6.0f, 10.0f * unit));
        const auto cap = capSize.withCentre ({ slot.getCentreX(), std::clamp (capY, slot.getY() + capSize.getHeight() * 0.5f, slot.getBottom() - capSize.getHeight() * 0.5f) });
        g.setColour (hasLevel ? levelColour : Palette::line);
        g.fillRoundedRectangle (cap, 2.5f);
        g.setColour (lit ? Palette::selected : Palette::text.withAlpha (hasLevel ? 0.9f : 0.4f));
        g.drawRoundedRectangle (cap, 2.5f, lit ? 2.0f : 1.0f);
        if (pickupPending)
        {
            // the hardware fader is elsewhere: a tick across the slot at its position
            const auto tickY = slot.getBottom() - hardware * slot.getHeight();
            g.setColour (Palette::overdubbing);
            g.fillRect (juce::Rectangle<float> (std::min (r.getWidth(), 36.0f * unit), 2.0f * unit)
                            .withCentre ({ slot.getCentreX(), tickY }));
        }
        g.setFont (labelFont);
        g.setColour (label.tinted ? label.colour : (bound ? Palette::text : Palette::textDim));
        g.drawText (fitLabel (labelFont, label, r.getWidth() + 2.0f), r.withHeight (lineHeight).expanded (1.0f, 0.0f).toNearestInt(),
                    juce::Justification::centred, false);
        if (valueShown)
        {
            const auto valueFont = uiFont (std::max (Type::minimumUi, Type::caption * unit));
            g.setFont (valueFont);
            g.setColour (Palette::textDim);
            const auto fitted = juce::GlyphArrangement::getStringWidth (valueFont, text) <= r.getWidth() + 2.0f ? text : valueText (cfg, targetValue, true);
            if (juce::GlyphArrangement::getStringWidth (valueFont, fitted) <= r.getWidth() + 2.0f)
                g.drawText (fitted, juce::Rectangle<float> (r.getX() - 1.0f, slot.getBottom() + 1.0f, r.getWidth() + 2.0f, lineHeight).toNearestInt(),
                            juce::Justification::centred, false);
        }
        drawCaption();
    }
    if (c == hub.getControlLearn (profile) || c == hub.getMapLearnControl (profile))
    {
        g.setColour (Palette::overdubbing.withAlpha (0.5f + 0.5f * std::sin ((float) now * 0.01f)));
        g.drawRoundedRectangle (r.expanded (2.0f), 5.0f, 2.5f);
    }
}

void KeysDiagram::paintKeyboard (juce::Graphics& g, double now, float unit)
{
    const auto& hub = engine.keyboardHub();
    const auto& l = hub.layoutOf (profile);
    const auto focus = hub.getFocusTrack();
    if (! songNotes)
    {
        const auto* keysInstrument = focus >= 0 ? engine.getTrackInstrument (focus) : nullptr;
        g.setColour (Palette::text);
        g.setFont (uiFont (std::max (Type::minimumUi, Type::body * unit), true));
        const auto vocoder = engine.vocoderKeysTrack();
        const auto title = vocoder >= 0
                               ? "KEYS PLAY: " + trackLabel (project, vocoder) + "  -  "
                                     + InstrumentTracks::soundName (InstrumentTracks::vocoderChoice (engine, project, vocoder)) + " (sing)"
                         : keysInstrument != nullptr
                               ? "KEYS PLAY: " + trackLabel (project, focus) + "  -  " + juce::String::fromUTF8 (keysInstrument->displayName())
                               : juce::String ("KEYS: no instrument track (a track's input: Instrument, or right-click it: Make this an instrument track)");
        if (l.style == KeyboardStyle::MiniLab)
            drawFitted (g, title, rel (body, 0.62f, 0.575f, 0.36f, 0.06f).toNearestInt(), juce::Justification::centredRight, 1);
        else
            drawFitted (g, title, rel (body, 0.025f, 0.575f, 0.95f, 0.06f).toNearestInt(), juce::Justification::centredLeft, 1);
    }

    // pitch / mod: wheels or touch strips
    const auto bend = (float) hub.getPitchBend (profile) / 16383.0f;
    const auto mod = (float) hub.getModWheel (profile) / 127.0f;
    for (int i = 0; i < 2; ++i)
    {
        const auto strip = rel (stripArea, (float) i * 0.5f, 0.0f, 0.5f, 1.0f).reduced (3.0f * unit, 0.0f);
        g.setColour (Palette::background);
        g.fillRoundedRectangle (strip, 3.0f * unit);
        const auto v = i == 0 ? bend : mod;
        g.setColour (i == 0 ? Palette::accent : Palette::playing);
        const auto y = strip.getBottom() - v * strip.getHeight();
        g.fillRect (strip.withTop (y - 2.0f * unit).withHeight (4.0f * unit));
        g.setColour (Palette::textQuiet);
        const auto stripFont = uiFont (std::max (Type::minimumUi, Type::caption * unit));
        g.setFont (stripFont);
        const juce::String full = i == 0 ? "Pitch" : "Mod";
        g.drawText (juce::GlyphArrangement::getStringWidth (stripFont, full) <= strip.getWidth() * 1.25f ? full : full.substring (0, 1),
                    strip.expanded (4.0f, 0.0f).withTop (strip.getBottom() - stripFont.getHeight() - 2.0f).toNearestInt(),
                    juce::Justification::centred, false);
    }

    const auto firstNote = l.lowestNote, numKeys = std::clamp (l.keys, 12, 88);
    const auto lastNote = hub.getLastNote (profile);
    const bool noteLit = now < noteFlash;
    auto shownNote = lastNote;   // a note outside the drawn range (octave buttons) lights its pitch class
    while (shownNote >= 0 && shownNote < firstNote) shownNote += 12;
    while (shownNote >= firstNote + numKeys) shownNote -= 12;
    const auto isBlack = [] (int n) { const auto pc = n % 12; return pc == 1 || pc == 3 || pc == 6 || pc == 8 || pc == 10; };
    int numWhite = 0;
    for (int n = firstNote; n < firstNote + numKeys; ++n)
        numWhite += isBlack (n) ? 0 : 1;
    const auto whiteW = keyArea.getWidth() / (float) std::max (1, numWhite);
    std::array<juce::Rectangle<float>, 88> keyRects {};
    int white = 0;
    for (int n = firstNote; n < firstNote + numKeys; ++n)
        if (! isBlack (n))
            keyRects[(size_t) (n - firstNote)] = { keyArea.getX() + whiteW * (float) white++, keyArea.getY(), whiteW, keyArea.getHeight() };
    for (int n = firstNote; n < firstNote + numKeys; ++n)
        if (isBlack (n) && n > firstNote)
        {
            const auto& left = keyRects[(size_t) (n - 1 - firstNote)];
            keyRects[(size_t) (n - firstNote)] = { left.getRight() - whiteW * 0.3f, keyArea.getY(), whiteW * 0.6f, keyArea.getHeight() * 0.6f };
        }
    for (int pass = 0; pass < 2; ++pass)
        for (int n = firstNote; n < firstNote + numKeys; ++n)
        {
            if (isBlack (n) != (pass == 1))
                continue;
            const auto r = keyRects[(size_t) (n - firstNote)];
            juce::Colour fill = isBlack (n) ? juce::Colour (0xff1c1f26) : juce::Colour (0xffd9dce4);
            if (noteLit && shownNote == n)
                fill = ! songNotes && focus >= 0 ? Palette::track (focus) : Palette::accent;
            g.setColour (fill);
            g.fillRect (r.reduced (0.8f, 0.0f));
            g.setColour (Palette::background);
            g.drawRect (r, 1.0f);
            if (n % 12 == 0 && pass == 0 && whiteW >= 15.0f && r.getHeight() >= 44.0f)
            {
                g.setColour (juce::Colour (0xff60646e));
                g.setFont (uiFont (std::max (Type::minimumUi, Type::caption * unit)));
                g.drawText (noteName (n), r.withTrimmedTop (r.getHeight() * 0.75f).toNearestInt(), juce::Justification::centred);
            }
        }
}

void KeysDiagram::paintKeyStepExtras (juce::Graphics& g, float unit)
{
    const auto& l = engine.keyboardHub().layoutOf (profile);
    auto font = [unit] (float size, bool strong = false) { return uiFont (std::max (Type::minimumUi, size * unit), strong); };
    if (l.style == KeyboardStyle::KeyStep37)
    {
        g.setColour (Palette::text);
        g.setFont (font (Type::body, true));
        drawFitted (g, "KNOB BANKS: the MIDI CC button steps A-B-C-D; the unit's display shows the active one (LoopMind cannot see it)",
                    rel (body, 0.025f, 0.02f, 0.95f, 0.05f).toNearestInt(), juce::Justification::centredLeft, 1);
        const char* bankNames[4] { "A", "B", "C", "D" };
        g.setFont (font (Type::headline, true));
        for (int bank = 0; bank < 4; ++bank)
        {
            const auto row = rel (body, 0.025f, 0.115f + 0.1125f * (float) bank, 0.055f, 0.1125f);
            g.setColour (Palette::accent);
            g.drawText (bankNames[bank], row.toNearestInt(), juce::Justification::centred, false);
        }
        g.setFont (font (Type::caption));
        g.setColour (Palette::textDim);
        for (int k = 0; k < 4; ++k)
            g.drawText ("Knob " + juce::String (k + 1), rel (body, 0.09f + 0.2225f * (float) k, 0.07f, 0.2225f, 0.04f).toNearestInt(),
                        juce::Justification::centred, false);
    }
    else if (l.style == KeyboardStyle::KeyStep)
    {
        // the box where the knobs would be says why there are none
        auto box = displayArea.reduced (8.0f * unit, 4.0f * unit);
        g.setColour (Palette::text);
        g.setFont (font (Type::body, true));
        drawFitted (g, "This KeyStep has no assignable knobs", box.removeFromTop (box.getHeight() * 0.16f).toNearestInt(), juce::Justification::centredLeft, 1);
        g.setColour (Palette::textDim);
        g.setFont (font (Type::body));
        drawFitted (g, "Its knobs drive its own sequencer and arpeggiator and send no MIDI. The pitch and mod strips play the instrument. "
                       "Rec / Play / Stop send MMC (or CC: click one, Learn).\n"
                       "Hold button: set Hold Switch Function = Sustain, Mode = Gate, Sustain Message CC = 102 in MIDI Control Center; "
                       "tap = next track (adds one empty track past the last), hold = undo.",
                    box.toNearestInt(), juce::Justification::topLeft, 9);
        g.setFont (font (Type::caption, true));
        g.setColour (Palette::textQuiet);
        for (int c = 0; c < l.numControls; ++c)
        {
            const auto r = controlRects[(size_t) c];
            g.drawText (l.controls[(size_t) c].name, r.withTop (r.getBottom() - font (Type::caption).getHeight() - 2.0f).toNearestInt(),
                        juce::Justification::centred, false);
        }
    }
}

void KeysDiagram::paint (juce::Graphics& g)
{
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (songNotes)
    {
        paintKeyboard (g, now, 1.0f);
        return;
    }
    const auto& hub = engine.keyboardHub();
    const auto& l = hub.layoutOf (profile);
    const auto unit = body.getHeight() / 420.0f;
    auto font = [unit] (float size, bool strong = false) { return uiFont (std::max (Type::minimumUi, size * unit), strong); };

    planCaptions (unit);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (body, 14.0f * unit);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (body, 14.0f * unit, 1.5f);

    // ---- pads
    const auto padsTrack = findPadsTrack (engine);
    const auto* padsInstrument = padsTrack >= 0 ? engine.getTrackInstrument (padsTrack) : nullptr;
    const auto bankPreset = padsInstrument != nullptr ? padsInstrument->getPresetIndex() : -1;
    const auto perBank = std::clamp (l.padsPerBank, 1, 8);
    const auto banks = std::max (1, (hub.getPadCount (profile) + perBank - 1) / perBank);
    const auto bank = std::clamp (padBankShown, 0, banks - 1);
    const auto bankLetter = juce::String::charToString ((juce::juce_wchar) ('A' + bank));
    // "PADS: bank B · Bass (Drums + Heavy Bass)": the bank the hardware plays comes first, so a cut tail loses the least
    juce::String padTitle = padsInstrument != nullptr ? "PADS: " + juce::String (padsInstrument->preset().name)
                                                     : juce::String ("PADS: none yet (a hit makes one)");
    if (! hub.arePadsActive (profile))
        padTitle = "PADS: play as keys (click: pad mode)";
    else if (padsInstrument != nullptr && banks > 1)
    {
        const juce::String bankName = padBankName (bankPreset, bank);
        padTitle = "PADS: bank " + bankLetter + (bankName.isNotEmpty() ? " " + juce::String::fromUTF8 ("\xc2\xb7") + " " + bankName : juce::String())
                   + " (" + juce::String (padsInstrument->preset().name) + ")";
    }
    g.setColour (Palette::text);
    g.setFont (font (Type::body, true));
    if (! l.hasPads())
    {
    }
    else if (l.style == KeyboardStyle::MiniLab)
        drawFitted (g, padTitle, rel (body, 0.22f, 0.575f, 0.40f, 0.06f).toNearestInt(), juce::Justification::centredLeft, 1);
    else
        drawFitted (g, padTitle, padArea.withHeight (padArea.getHeight() * 0.16f).toNearestInt(), juce::Justification::centredLeft, 1);
    const auto padColour = padsTrack >= 0 ? Palette::track (padsTrack) : Palette::accent;
    for (int i = 0; i < (l.hasPads() ? perBank : 0); ++i)
    {
        const auto p = bank * perBank + i;
        const auto r = padRects[(size_t) i];
        const bool lit = p < kMaxPads && now < padFlash[(size_t) p];
        g.setColour (lit ? padColour : Palette::panelLight);
        g.fillRoundedRectangle (r, 6.0f * unit);
        g.setColour (lit ? Palette::selected : Palette::line);
        g.drawRoundedRectangle (r, 6.0f * unit, 1.2f);
        g.setColour (lit ? Palette::background : Palette::textDim);
        g.setFont (font (Type::caption));
        // the pad number (top left); a small diagram has no room for it beside the sound name
        if (unit >= 0.6f)
            g.drawText ((banks > 1 ? bankLetter : juce::String ("P")) + juce::String (i + 1),
                        r.reduced (5.0f * unit).toNearestInt(), juce::Justification::topLeft);
        const auto note = hub.getPadNote (p, profile);
        g.setColour (lit ? Palette::background : Palette::text);
        g.setFont (font (Type::small, true));
        const juce::String sound = bankPreset >= 0 ? padSoundName (bankPreset, p) : juce::String();
        const auto padText = r.reduced (unit < 0.6f ? 1.0f : 4.0f);
        if (sound.isNotEmpty() && wrappedLines (g.getCurrentFont(), sound, padText.getWidth()) == 0)
            g.setFont (font (Type::caption, true));   // a tight pad: the smaller size, so the name still fits whole
        auto shown = sound.isNotEmpty() ? sound : (note >= 0 ? noteName (note) : juce::String ("-"));
        if (wrappedLines (g.getCurrentFont(), shown, padText.getWidth()) == 0)   // a word wider than the pad: its note, or nothing
            shown = note >= 0 && juce::GlyphArrangement::getStringWidth (g.getCurrentFont(), noteName (note)) <= padText.getWidth()
                        ? noteName (note) : juce::String();
        if (shown.isNotEmpty() && padText.getHeight() >= g.getCurrentFont().getHeight())   // (a pad shorter than its text shows none)
            drawFitted (g, shown, padText.toNearestInt(), juce::Justification::centredBottom, 2);
    }
    if (hub.isPadLearning (profile) && l.hasPads())
    {
        g.setColour (Palette::overdubbing);
        g.drawRoundedRectangle (padArea.reduced (2.0f), 8.0f, 2.5f);
    }

    // ---- MiniLab-style screen
    if (! displayArea.isEmpty() && l.style == KeyboardStyle::MiniLab)
    {
        g.setColour (juce::Colour (0xff06080b));
        g.fillRoundedRectangle (displayArea, 4.0f * unit);
        g.setColour (Palette::line);
        g.drawRoundedRectangle (displayArea, 4.0f * unit, 1.0f);
        const auto focus = hub.getFocusTrack();
        const auto* inst = focus >= 0 ? engine.getTrackInstrument (focus) : nullptr;
        auto text = displayArea.reduced (6.0f * unit, 4.0f * unit);
        g.setColour (Palette::text);
        g.setFont (font (Type::caption, true));
        const auto vocoder = engine.vocoderKeysTrack();
        drawFitted (g, vocoder >= 0 ? juce::String (InstrumentTracks::soundName (InstrumentTracks::vocoderChoice (engine, project, vocoder)))
                     : inst != nullptr ? juce::String::fromUTF8 (inst->displayName()) : juce::String ("No instrument"), text.removeFromTop (text.getHeight() * 0.5f).toNearestInt(), juce::Justification::centredLeft, 1);
        g.setColour (Palette::textDim);
        g.setFont (font (Type::caption));
        drawFitted (g, padsInstrument != nullptr ? "Pads: " + juce::String (padsInstrument->preset().name) : juce::String ("Pads: -"), text.toNearestInt(), juce::Justification::centredLeft, 1);
    }

    // ---- knobs, buttons, faders, encoders
    for (int c = 0; c < l.numControls; ++c)
        paintControl (g, c, now, unit);
    paintKeyStepExtras (g, unit);

    paintKeyboard (g, now, unit);

    g.setColour (Palette::textQuiet);
    g.setFont (font (Type::caption));
    if (unit >= (l.style == KeyboardStyle::MiniLab ? 0.95f : 0.6f))   // (a small diagram has no room: the name would sit on the first button)
        g.drawText (deviceName, body.reduced (14.0f * unit, 4.0f * unit).toNearestInt(), juce::Justification::topRight);
}

void KeysDiagram::mouseDown (const juce::MouseEvent& e)
{
    const auto p = e.position;
    if (padArea.contains (p))
    {
        showPadsMenu();
        return;
    }
    const auto& l = engine.keyboardHub().layoutOf (profile);
    for (int c = 0; c < l.numControls; ++c)
        if (controlRects[(size_t) c].contains (p))
        {
            showControlMenu (c);
            return;
        }
}

void KeysDiagram::showControlMenu (int control)
{
    auto& hub = engine.keyboardHub();
    const auto current = hub.getControl (control, profile);
    const auto& lc = hub.layoutOf (profile).controls[(size_t) control];
    juce::PopupMenu menu, tracks, macros, actions;
    menu.addSectionHeader (juce::String (lc.name) + ": " + describeKeyControl (engine, project, control, profile));
    menu.addItem (1, "Learn: move or press this control on the keyboard now");
    menu.addItem (2, "Forget its MIDI binding", current.binding.type != KeyBinding::None);
    menu.addSeparator();
    for (int t = 0; t < kMaxTracks; ++t)
        tracks.addItem (100 + t, trackLabel (project, t) + " volume", true,
                        current.target == KeyTarget::TrackVolume && current.param == t);
    menu.addSubMenu ("Track volume", tracks);
    for (int m = 0; m < kInstrumentMacros; ++m)
        macros.addItem (200 + m, "Instrument knob " + juce::String (m + 1), true,
                        current.target == KeyTarget::Macro && current.param == m);
    menu.addSubMenu ("Instrument knob (keys' track)", macros);
    menu.addItem (11, "Master volume", true, current.target == KeyTarget::MasterVolume);
    menu.addItem (12, "Input monitor level", true, current.target == KeyTarget::InputMonitor);
    menu.addItem (13, "Selected track volume", true, current.target == KeyTarget::SelectedTrackVolume);
    menu.addItem (14, "Pan", true, current.target == KeyTarget::SelectedTrackPan);
    const bool encoder = lc.kind == KeyControlKind::Encoder;
    menu.addItem (15, encoder ? "Pad sounds (turn)" : "Next pad sounds", true, current.target == KeyTarget::PadBankNext);
    menu.addItem (16, "Previous pad sounds", true, current.target == KeyTarget::PadBankPrev);
    menu.addItem (17, encoder ? "Select track (turn)" : "Select next track", true, current.target == KeyTarget::TrackSelect);
    for (int a = 0; a < kNumActions; ++a)
        actions.addItem (300 + a, actionName ((Action) a), true, current.target == KeyTarget::Action && current.param == a);
    menu.addSubMenu ("Action", actions);
    menu.addItem (10, "Nothing", true, current.target == KeyTarget::None);

    const juce::Component::SafePointer<KeysDiagram> safe (this);
    const auto p = profile;
    menu.showMenuAsync (juce::PopupMenu::Options(), [safe, control, p] (int result)
    {
        if (safe == nullptr || result == 0)
            return;
        auto& h = safe->engine.keyboardHub();
        auto k = h.getControl (control, p);
        if (result == 1) { h.beginControlLearn (control, p); return; }
        if (result == 2) k.binding = {};
        else if (result == 10) k.target = KeyTarget::None;
        else if (result == 11) k.target = KeyTarget::MasterVolume;
        else if (result == 12) k.target = KeyTarget::InputMonitor;
        else if (result == 13) k.target = KeyTarget::SelectedTrackVolume;
        else if (result == 14) k.target = KeyTarget::SelectedTrackPan;
        else if (result == 15) k.target = KeyTarget::PadBankNext;
        else if (result == 16) k.target = KeyTarget::PadBankPrev;
        else if (result == 17) k.target = KeyTarget::TrackSelect;
        else if (result >= 300) { k.target = KeyTarget::Action; k.param = result - 300; }
        else if (result >= 200) { k.target = KeyTarget::Macro; k.param = result - 200; }
        else if (result >= 100) { k.target = KeyTarget::TrackVolume; k.param = result - 100; }
        h.setControl (control, k, p);
        if (safe->onEdited) safe->onEdited();
    });
}

void KeysDiagram::showPadsMenu()
{
    const auto& l = engine.keyboardHub().layoutOf (profile);
    juce::PopupMenu menu;
    menu.addSectionHeader ("Pads");
    // pads that send the keys' own channel and notes (Oxygen MKV: channel 1, 36-51) cannot be
    // told from keys: pad mode makes those notes play the pads, from the pads or the keys
    menu.addItem (4, l.padsShareKeys ? "Pad mode: the pads play the pads track (keys "
                                           + noteName (*std::min_element (l.padNotes.begin(), l.padNotes.begin() + std::max (1, l.numPads)))
                                           + "-" + noteName (*std::max_element (l.padNotes.begin(), l.padNotes.begin() + std::max (1, l.numPads)))
                                           + " too)"
                                     : juce::String ("Pad mode: the pads play the pads track"),
                  true, engine.keyboardHub().arePadsActive (profile));
    menu.addSeparator();
    menu.addItem (1, "Learn 8 pads: hit pads 1-8 in order");
    menu.addItem (2, "Learn 16 pads (both pad banks of the hardware)");
    menu.addItem (3, "Reset to the " + juce::String (l.name) + " pads (channel " + juce::String (l.padChannel) + ")");
    juce::PopupMenu banks;
    const auto t = findPadsTrack (engine);
    const auto* inst = t >= 0 ? engine.getTrackInstrument (t) : nullptr;
    for (int i = 0; i < InstrumentPresets::count(); ++i)
        if (InstrumentPresets::get (i).engine == InstrumentEngine::Pads)
            banks.addItem (100 + i, InstrumentPresets::get (i).name, inst != nullptr, inst != nullptr && inst->getPresetIndex() == i);
    menu.addSubMenu ("Pad sounds", banks, inst != nullptr);
    const juce::Component::SafePointer<KeysDiagram> safe (this);
    const auto p = profile;
    menu.showMenuAsync (juce::PopupMenu::Options(), [safe, p] (int result)
    {
        if (safe == nullptr)
            return;
        auto& h = safe->engine.keyboardHub();
        if (result == 1) h.beginPadLearn (8, p);
        if (result == 2) h.beginPadLearn (16, p);
        if (result == 4) h.setPadsActive (! h.arePadsActive (p), p);
        if (result == 3)
        {
            const auto& layout = h.layoutOf (p);
            h.setPads (layout.padChannel, layout.padNotes.data(), layout.numPads, p);
        }
        if (result >= 100)
        {
            const auto track = findPadsTrack (safe->engine);
            if (auto* pads = track >= 0 ? safe->engine.getTrackInstrument (track) : nullptr)
                pads->selectVariant (result - 100);
        }
        if (safe->onEdited) safe->onEdited();
    });
}

//==============================================================================
KeysOverlay::KeysOverlay (Engine& e, ProjectInfo& p)
    : engine (e), project (p), diagram (e, p), picker (e, p, InstrumentSlotView::Style::Keys)
{
    for (auto* c : std::initializer_list<juce::Component*> { &heading, &status, &picker, &diagram, &tools, &deviceBox, &layoutBox })
        addAndMakeVisible (c);
    tools.setTooltip ("Pad sounds, learn the pads, a pads track, this keyboard's default mapping");
    tools.onClick = [this] { showToolsMenu(); };
    songDestination.setColour (juce::Label::textColourId, Palette::accent);
    songDestination.setFont (uiFont (Type::label, true));
    songDestination.setMinimumHorizontalScale (Type::minimumScale);
    addChildComponent (songDestination);
    picker.onEdited = [this] { if (onEdited) onEdited(); };
    picker.onEditVocals = [this] (int track) { if (onEditVocals) onEditVocals (track); };
    close.setTooltip ("Hide the Keys view (F8 or the Keys pane button shows it again)");
    heading.setFont (uiFont (Type::headline, true));
    heading.setText ("Keys", juce::dontSendNotification);
    status.setFont (uiFont (Type::body));
    status.setColour (juce::Label::textColourId, Palette::textDim);
    status.setMinimumHorizontalScale (Type::minimumScale);
    close.onClick = [this] { if (onClose) onClose(); };
    prevBank.onClick = [this] { stepBank (-1); };
    nextBank.onClick = [this] { stepBank (1); };
    prevBank.setTooltip ("Previous pad sounds (kits, bass notes, chord stabs)");
    nextBank.setTooltip ("Next pad sounds (kits, bass notes, chord stabs)");
    learnPads.onClick = [this] { engine.keyboardHub().beginPadLearn (8, diagram.getProfile()); };
    defaults.onClick = [this]
    {
        engine.keyboardHub().resetControls (diagram.getProfile());
        if (onEdited) onEdited();
    };
    defaults.setTooltip ("Back to this keyboard layout's own assignments (faders: track volumes, knobs: the instrument, transport)");
    addPads.onClick = [this]
    {
        int created = -1;
        juce::String error;
        const auto preset = InstrumentPresets::defaultPadsIndex();
        if (! InstrumentTracks::addInstrumentTrack (engine, project, preset, created, error))
            status.setText (error, juce::dontSendNotification);
        if (onEdited) onEdited();
    };
    deviceBox.setTooltip ("Which connected keyboard to show and set up");
    deviceBox.onChange = [this]
    {
        const auto index = deviceBox.getSelectedItemIndex();
        if (index >= 0 && index < (int) shownDevices.size())
            if (const auto p = engine.keyboardHub().profileOf (shownDevices[(size_t) index]); p >= 0)
            {
                diagram.setProfile (p);
                if (onKeyboardPlayed)   // picked: remembered like a keyboard just played
                    onKeyboardPlayed (deviceBox.getItemText (index));
            }
        timerCallback();
    };
    layoutBox.setTooltip ("The controller model (chosen from the MIDI device name; pick another if it is wrong)");
    for (int i = 0; i < KeyboardLayouts::count(); ++i)
        layoutBox.addItem (KeyboardLayouts::get (i).name, i + 1);
    layoutBox.onChange = [this]
    {
        const auto layout = layoutBox.getSelectedId() - 1;
        if (layout >= 0 && layout != engine.keyboardHub().getLayout (diagram.getProfile()))
        {
            engine.keyboardHub().setLayout (diagram.getProfile(), layout);
            if (onEdited) onEdited();
        }
    };
    diagram.onEdited = [this] { if (onEdited) onEdited(); };

    // "Learn this keyboard": one control at a time, saved as a map of this keyboard
    learnPrompt.setFont (uiFont (Type::label, true));
    learnPrompt.setColour (juce::Label::textColourId, Palette::accent);
    learnPrompt.setMinimumHorizontalScale (Type::minimumScale);
    addChildComponent (learnPrompt);
    learnKeyboard.setTooltip ("Step through this keyboard's faders and buttons (then knobs) and keep what they send "
                              "as a map: LoopMind then knows this preset by itself");
    learnKeyboard.onClick = [this] { startMapLearn(); };
    addChildComponent (learnKeyboard);
    learnBack.setTooltip ("Learn the previous control again");
    learnSkip.setTooltip ("This keyboard has no such control (or it should keep what it had)");
    learnSave.setTooltip ("Keep what was learned as a map of this keyboard");
    learnCancel.setTooltip ("Stop without changing anything");
    learnBack.onClick = [this] { engine.keyboardHub().mapLearnBack(); timerCallback(); };
    learnSkip.onClick = [this] { engine.keyboardHub().mapLearnSkip(); timerCallback(); };
    learnCancel.onClick = [this] { engine.keyboardHub().cancelMapLearn(); timerCallback(); };
    learnSave.onClick = [this]
    {
        if (engine.keyboardHub().finishMapLearn() >= 0 && onEdited)
            onEdited();
        timerCallback();
    };
    for (auto* b : { &learnBack, &learnSkip, &learnSave, &learnCancel })
        addChildComponent (b);

    // a pane: the app keeps the keyboard focus (Space, Esc, the board keys work over it)
    setWantsKeyboardFocus (false);
    for (auto* c : getChildren())
        c->setWantsKeyboardFocus (false);
    setOpaque (true);
}

int KeysOverlay::padsTrack() const { return findPadsTrack (engine); }

void KeysOverlay::startMapLearn()
{
    auto& hub = engine.keyboardHub();
    if (! hub.beginMapLearn (diagram.getProfile()))
        status.setText (hub.getMapCount (diagram.getProfile()) >= KeyboardHub::kMaxKeyMaps
                            ? "Every map slot is in use: forget a learned map first (Pads & mapping)"
                            : "This keyboard layout has no controls to learn",
                        juce::dontSendNotification);
    timerCallback();
}

void KeysOverlay::showToolsMenu()
{
    auto& hub = engine.keyboardHub();
    const auto profile = diagram.getProfile();
    const bool hasPads = padsTrack() >= 0;
    const bool padLayout = hub.layoutOf (profile).hasPads();
    juce::PopupMenu menu;
    menu.addSectionHeader ("Pads");
    menu.addItem (1, "Previous pad sounds (kits, bass notes, chord stabs)", hasPads && padLayout);
    menu.addItem (2, "Next pad sounds", hasPads && padLayout);
    menu.addItem (3, "Learn pads (hit them in order)", padLayout);
    menu.addItem (4, "New pads track", ! hasPads);
    menu.addSectionHeader ("Mapping");
    menu.addItem (5, "Default mapping (this keyboard layout's own assignments)");
    menu.addItem (6, "Learn this keyboard (its faders and buttons, one at a time)");
    // the keyboard's maps (presets): Auto (found from what the keyboard sends) or one picked for good;
    // the choice is saved with the keyboard
    const auto maps = hub.getMapCount (profile), factory = hub.getFactoryMapCount (profile);
    if (maps > 1)
    {
        const auto choice = hub.getMapChoice (profile), preset = hub.getPreset (profile);
        juce::PopupMenu which, forget;
        which.addItem (199, "Auto: find it from what the keyboard sends"
                                + (choice < 0 && preset >= 0 ? " (now: " + hub.getMapName (preset, profile) + ")" : juce::String()),
                       true, choice < 0);
        for (int m = 0; m < maps; ++m)
            which.addItem (200 + m, "Always " + hub.getMapName (m, profile), true, m == choice);
        menu.addSubMenu ("Keyboard preset", which);
        for (int m = factory; m < maps; ++m)
            forget.addItem (300 + m, hub.getMapName (m, profile));
        menu.addSubMenu ("Forget a learned map", forget, maps > factory);
    }
    const juce::Component::SafePointer<KeysOverlay> safe (this);
    menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (tools), [safe, profile] (int result)
    {
        if (safe == nullptr || result <= 0)
            return;
        auto& h = safe->engine.keyboardHub();
        if (result == 6)
            safe->startMapLearn();
        else if (result >= 199 && result < 200 + KeyboardHub::kMaxKeyMaps)
            h.setMapChoice (result - 200, profile);   // 199: -1, Auto (saved with the keyboard: onEdited)
        else if (result >= 300 && result < 300 + KeyboardHub::kMaxKeyMaps)
            h.removeLearnedMap (result - 300, profile);
        if (result > 5)
        {
            if (result != 6 && safe->onEdited) safe->onEdited();
            return;
        }
        juce::TextButton* actions[] { &safe->prevBank, &safe->nextBank, &safe->learnPads, &safe->addPads, &safe->defaults };
        if (auto& action = actions[result - 1]->onClick)
            action();
    });
}

void KeysOverlay::stepBank (int step)
{
    const auto t = padsTrack();
    auto* inst = t >= 0 ? engine.getTrackInstrument (t) : nullptr;
    if (inst == nullptr)
        return;
    std::vector<int> banks;
    int current = 0;
    for (int i = 0; i < InstrumentPresets::count(); ++i)
        if (InstrumentPresets::get (i).engine == InstrumentEngine::Pads)
        {
            if (i == inst->getPresetIndex()) current = (int) banks.size();
            banks.push_back (i);
        }
    if (banks.empty())
        return;
    const auto next = ((current + step) % (int) banks.size() + (int) banks.size()) % (int) banks.size();
    inst->selectVariant (banks[(size_t) next]);
    if (onEdited) onEdited();
}

void KeysOverlay::paint (juce::Graphics& g) { g.fillAll (Palette::background); }

void KeysOverlay::resized()
{
    const bool toSong = songDestination.isVisible();
    auto r = getLocalBounds().reduced (kMarginX, kMarginY);
    auto header = r.removeFromTop (kHeader);
    tools.setVisible (! toSong && ! learnShown);
    for (auto* c : std::initializer_list<juce::Component*> { &heading, &layoutBox })
        c->setVisible (! learnShown);
    deviceBox.setVisible (! shownDevices.empty() && ! learnShown);
    if (learnShown)
    {
        // the learn step has the header: what to do now, then Back / Skip / Save map / Cancel
        auto row = header.reduced (0, 4);
        for (auto* b : { &learnCancel, &learnSave, &learnSkip, &learnBack })
            b->setBounds (row.removeFromRight (b == &learnSave ? 92 : 70).reduced (2, 0));
        learnPrompt.setBounds (row);
    }
    if (tools.isVisible())
        tools.setBounds (header.removeFromRight (juce::jlimit (150, 190, header.getWidth() / 4)).reduced (2, 4));
    layoutBox.setBounds (header.removeFromRight (juce::jlimit (120, 170, header.getWidth() / 5)).reduced (2, 6));
    if (deviceBox.isVisible())
        deviceBox.setBounds (header.removeFromRight (juce::jlimit (140, 220, header.getWidth() / 3)).reduced (2, 6));
    heading.setBounds (header);

    r.removeFromTop (4);
    picker.setVisible (! toSong);
    diagram.setSongNotes (toSong);
    learnKeyboard.setVisible (offerLearn && ! learnShown && ! toSong);
    if (toSong)
    {
        // Multitrack: the lanes and sounds the keyboard plays, then the notes alone
        songDestination.setBounds (r.removeFromTop (30));
        status.setBounds (r.removeFromTop (juce::jlimit (38, 128, r.getHeight() / 3)));
        r.removeFromTop (2);
        diagram.setBounds (r);
        return;
    }

    auto statusRow = r.removeFromBottom (kStatusRow);
    if (learnKeyboard.isVisible())
        learnKeyboard.setBounds (statusRow.removeFromRight (150).reduced (2, 0));
    status.setBounds (statusRow);
    r.removeFromBottom (4);

    // The keyboard takes what its shape can use; the panels beside it share the rest. In a tall pane the
    // row stays about as high as the keyboard, in the middle.
    constexpr int kWidestSide = 260, kPanelHeight = 400, kBorder = 8;
    constexpr int kSide = InstrumentSlotView::kMinimumSide, kGap = InstrumentSlotView::kKeyboardGap;
    const auto shape = shownAspect = diagram.aspect();
    const auto widest = juce::jmax (0, r.getWidth() - 2 * (kSide + kGap));
    const auto tallest = juce::jmax (kPanelHeight, (int) std::ceil ((float) (widest - kBorder) / shape) + kBorder);
    r = r.withSizeKeepingCentre (r.getWidth(), juce::jmin (r.getHeight(), tallest));
    const auto wanted = (int) std::ceil ((float) (r.getHeight() - kBorder) * shape) + kBorder;
    const auto side = juce::jlimit (kSide, kWidestSide, (r.getWidth() - wanted) / 2 - kGap);
    picker.setSides (side, side);
    picker.setBounds (r);
    diagram.setBounds (picker.keyboardArea() + r.getPosition());
}

juce::String KeysOverlay::layoutProblem()
{
    if (! picker.isVisible())
        return {};
    juce::StringArray problems;
    if (getWidth() < kMinimumWidth || getHeight() < kMinimumHeight)
        problems.add ("the view is " + getBounds().toString() + ", below its minimum " + juce::String (kMinimumWidth) + " x " + juce::String (kMinimumHeight));
    if (diagram.getWidth() < kKeyboardMinimum || diagram.getBounds().getIntersection (getLocalBounds()) != diagram.getBounds())
        problems.add ("the keyboard is at " + diagram.getBounds().toString());
    if (const auto text = picker.layoutProblem(); text.isNotEmpty())
        problems.add (text);
    return problems.joinIntoString ("; ");
}

void KeysOverlay::visibilityChanged()
{
    if (isVisible())
    {
        timerCallback();
        startTimerHz (8);
    }
    else
    {
        stopTimer();
        engine.keyboardHub().cancelLearn();
    }
}

void KeysOverlay::refreshNow()
{
    timerCallback();
    picker.refresh();
    resized();
    diagram.relayout();
}

bool KeysOverlay::keyPressed (const juce::KeyPress& key)
{
    if (key.getKeyCode() != juce::KeyPress::F8Key)
        return false;
    if (onClose) onClose();
    return true;
}

void KeysOverlay::timerCallback()
{
    auto& hub = engine.keyboardHub();
    const auto list = keyboards ? keyboards() : std::vector<std::pair<uint32_t, juce::String>>();

    // connected keyboards that have a profile
    std::vector<uint32_t> devices;
    juce::StringArray names;
    for (const auto& k : list)
        if (hub.profileOf (k.first) >= 0)
        {
            devices.push_back (k.first);
            names.add (k.second);
        }
    if (devices != shownDevices)
    {
        shownDevices = devices;
        deviceBox.clear (juce::dontSendNotification);
        for (int i = 0; i < names.size(); ++i)
            deviceBox.addItem (names[i], i + 1);
    }
    if (deviceBox.isVisible() != (! devices.empty() && ! learnShown))
        resized();
    // the keyboard just played comes forward (and is remembered); a new view starts on the one
    // played last time when it is connected
    for (size_t i = 0; i < devices.size(); ++i)
    {
        const auto profile = hub.profileOf (devices[i]);
        const auto activity = activityOf (profile);
        const auto seen = deviceActivity.find (devices[i]);
        const bool played = seen != deviceActivity.end() && activity != seen->second;
        deviceActivity[devices[i]] = activity;
        if (played && profile != diagram.getProfile() && devices.size() > 1)
            diagram.setProfile (profile);
        if (played && onKeyboardPlayed)
            onKeyboardPlayed (names[(int) i]);
    }
    int shownIndex = -1;
    for (size_t i = 0; i < devices.size(); ++i)
        if (hub.profileOf (devices[i]) == diagram.getProfile())
            shownIndex = (int) i;
    if (shownIndex < 0 && ! devices.empty())
    {
        // the keyboard picked or played last; else the first one LoopMind has a layout for
        // (an Oxygen over an audio interface's MIDI port); else the first
        shownIndex = 0;
        for (int i = (int) names.size(); --i >= 0;)
            if (hub.getLayout (hub.profileOf (devices[(size_t) i])) != KeyboardLayouts::kGeneric)
                shownIndex = i;
        const auto preferred = preferredKeyboard ? preferredKeyboard() : juce::String();
        for (int i = 0; i < names.size(); ++i)
            if (preferred.isNotEmpty() && names[i] == preferred)
                shownIndex = i;
        diagram.setProfile (hub.profileOf (devices[(size_t) shownIndex]));
    }
    if (shownIndex >= 0 && deviceBox.getSelectedItemIndex() != shownIndex)
        deviceBox.setSelectedItemIndex (shownIndex, juce::dontSendNotification);
    const auto p = diagram.getProfile();
    if (layoutBox.getSelectedId() != hub.getLayout (p) + 1)
        layoutBox.setSelectedId (hub.getLayout (p) + 1, juce::dontSendNotification);
    if (picker.isVisible() && ! juce::approximatelyEqual (shownAspect, diagram.aspect()))
        resized();   // another keyboard's shape

    // Use the same punch / arm / selection mask as the audio thread. With no
    // instrument in it the keyboard stays routed to the Looper.
    juce::StringArray destinations, sounds;
    if (engine.appMode() == AppMode::Song)
    {
        const auto mask = engine.songKeysMask();
        for (int t = 0; t < engine.getNumSongTracks(); ++t)
        {
            if ((mask & songTrackBit (t)) == 0) continue;
            if (const auto* inst = engine.getSongInstrument (t))
            {
                destinations.add (juce::String (t + 1));
                sounds.add (SongNames::songTrack (project, t) + "  /  " + juce::String::fromUTF8 (inst->displayName()));
            }
        }
    }
    if (songDestination.isVisible() != ! destinations.isEmpty())
    {
        songDestination.setVisible (! destinations.isEmpty());
        resized();
    }
    if (songDestination.isVisible())
    {
        const auto prefix = destinations.size() == 1 ? "Keys to Multitrack lane " : "Keys to Multitrack lanes ";
        songDestination.setText (prefix + destinations.joinIntoString (", "), juce::dontSendNotification);
        songDestination.setTooltip (sounds.joinIntoString ("\n"));
    }

    const auto deviceName = shownIndex >= 0 ? names[shownIndex] : juce::String();
    diagram.deviceName = devices.empty() ? juce::String ("No keyboard connected") : deviceName;
    heading.setText (devices.empty() || heading.getWidth() < 220 ? juce::String ("MIDI") : "MIDI  -  " + deviceName, juce::dontSendNotification);

    const auto& layout = hub.layoutOf (p);
    // "Learn this keyboard" and which map (preset) the keyboard is on
    for (int other = 0; other < KeyboardHub::kMaxKeyDevices; ++other)
        if (other != p && hub.isMapLearning (other))
            hub.cancelMapLearn();   // another keyboard came forward: no learn runs unseen (its controls would stay dead)
    const bool mapLearning = hub.isMapLearning (p);
    const auto mapText = hub.mapStatus (p);
    const bool unknownMap = mapText.isNotEmpty() && ! hub.isMapRecognised (p);
    if (mapLearning != learnShown || (unknownMap && ! mapLearning) != offerLearn)
    {
        learnShown = mapLearning;
        offerLearn = unknownMap && ! mapLearning;
        for (auto* c : std::initializer_list<juce::Component*> { &learnPrompt, &learnBack, &learnSkip, &learnSave, &learnCancel })
            c->setVisible (mapLearning);
        resized();
    }
    if (mapLearning)
    {
        const auto step = hub.getMapLearnStep(), steps = hub.getMapLearnStepCount();
        learnPrompt.setText (hub.mapLearnPrompt(), juce::dontSendNotification);
        learnBack.setEnabled (step > 0);
        learnSkip.setEnabled (step < steps);
        bool any = false;
        for (int s = 0; s < steps; ++s)
            any = any || hub.getMapLearnCapture (s).type != KeyBinding::None;
        learnSave.setEnabled (any);
    }
    status.setColour (juce::Label::textColourId, unknownMap && ! mapLearning ? Palette::overdubbing : Palette::textDim);

    juce::String text;
    if (songDestination.isVisible())
    {
        text = sounds.joinIntoString (juce::String::fromUTF8 ("   \xc2\xb7   "));
        if (devices.empty()) text << "  /  No keyboard connected";
    }
    else if (mapLearning)
    {
        const auto check = hub.mapLearnCheck(), refusal = hub.mapLearnRefusal();
        text = refusal.isNotEmpty() ? refusal
             : check.isNotEmpty() ? "Got " + check + ".  Faders, knobs and buttons do nothing else until you save or cancel."
                                  : "Waiting for the keyboard (Skip a control it does not have). Faders, knobs and buttons do nothing else until you save or cancel.";
    }
    else if (const auto learning = hub.getControlLearn (p); learning >= 0 && learning < layout.numControls)
        text = "Move or press " + juce::String (layout.controls[(size_t) learning].name) + " on the keyboard...";
    else if (hub.isPadLearning (p))
        text = "Hit the pads in order: " + juce::String (hub.getPadLearnProgress (p)) + " learned";
    else if (unknownMap && ! devices.empty())
        text = mapText;
    else if (devices.empty())
        text = "Plug in a USB MIDI keyboard: it is enabled automatically. Click a control to change it.";
    else
        text = (mapText.isNotEmpty() ? mapText + ".  " : juce::String())
               + "Click a control to assign it or learn it. Faders pick up the current level before they move it. "
               + juce::String (layout.notes);
    status.setText (text, juce::dontSendNotification);
    status.setTooltip (text);
}
uint32_t KeysOverlay::activityOf (int profile) const
{
    if (profile < 0)
        return 0;
    const auto& hub = engine.keyboardHub();
    auto sum = hub.getNoteHits (profile);
    for (int p = 0; p < kMaxPads; ++p)
        sum += hub.getPadHits (p, profile);
    for (int c = 0; c < kMaxKeyControls; ++c)
        sum += hub.getControlHits (c, profile);
    return sum;
}
} // namespace lm
