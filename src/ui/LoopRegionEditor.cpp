#include "LoopRegionEditor.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
namespace
{
    constexpr double kApplyIntervalMs = 40.0;    // live audition: at most ~25 rebuilds a second
    constexpr double kSnapButtonMs = 5.0;        // a trim button snaps to a crossing this far ahead
    constexpr double kSnapDragMs = 3.0;

    void styleSection (juce::Label& l, const juce::String& text)
    {
        l.setText (text, juce::dontSendNotification);
        l.setFont (uiFont (Type::caption, true));
        l.setColour (juce::Label::textColourId, Palette::textDim);
    }

    void styleValue (juce::Label& l)
    {
        l.setFont (monoFont (Type::body));
        l.setJustificationType (juce::Justification::centred);
        l.setColour (juce::Label::textColourId, Palette::text);
        l.setColour (juce::Label::backgroundColourId, Palette::panelLight);
        l.setColour (juce::Label::outlineColourId, Palette::line);
    }

    std::vector<std::pair<float, float>> peaksOf (const std::vector<float>& x, int columns)
    {
        std::vector<std::pair<float, float>> peaks ((size_t) std::max (0, columns), { 0.0f, 0.0f });
        if (x.empty() || columns <= 0)
            return peaks;
        const auto n = (int64_t) x.size();
        for (int c = 0; c < columns; ++c)
        {
            const auto from = n * c / columns;
            const auto to = std::max (from + 1, n * (c + 1) / columns);
            float lo = 0.0f, hi = 0.0f;
            for (auto i = from; i < to && i < n; ++i)
            {
                lo = std::min (lo, x[(size_t) i]);
                hi = std::max (hi, x[(size_t) i]);
            }
            peaks[(size_t) c] = { lo, hi };
        }
        return peaks;
    }

    float peakScale (const std::vector<std::pair<float, float>>& peaks)
    {
        float m = 0.0f;
        for (const auto& [lo, hi] : peaks)
            m = std::max ({ m, -lo, hi });
        return m > 1.0e-5f ? 0.95f / std::max (m, 0.02f) : 1.0f;
    }

    void drawPeaks (juce::Graphics& g, const std::vector<std::pair<float, float>>& peaks, juce::Rectangle<float> r,
                    float scale, std::function<juce::Colour (int)> colourAt)
    {
        const auto mid = r.getCentreY();
        const auto half = r.getHeight() * 0.5f;
        for (size_t c = 0; c < peaks.size(); ++c)
        {
            const auto [lo, hi] = peaks[c];
            const auto top = mid - std::min (1.0f, hi * scale) * half;
            const auto bottom = mid - std::max (-1.0f, lo * scale) * half;
            g.setColour (colourAt ((int) c));
            g.fillRect (r.getX() + (float) c, top, 1.0f, std::max (1.0f, bottom - top));
        }
    }
} // namespace

LoopRegionEditor::LoopRegionEditor (Engine& e, ProjectInfo& info, int t, int s)
    : engine (e), project (info), track (t), scene (s)
{
    title.setText ("Fix loop region", juce::dontSendNotification);
    title.setFont (uiFont (Type::title, true));
    subtitle.setFont (uiFont (Type::body));
    subtitle.setColour (juce::Label::textColourId, Palette::textDim);
    lengthInfo.setFont (monoFont (Type::small));
    lengthInfo.setJustificationType (juce::Justification::centredRight);
    lengthInfo.setColour (juce::Label::textColourId, Palette::playing);
    styleSection (slipLabel, "SLIP");
    styleSection (trimLabel, "TRIM");
    styleSection (fadeLabel, "SEAM CROSSFADE");
    startLabel.setText ("Start", juce::dontSendNotification);
    endLabel.setText ("End", juce::dontSendNotification);
    for (auto* l : { &startLabel, &endLabel })
    {
        l->setFont (uiFont (Type::small));
        l->setJustificationType (juce::Justification::centredRight);
        l->setColour (juce::Label::textColourId, Palette::textDim);
    }
    for (auto* l : { &slipValue, &startValue, &endValue })
        styleValue (*l);
    trimNote.setFont (uiFont (Type::small));
    trimNote.setJustificationType (juce::Justification::topLeft);
    trimNote.setMinimumHorizontalScale (1.0f);

    for (auto* c : std::initializer_list<juce::Component*> {
             &title, &subtitle, &lengthInfo, &slipLabel, &slipValue, &trimLabel, &startLabel, &startValue,
             &endLabel, &endValue, &fadeLabel, &trimNote, &slipBeatBack, &slip10Back, &slip1Back, &slip1Fwd,
             &slip10Fwd, &slipBeatFwd, &start10Back, &start1Back, &start1Fwd, &start10Fwd, &end10Back,
             &end1Back, &end1Fwd, &end10Fwd, &snapZero, &recut, &seamFade, &reset, &cancelButton, &ok })
        addAndMakeVisible (c);

    for (auto* b : { &slipBeatBack, &slip10Back, &slip1Back, &slip1Fwd, &slip10Fwd, &slipBeatFwd, &start10Back,
                     &start1Back, &start1Fwd, &start10Fwd, &end10Back, &end1Back, &end1Fwd, &end10Fwd,
                     &reset, &cancelButton, &ok })
    {
        b->setComponentID ("compact-control");
        b->setWantsKeyboardFocus (false);
    }
    snapZero.setWantsKeyboardFocus (false);
    recut.setWantsKeyboardFocus (false);
    seamFade.setWantsKeyboardFocus (false);

    slipBeatBack.onClick = [this] { nudgeSlip (-beatSamples()); };
    slip10Back.onClick = [this] { nudgeSlip (-ms (10.0)); };
    slip1Back.onClick = [this] { nudgeSlip (-ms (1.0)); };
    slip1Fwd.onClick = [this] { nudgeSlip (ms (1.0)); };
    slip10Fwd.onClick = [this] { nudgeSlip (ms (10.0)); };
    slipBeatFwd.onClick = [this] { nudgeSlip (beatSamples()); };
    slipBeatBack.setTooltip ("Play the audio one beat earlier in the loop");
    slip10Back.setTooltip ("Play the audio 10 ms earlier (it was recorded late). Or drag the loop left.");
    slip1Back.setTooltip ("Play the audio 1 ms earlier");
    slip1Fwd.setTooltip ("Play the audio 1 ms later");
    slip10Fwd.setTooltip ("Play the audio 10 ms later (it was recorded early). Or drag the loop right.");
    slipBeatFwd.setTooltip ("Play the audio one beat later in the loop");

    start10Back.onClick = [this] { moveStart (-ms (10.0)); };
    start1Back.onClick = [this] { moveStart (-ms (1.0)); };
    start1Fwd.onClick = [this] { moveStart (ms (1.0)); };
    start10Fwd.onClick = [this] { moveStart (ms (10.0)); };
    end10Back.onClick = [this] { moveEnd (-ms (10.0)); };
    end1Back.onClick = [this] { moveEnd (-ms (1.0)); };
    end1Fwd.onClick = [this] { moveEnd (ms (1.0)); };
    end10Fwd.onClick = [this] { moveEnd (ms (10.0)); };
    start10Back.setTooltip ("Start marker 10 ms earlier (back towards where the recording starts)");
    start1Back.setTooltip ("Start marker 1 ms earlier");
    start1Fwd.setTooltip ("Start marker 1 ms later (shortens the loop)");
    start10Fwd.setTooltip ("Start marker 10 ms later (shortens the loop)");
    end10Back.setTooltip ("End marker 10 ms earlier (shortens the loop)");
    end1Back.setTooltip ("End marker 1 ms earlier (shortens the loop)");
    end1Fwd.setTooltip ("End marker 1 ms later (back towards where the recording ends)");
    end10Fwd.setTooltip ("End marker 10 ms later");

    snapZero.setToggleState (true, juce::dontSendNotification);
    snapZero.setTooltip ("Trim markers land on zero crossings, so the cut itself does not click");
    recut.setTooltip ("Trimming the scene's first loop changes the scene loop length. Its other loops are "
                      "phase-locked to it, so each of their loops is cut the same way.");
    recut.onClick = [this]
    {
        session.setRecutOthers (recut.getToggleState());
        setEdit (edit);
    };

    seamFade.setSliderStyle (juce::Slider::LinearHorizontal);
    seamFade.setRange (0.0, LoopRegion::kMaxSeamFadeSeconds * 1000.0, 0.5);
    seamFade.setTextBoxStyle (juce::Slider::TextBoxRight, false, 78, 24);
    seamFade.setTextValueSuffix (" ms");
    seamFade.setTooltip ("Crossfade at the loop point (where the take's end meets its start) to remove a click");
    seamFade.onValueChange = [this]
    {
        auto e = edit;
        e.seamFade = ms (seamFade.getValue());
        setEdit (e);
    };

    reset.setTooltip ("Every control back to zero (the loop as it was recorded)");
    cancelButton.setTooltip ("Put the loop back as it was and close");
    ok.setTooltip ("Keep the edit and close (Ctrl+Z still undoes it)");
    reset.onClick = [this] { setEdit ({}); };
    cancelButton.onClick = [this] { cancel(); };
    ok.onClick = [this] { finish(); };

    const auto& names = project;
    subtitle.setText (names.trackNames[(size_t) track] + " / " + names.sceneNames[(size_t) scene], juce::dontSendNotification);

    rejectsSeen = engine.transport().regionRejects.load();
    juce::String error;
    if (session.begin (engine, track, scene, error))
    {
        sourceMono = session.sourceMono();
    }
    else
    {
        status = error;
        statusColour = Palette::recording;
    }

    setWantsKeyboardFocus (true);
    setSize (980, 720);
    rebuildPreview();
    updateControls();
    startTimerHz (30);
}

LoopRegionEditor::~LoopRegionEditor()
{
    stopTimer();
}

//==============================================================================
int64_t LoopRegionEditor::ms (double milliseconds) const
{
    return (int64_t) std::llround (milliseconds * 0.001 * session.sampleRate());
}

int64_t LoopRegionEditor::beatSamples() const
{
    const auto bpm = session.sceneBpm() > 0.0 ? session.sceneBpm() : engine.transport().bpm.load();
    const auto den = std::max (1, engine.transport().denominator.load());
    return std::max<int64_t> (1, (int64_t) std::llround (session.sampleRate() * 60.0 / std::max (1.0, bpm) * 4.0 / den));
}

juce::String LoopRegionEditor::msText (int64_t samples, bool sign) const
{
    const auto v = (double) samples * 1000.0 / session.sampleRate();
    return (sign && v > 0.0 ? "+" : "") + juce::String (v, 1) + " ms";
}

bool LoopRegionEditor::clipEditable() const
{
    const auto& st = engine.slotStatus (track, scene);
    const auto state = st.getState();
    return (state == ClipState::Playing || state == ClipState::Stopped) && ! st.capturing.load() && ! st.undoPending.load();
}

void LoopRegionEditor::setEdit (LoopRegionEdit e, bool userChange)
{
    const auto next = session.constrain (e);
    const bool changed = ! (next == edit);
    edit = next;
    if (userChange && changed && ! paused && session.isOpen())
    {
        dirty = true;
        status = {};
    }
    if (changed || ! userChange)
        rebuildPreview();
    updateControls();
    repaint();
}

void LoopRegionEditor::nudgeSlip (int64_t samples)
{
    auto e = edit;
    e.slip += samples;
    setEdit (e);
}

int64_t LoopRegionEditor::snapped (int64_t index, int direction) const
{
    if (! snapZero.getToggleState() || sourceMono.empty())
        return index;
    const auto radius = ms (direction == 0 ? kSnapDragMs : kSnapButtonMs);
    return LoopRegion::nearestZeroCrossing (sourceMono.data(), (int64_t) sourceMono.size(), index, radius, direction);
}

void LoopRegionEditor::moveStart (int64_t samples)
{
    auto e = edit;
    e.trimStart = snapped (std::max<int64_t> (0, e.trimStart + samples), samples > 0 ? 1 : -1);
    setEdit (e);
}

void LoopRegionEditor::moveEnd (int64_t samples)
{
    const auto len = session.sourceLength();
    auto e = edit;
    const auto end = snapped (std::min (len, len - e.trimEnd + samples), samples > 0 ? 1 : -1);
    e.trimEnd = len - end;
    setEdit (e);
}

void LoopRegionEditor::postUndo (bool redo)
{
    if (dirty && ! paused)
        applyNow();   // pending changes first, so undo takes back everything
    Command c;
    c.type = redo ? Command::Type::Redo : Command::Type::Undo;
    c.track = track;
    c.scene = scene;
    engine.post (c);
}

void LoopRegionEditor::applyNow()
{
    if (! session.isOpen())
        return;
    if (! session.hasPosted() && edit == LoopRegionEdit {})
    {
        dirty = false;   // nothing to change
        return;
    }
    juce::String error;
    if (session.apply (engine, edit, error))
    {
        dirty = false;
        shownUndone = false;
        lastApplyMs = juce::Time::getMillisecondCounterHiRes();
        if (onEdited) onEdited();
    }
    else
    {
        status = error;
        statusColour = Palette::recording;
    }
}

bool LoopRegionEditor::reload (const juce::String& why)
{
    juce::String error;
    const bool recutWanted = session.recutOthers();
    const bool okay = session.begin (engine, track, scene, error);
    session.setRecutOthers (recutWanted);
    sourceMono = okay ? session.sourceMono() : std::vector<float> {};
    edit = {};
    seamFade.setValue (0.0, juce::dontSendNotification);
    dirty = false;
    shownUndone = false;
    mismatchTicks = 0;
    status = okay ? why : error;
    statusColour = okay ? Palette::overdubbing : Palette::recording;
    rebuildPreview();
    updateControls();
    repaint();
    return okay;
}

void LoopRegionEditor::finish()
{
    if (dirty && ! paused)
        applyNow();
    stopTimer();
    if (onClose) onClose();
}

void LoopRegionEditor::cancel()
{
    session.revert (engine);
    dirty = false;
    stopTimer();
    if (onClose) onClose();
}

//==============================================================================
void LoopRegionEditor::timerCallback()
{
    const auto& ts = engine.transport();
    const auto& st = engine.slotStatus (track, scene);
    const auto now = juce::Time::getMillisecondCounterHiRes();

    const bool editable = clipEditable();
    if (st.getState() == ClipState::Empty)
    {
        if (! paused)
        {
            paused = true;
            status = "The loop was cleared. Close this editor.";
            statusColour = Palette::recording;
            updateControls();
        }
        repaint();
        return;
    }
    if (editable == paused)
    {
        paused = ! editable;
        status = paused ? "Recording / overdubbing this loop: editing is paused (audio and footswitches carry on)." : juce::String();
        statusColour = Palette::overdubbing;
        updateControls();
    }

    // with the audio device stopped nothing is applied: wait instead of misreading the status
    const auto blocks = ts.blocksProcessed.load();
    const bool audioMoving = blocks != lastBlocks;
    lastBlocks = blocks;

    if (session.isOpen() && ! paused && audioMoving)
    {
        // the engine refused an edit: the clip had changed under us
        const auto rejects = ts.regionRejects.load();
        if (rejects != rejectsSeen)
        {
            rejectsSeen = rejects;
            if (session.hasPosted() || dirty)
                reload ("The loop changed while you were editing it (overdub, undo or a new take). The editor reloaded it.");
        }

        // undo / redo of this edit from the keyboard or the board
        const bool ours = session.hasPosted() && ts.regionSession.load() == session.id();
        if (ours)
        {
            const bool undone = ts.regionUndone.load();
            if (undone != shownUndone)
            {
                shownUndone = undone;
                setEdit (undone ? LoopRegionEdit {} : session.appliedEdit(), false);
                seamFade.setValue ((double) edit.seamFade * 1000.0 / session.sampleRate(), juce::dontSendNotification);
                status = undone ? "Undone: the loop plays as it was recorded. Redo (Ctrl+Y) puts the fix back."
                                : "Redone: the fix is back.";
                statusColour = Palette::textDim;
            }
        }

        // anything else replaced the clip (a layer undo, a new take...): start from it
        const auto settled = now - lastApplyMs > 300.0;
        const auto* audio = st.audio.load();
        const auto* expected = session.hasPosted() && ! shownUndone ? session.lastPostedAudio() : session.clip().audio;
        const bool lost = session.hasPosted() && settled && ! ours;
        if (settled && (audio != expected || lost))
        {
            if (++mismatchTicks >= 3)
                reload ("The loop changed outside the editor. The editor reloaded it: edits start from the loop as it is now.");
        }
        else
        {
            mismatchTicks = 0;
        }

        if (dirty && now - lastApplyMs >= kApplyIntervalMs)
            applyNow();
    }
    repaint (loopArea.getSmallestIntegerContainer().expanded (2));
    if (status.isNotEmpty())
        repaint (getLocalBounds().removeFromBottom (56));
}

//==============================================================================
void LoopRegionEditor::rebuildPreview()
{
    previewMono = session.isOpen() ? session.preview (sourceMono, edit) : std::vector<float> {};
    sourcePeaks = peaksOf (sourceMono, std::max (0, (int) sourceArea.getWidth()));
    previewPeaks = peaksOf (previewMono, std::max (0, (int) loopArea.getWidth()));
}

void LoopRegionEditor::updateControls()
{
    const bool open = session.isOpen();
    const bool editable = open && ! paused;
    const auto len = session.sourceLength();
    const auto room = std::max<int64_t> (0, len - session.minLength() - edit.trimStart - edit.trimEnd);
    const bool trimAllowed = editable && session.canTrim() && (session.otherClipCount() == 0 || session.recutOthers());

    for (auto* b : { &slipBeatBack, &slip10Back, &slip1Back, &slip1Fwd, &slip10Fwd, &slipBeatFwd })
        b->setEnabled (editable);
    // no recorded audio exists beyond the take: a marker can only go back to where it started
    start10Back.setEnabled (trimAllowed && edit.trimStart > 0);
    start1Back.setEnabled (trimAllowed && edit.trimStart > 0);
    start1Fwd.setEnabled (trimAllowed && room > 0);
    start10Fwd.setEnabled (trimAllowed && room > 0);
    end10Back.setEnabled (trimAllowed && room > 0);
    end1Back.setEnabled (trimAllowed && room > 0);
    end1Fwd.setEnabled (trimAllowed && edit.trimEnd > 0);
    end10Fwd.setEnabled (trimAllowed && edit.trimEnd > 0);
    snapZero.setEnabled (trimAllowed);
    seamFade.setEnabled (editable);
    reset.setEnabled (editable);
    ok.setEnabled (true);
    cancelButton.setEnabled (open);

    recut.setVisible (open && session.canTrim() && session.otherClipCount() > 0);
    recut.setEnabled (editable && edit.trimStart == 0 && edit.trimEnd == 0);   // switch it off: Reset first
    recut.setToggleState (session.recutOthers(), juce::dontSendNotification);

    if (! open)
    {
        trimNote.setText ({}, juce::dontSendNotification);
    }
    else if (! session.canTrim())
    {
        trimNote.setText (session.trimUnavailableReason(), juce::dontSendNotification);
        trimNote.setColour (juce::Label::textColourId, Palette::textQuiet);
    }
    else if (session.otherClipCount() > 0)
    {
        const auto n = session.otherClipCount();
        trimNote.setText (juce::String::fromUTF8 ("\xe2\x9a\xa0 ") + "Trimming changes this scene's loop length. The scene's "
                              + juce::String (n) + (n == 1 ? " other loop is" : " other loops are")
                              + " re-cut the same way (the same part of every loop is kept).",
                          juce::dontSendNotification);
        trimNote.setColour (juce::Label::textColourId, Palette::overdubbing);
    }
    else
    {
        trimNote.setText ("Scene loop: trimming sets the scene's length and BPM. LoopMind keeps no audio past the "
                          "recorded take, so a marker cannot go beyond where it started.",
                          juce::dontSendNotification);
        trimNote.setColour (juce::Label::textColourId, Palette::textQuiet);
    }

    slipValue.setText (open ? msText (edit.slip, true) : "-", juce::dontSendNotification);
    startValue.setText (open ? msText (edit.trimStart, edit.trimStart != 0) : "-", juce::dontSendNotification);
    endValue.setText (open ? msText (-edit.trimEnd, edit.trimEnd != 0) : "-", juce::dontSendNotification);

    if (open)
    {
        const auto sr = session.sampleRate();
        const auto newLen = LoopRegion::editedLength (len, edit);
        auto text = juce::String ((double) len / sr, 3) + " s";
        if (edit.trims())
            text += juce::String::fromUTF8 (" \xe2\x86\x92 ") + juce::String ((double) newLen / sr, 3) + " s";
        if (session.sceneLength() > 0 && session.sceneBpm() > 0.0 && session.canTrim())
        {
            text += juce::String::fromUTF8 ("  \xc2\xb7  ") + juce::String (session.sceneBpm(), 1);
            if (edit.trims())
                text += juce::String::fromUTF8 (" \xe2\x86\x92 ") + juce::String (session.bpmFor (edit), 1);
            text += " BPM";
        }
        lengthInfo.setText (text, juce::dontSendNotification);
    }
}

//==============================================================================
void LoopRegionEditor::resized()
{
    auto r = getLocalBounds().reduced (16);
    auto header = r.removeFromTop (54);
    auto headerText = header.removeFromLeft (header.getWidth() / 2);
    title.setBounds (headerText.removeFromTop (30));
    subtitle.setBounds (headerText);
    lengthInfo.setBounds (header);
    r.removeFromTop (6);

    auto footer = r.removeFromBottom (40);
    ok.setBounds (footer.removeFromRight (96).reduced (2, 2));
    cancelButton.setBounds (footer.removeFromRight (96).reduced (2, 2));
    reset.setBounds (footer.removeFromRight (96).reduced (2, 2));
    r.removeFromBottom (10);

    // controls, bottom up
    auto fadeRow = r.removeFromBottom (34);
    fadeLabel.setBounds (fadeRow.removeFromLeft (130));
    seamFade.setBounds (fadeRow.removeFromLeft (420));
    r.removeFromBottom (6);

    auto noteRow = r.removeFromBottom (44);
    noteRow.removeFromLeft (130);
    auto toggles = noteRow.removeFromLeft (250);
    snapZero.setBounds (toggles.removeFromTop (22));
    recut.setBounds (toggles);
    trimNote.setBounds (noteRow.reduced (8, 0));
    r.removeFromBottom (4);

    auto trimRow = r.removeFromBottom (34);
    trimLabel.setBounds (trimRow.removeFromLeft (130));
    auto placeTrim = [&trimRow] (juce::Label& name, juce::TextButton& a, juce::TextButton& b, juce::Label& value,
                                 juce::TextButton& c, juce::TextButton& d)
    {
        name.setBounds (trimRow.removeFromLeft (48));
        trimRow.removeFromLeft (6);
        a.setBounds (trimRow.removeFromLeft (46).reduced (1, 2));
        b.setBounds (trimRow.removeFromLeft (40).reduced (1, 2));
        value.setBounds (trimRow.removeFromLeft (92).reduced (3, 3));
        c.setBounds (trimRow.removeFromLeft (40).reduced (1, 2));
        d.setBounds (trimRow.removeFromLeft (46).reduced (1, 2));
        trimRow.removeFromLeft (24);
    };
    placeTrim (startLabel, start10Back, start1Back, startValue, start1Fwd, start10Fwd);
    placeTrim (endLabel, end10Back, end1Back, endValue, end1Fwd, end10Fwd);
    r.removeFromBottom (6);

    auto slipRow = r.removeFromBottom (34);
    slipLabel.setBounds (slipRow.removeFromLeft (130));
    for (auto* b : { &slipBeatBack, &slip10Back, &slip1Back })
        b->setBounds (slipRow.removeFromLeft (b == &slipBeatBack ? 70 : 62).reduced (1, 2));
    slipValue.setBounds (slipRow.removeFromLeft (110).reduced (4, 3));
    for (auto* b : { &slip1Fwd, &slip10Fwd, &slipBeatFwd })
        b->setBounds (slipRow.removeFromLeft (b == &slipBeatFwd ? 70 : 62).reduced (1, 2));
    r.removeFromBottom (10);

    // views
    const auto total = r.getHeight();
    sourceArea = r.removeFromTop (juce::jmax (64, total * 18 / 100)).toFloat();
    r.removeFromTop (8);
    seamArea = r.removeFromBottom (juce::jmax (100, total * 30 / 100)).toFloat();
    r.removeFromBottom (8);
    loopArea = r.toFloat();

    sourceArea = sourceArea.reduced (12.0f, 0.0f).withTrimmedTop (20.0f).withTrimmedBottom (6.0f);
    loopArea = loopArea.reduced (12.0f, 0.0f).withTrimmedTop (20.0f).withTrimmedBottom (8.0f);
    seamArea = seamArea.reduced (12.0f, 0.0f).withTrimmedTop (20.0f).withTrimmedBottom (6.0f);
    rebuildPreview();
}

void LoopRegionEditor::paintPanel (juce::Graphics& g, juce::Rectangle<float> inner, const juce::String& text)
{
    const auto panel = inner.expanded (12.0f, 0.0f).withTrimmedTop (-20.0f).withTrimmedBottom (-6.0f);
    g.setColour (Palette::panel);
    g.fillRoundedRectangle (panel, 8.0f);
    g.setColour (Palette::line);
    g.drawRoundedRectangle (panel, 8.0f, 1.0f);
    g.setColour (Palette::textDim);
    g.setFont (uiFont (Type::caption, true));
    g.drawText (text, panel.reduced (12.0f, 3.0f).removeFromTop (16.0f), juce::Justification::centredLeft);
}

void LoopRegionEditor::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
    paintPanel (g, sourceArea, juce::String::fromUTF8 ("RECORDING  \xc2\xb7  drag the markers to trim"));
    paintPanel (g, loopArea, juce::String::fromUTF8 ("LOOP AS IT PLAYS  \xc2\xb7  drag left / right to slip  \xc2\xb7  Shift = fine"));
    paintPanel (g, seamArea, juce::String::fromUTF8 ("SEAM  \xc2\xb7  the take's end (left) joins its start (right)"));
    if (session.isOpen())
    {
        paintSource (g, sourceArea);
        paintLoop (g, loopArea);
        paintSeam (g, seamArea);
    }

    if (status.isNotEmpty())
    {
        auto footer = getLocalBounds().reduced (16).removeFromBottom (40);
        footer.removeFromRight (300);
        g.setColour (statusColour);
        g.setFont (uiFont (Type::small));
        drawFitted (g, status, footer, juce::Justification::centredLeft, 2);
    }
}

void LoopRegionEditor::paintSource (juce::Graphics& g, juce::Rectangle<float> r)
{
    const auto len = std::max<int64_t> (1, session.sourceLength());
    const auto colour = Palette::track (track);
    const auto x0 = r.getX() + r.getWidth() * (float) edit.trimStart / (float) len;
    const auto x1 = r.getX() + r.getWidth() * (float) (len - edit.trimEnd) / (float) len;
    drawPeaks (g, sourcePeaks, r, peakScale (sourcePeaks), [&] (int c)
    {
        const auto x = r.getX() + (float) c;
        return x >= x0 && x < x1 ? colour.withAlpha (0.85f) : Palette::textQuiet.withAlpha (0.35f);
    });

    g.setColour (Palette::background.withAlpha (0.45f));
    g.fillRect (r.withRight (x0));
    g.fillRect (r.withLeft (x1));

    const bool trimAllowed = session.canTrim() && (session.otherClipCount() == 0 || session.recutOthers()) && ! paused;
    const auto handle = trimAllowed ? Palette::accent : Palette::textQuiet.withAlpha (0.6f);
    for (const auto x : { x0, x1 })
    {
        g.setColour (handle);
        g.fillRect (x - 1.0f, r.getY(), 2.0f, r.getHeight());
        juce::Path grip;
        const auto dir = x == x0 ? 1.0f : -1.0f;
        grip.addTriangle (x, r.getY(), x + dir * 9.0f, r.getY(), x, r.getY() + 9.0f);
        g.fillPath (grip);
    }
}

int64_t LoopRegionEditor::playPhase() const
{
    const auto& st = engine.slotStatus (track, scene);
    const auto& ts = engine.transport();
    const auto len = st.length.load();
    if (st.getState() != ClipState::Playing || ! ts.running.load() || len <= 0)
        return -1;
    return LoopRegion::wrap (ts.position.load() - st.anchor.load(), len);
}

void LoopRegionEditor::paintLoop (juce::Graphics& g, juce::Rectangle<float> r)
{
    const auto len = (int64_t) previewMono.size();
    if (len <= 0)
        return;
    const auto toX = [&] (int64_t i) { return r.getX() + r.getWidth() * (float) i / (float) len; };

    // beat grid (bars brighter), from the loop start
    const auto beat = beatSamples();
    const auto numerator = std::max (1, engine.transport().numerator.load());
    if (beat > 0 && len / beat < 512)
        for (int64_t b = 0; b * beat < len; ++b)
        {
            const bool bar = b % numerator == 0;
            g.setColour (bar ? Palette::line.brighter (0.5f) : Palette::line);
            g.fillRect (toX (b * beat), r.getY(), bar ? 1.5f : 1.0f, r.getHeight());
            if (bar)
            {
                g.setFont (monoFont (Type::caption));
                g.setColour (Palette::textQuiet);
                g.drawText (juce::String (b / numerator + 1), juce::Rectangle<float> (toX (b * beat) + 3.0f, r.getY(), 30.0f, 14.0f),
                            juce::Justification::centredLeft);
            }
        }

    drawPeaks (g, previewPeaks, r, peakScale (previewPeaks), [this] (int) { return Palette::track (track).withAlpha (0.9f); });

    // the seam: where the take's end now meets its start
    const auto seam = LoopRegion::wrap (edit.slip, len);
    const auto fade = edit.seamFade;
    if (fade > 0)
    {
        g.setColour (Palette::overdubbing.withAlpha (0.16f));
        const auto w = std::max (2.0f, r.getWidth() * (float) fade / (float) len);
        g.fillRect (juce::Rectangle<float> (toX (seam) - w, r.getY(), 2.0f * w, r.getHeight()).getIntersection (r));
    }
    g.setColour (Palette::overdubbing);
    g.fillRect (toX (seam) - 1.0f, r.getY(), 2.0f, r.getHeight());
    g.setFont (uiFont (Type::caption, true));
    g.drawText ("seam", juce::Rectangle<float> (toX (seam) + 4.0f, r.getBottom() - 16.0f, 40.0f, 14.0f).getIntersection (r),
                juce::Justification::centredLeft);

    // loop start / end
    g.setColour (Palette::playing.withAlpha (0.8f));
    g.fillRect (r.getX(), r.getY(), 2.0f, r.getHeight());
    g.fillRect (r.getRight() - 2.0f, r.getY(), 2.0f, r.getHeight());

    const auto phase = playPhase();
    if (phase >= 0)
    {
        g.setColour (Palette::selected);
        g.fillRect (toX (std::min (phase, len - 1)) - 0.75f, r.getY(), 1.5f, r.getHeight());
    }
}

void LoopRegionEditor::paintSeam (juce::Graphics& g, juce::Rectangle<float> r)
{
    const auto len = (int64_t) previewMono.size();
    const auto srcLen = (int64_t) sourceMono.size();
    if (len <= 2 || srcLen <= 2)
        return;

    const auto fade = edit.seamFade;
    const auto window = std::min (len / 2, std::max (ms (12.0), fade + ms (4.0)));
    const auto seam = LoopRegion::wrap (edit.slip, len);
    const auto count = 2 * window;
    const auto xAt = [&] (int64_t i) { return r.getX() + r.getWidth() * ((float) i + 0.5f) / (float) count; };

    // the join as recorded (no crossfade) and as it will play
    const auto rawEnd = srcLen - edit.trimEnd;
    auto rawAt = [&] (int64_t i)
    {
        const auto p = i < window ? rawEnd - window + i : edit.trimStart + (i - window);
        return p >= 0 && p < srcLen ? sourceMono[(size_t) p] : 0.0f;
    };
    auto playAt = [&] (int64_t i) { return previewMono[(size_t) LoopRegion::wrap (seam - window + i, len)]; };

    float peak = 0.0f;
    for (int64_t i = 0; i < count; ++i)
        peak = std::max ({ peak, std::abs (rawAt (i)), std::abs (playAt (i)) });
    const auto scale = 0.9f / std::max (peak, 0.01f) * r.getHeight() * 0.5f;

    g.setColour (Palette::line);
    g.fillRect (r.getX(), r.getCentreY(), r.getWidth(), 1.0f);
    if (fade > 0)
    {
        g.setColour (Palette::overdubbing.withAlpha (0.12f));
        const auto w = r.getWidth() * (float) fade / (float) count;
        g.fillRect (juce::Rectangle<float> (r.getCentreX() - w, r.getY(), 2.0f * w, r.getHeight()).getIntersection (r));
    }

    auto stroke = [&] (auto valueAt, juce::Colour colour, float thickness)
    {
        juce::Path p;
        for (int64_t i = 0; i < count; ++i)
        {
            const auto y = r.getCentreY() - valueAt (i) * scale;
            if (i == 0) p.startNewSubPath (xAt (i), y);
            else        p.lineTo (xAt (i), y);
        }
        g.setColour (colour);
        g.strokePath (p, juce::PathStrokeType (thickness));
    };
    if (fade > 0)
        stroke (rawAt, Palette::textQuiet.withAlpha (0.55f), 1.0f);
    stroke (playAt, Palette::track (track), 1.6f);

    g.setColour (Palette::overdubbing);
    g.fillRect (r.getCentreX() - 0.75f, r.getY(), 1.5f, r.getHeight());

    g.setFont (monoFont (Type::caption));
    g.setColour (Palette::textQuiet);
    const auto span = msText (window, false);
    g.drawText ("-" + span, r.withHeight (14.0f), juce::Justification::topLeft);
    g.drawText ("+" + span, r.withHeight (14.0f), juce::Justification::topRight);
    if (fade > 0)
        g.drawText ("grey: as recorded", r.withTrimmedTop (r.getHeight() - 14.0f), juce::Justification::bottomLeft);
}

//==============================================================================
void LoopRegionEditor::mouseMove (const juce::MouseEvent& e)
{
    const auto p = e.position;
    const auto len = std::max<int64_t> (1, session.sourceLength());
    auto shape = juce::MouseCursor::NormalCursor;
    if (sourceArea.contains (p) && session.canTrim())
    {
        const auto x0 = sourceArea.getX() + sourceArea.getWidth() * (float) edit.trimStart / (float) len;
        const auto x1 = sourceArea.getX() + sourceArea.getWidth() * (float) (len - edit.trimEnd) / (float) len;
        if (std::abs (p.x - x0) < 8.0f || std::abs (p.x - x1) < 8.0f)
            shape = juce::MouseCursor::LeftRightResizeCursor;
    }
    else if (loopArea.contains (p) && session.isOpen())
    {
        shape = juce::MouseCursor::DraggingHandCursor;
    }
    setMouseCursor (shape);
}

void LoopRegionEditor::mouseDown (const juce::MouseEvent& e)
{
    drag = Drag::None;
    if (! session.isOpen() || paused)
        return;
    const auto p = e.position;
    const auto len = std::max<int64_t> (1, session.sourceLength());
    const bool trimAllowed = session.canTrim() && (session.otherClipCount() == 0 || session.recutOthers());
    if (sourceArea.expanded (0.0f, 6.0f).contains (p) && trimAllowed)
    {
        const auto x0 = sourceArea.getX() + sourceArea.getWidth() * (float) edit.trimStart / (float) len;
        const auto x1 = sourceArea.getX() + sourceArea.getWidth() * (float) (len - edit.trimEnd) / (float) len;
        if (std::abs (p.x - x0) <= std::abs (p.x - x1) && std::abs (p.x - x0) < 12.0f)
            drag = Drag::Start;
        else if (std::abs (p.x - x1) < 12.0f)
            drag = Drag::End;
    }
    else if (loopArea.contains (p))
    {
        drag = Drag::Slip;
        dragOrigin = edit.slip;
    }
}

void LoopRegionEditor::mouseDrag (const juce::MouseEvent& e)
{
    if (drag == Drag::None)
        return;
    auto next = edit;
    const auto srcLen = session.sourceLength();
    if (drag == Drag::Slip)
    {
        const auto len = std::max<int64_t> (1, LoopRegion::editedLength (srcLen, edit));
        const auto perPixel = (double) len / std::max (1.0f, loopArea.getWidth()) * (e.mods.isShiftDown() ? 0.1 : 1.0);
        next.slip = dragOrigin + (int64_t) std::llround ((double) e.getDistanceFromDragStartX() * perPixel);
    }
    else
    {
        const auto x = juce::jlimit (sourceArea.getX(), sourceArea.getRight(), e.position.x);
        const auto index = (int64_t) std::llround ((double) (x - sourceArea.getX()) / sourceArea.getWidth() * (double) srcLen);
        if (drag == Drag::Start)
            next.trimStart = snapped (std::clamp<int64_t> (index, 0, srcLen), 0);
        else
            next.trimEnd = srcLen - snapped (std::clamp<int64_t> (index, 0, srcLen), 0);
    }
    setEdit (next);
}

void LoopRegionEditor::mouseUp (const juce::MouseEvent&)
{
    drag = Drag::None;
}

bool LoopRegionEditor::keyPressed (const juce::KeyPress& key)
{
    const auto mods = key.getModifiers();
    const auto code = key.getKeyCode();
    if (mods.isCommandDown() && code == 'Z') { postUndo (mods.isShiftDown()); return true; }
    if (mods.isCommandDown() && code == 'Y') { postUndo (true); return true; }
    if (code == juce::KeyPress::escapeKey)   { finish(); return true; }
    if (code == juce::KeyPress::leftKey)     { nudgeSlip (-ms (mods.isShiftDown() ? 10.0 : 1.0)); return true; }
    if (code == juce::KeyPress::rightKey)    { nudgeSlip (ms (mods.isShiftDown() ? 10.0 : 1.0)); return true; }
    return false;
}

//==============================================================================
LoopRegionWindow::LoopRegionWindow (const juce::String& name, LoopRegionEditor* editor)
    : juce::DocumentWindow (name, Palette::background, juce::DocumentWindow::closeButton)
{
    setUsingNativeTitleBar (true);
    setContentOwned (editor, true);
    setResizable (true, false);
    setResizeLimits (860, 640, 2400, 1600);
}

void LoopRegionWindow::closeButtonPressed()
{
    if (auto* editor = getEditor())
        editor->finish();
}

LoopRegionEditor* LoopRegionWindow::getEditor() const
{
    return dynamic_cast<LoopRegionEditor*> (getContentComponent());
}
} // namespace lm
