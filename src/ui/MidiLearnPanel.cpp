#include "MidiLearnPanel.h"
#include "LoopMindLookAndFeel.h"

namespace lm
{
//==============================================================================
void MidiLearnPanel::fillTargetCombo (juce::ComboBox& box, bool continuous)
{
    box.clear (juce::dontSendNotification);
    if (continuous)
    {
        for (int i = 0; i < kNumContinuous; ++i)
        {
            const auto t = Target::continuous ((Continuous) i);
            box.addItem (targetName (t), t.code + 1);
        }
    }
    else
    {
        for (int i = 0; i < kNumActions; ++i)
        {
            const auto t = Target::action ((Action) i);
            box.addItem (targetName (t), t.code + 1);
        }
    }
}

juce::String MidiLearnPanel::bindingText (const MappingEntry& e)
{
    return e.used && e.valid ? e.binding.describe() : juce::String ("not mapped");
}

//==============================================================================
/** One physical control on the board drawing. */
class SlotEditor : public juce::Component
{
public:
    SlotEditor (Engine& e, BoardSlot s, std::function<void()> changed)
        : engine (e), slot (s), onChanged (std::move (changed))
    {
        const auto& info = boardSlotInfo (slot);
        title.setText (juce::CharPointer_UTF8 (info.label), juce::dontSendNotification);
        title.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
        title.setJustificationType (juce::Justification::centred);
        title.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (title);

        note.setText (juce::CharPointer_UTF8 (info.note), juce::dontSendNotification);
        note.setFont (juce::Font (juce::FontOptions (12.0f, juce::Font::italic)));
        note.setJustificationType (juce::Justification::centred);
        note.setColour (juce::Label::textColourId, Palette::textDim);
        note.setInterceptsMouseClicks (false, false);
        addChildComponent (note);
        note.setVisible (juce::String (info.note).isNotEmpty());

        binding.setFont (juce::Font (juce::FontOptions (13.0f)));
        binding.setJustificationType (juce::Justification::centred);
        binding.setColour (juce::Label::textColourId, Palette::textDim);
        binding.setInterceptsMouseClicks (false, false);
        addAndMakeVisible (binding);

        MidiLearnPanel::fillTargetCombo (target, info.continuous);
        target.setTooltip ("Action for this control");
        target.onChange = [this]
        {
            const Target t { (uint8_t) (target.getSelectedId() - 1) };
            engine.mapping().prepareEntry (t, slot);
            if (onChanged) onChanged();
        };
        addAndMakeVisible (target);

        mode.addItem ("momentary", 1);
        mode.addItem ("toggle", 2);
        mode.setTooltip ("Momentary: value > 63 is a press. Toggle: every message is one press (FBV 'toggle' switches).");
        mode.onChange = [this]
        {
            const auto idx = engine.mapping().findBoardEntry (slot);
            if (idx >= 0)
            {
                engine.mapping().setTriggerMode (idx, mode.getSelectedId() == 2 ? TriggerMode::AnyChange : TriggerMode::Press);
                if (onChanged) onChanged();
            }
        };
        addChildComponent (mode);

        learn.onClick = [this]
        {
            if (engine.isLearning() && engine.getLearnEntry() == engine.mapping().findBoardEntry (slot))
            {
                engine.cancelLearn();
                return;
            }
            const auto current = target.getSelectedId() > 0 ? Target { (uint8_t) (target.getSelectedId() - 1) }
                                                            : boardSlotInfo (slot).defaultTarget;
            const auto idx = engine.mapping().prepareEntry (current, slot);
            if (idx >= 0)
                engine.beginLearn (idx, false);
        };
        addAndMakeVisible (learn);
        refresh();
    }

    void refresh()
    {
        const auto idx = engine.mapping().findBoardEntry (slot);
        const auto e = idx >= 0 ? engine.mapping().getEntry (idx) : MappingEntry {};
        const bool learning = idx >= 0 && engine.getLearnEntry() == idx;

        binding.setText (learning ? "press it now..." : MidiLearnPanel::bindingText (e), juce::dontSendNotification);
        binding.setColour (juce::Label::textColourId, learning ? Palette::selected : (e.valid ? Palette::text : Palette::textDim));
        learn.setButtonText (learning ? "Cancel" : "Learn");

        const auto t = idx >= 0 ? e.target : boardSlotInfo (slot).defaultTarget;
        if (target.getSelectedId() != t.code + 1)
            target.setSelectedId (t.code + 1, juce::dontSendNotification);

        const bool showMode = e.valid && ! e.target.isContinuous() && e.binding.type == MidiBinding::Type::CC;
        mode.setVisible (showMode);
        mode.setSelectedId (e.binding.mode == TriggerMode::AnyChange ? 2 : 1, juce::dontSendNotification);
        repaint();
    }

    void flash() { flashUntil = juce::Time::getMillisecondCounterHiRes() + 300.0; repaint(); }
    void setHighlighted (bool h) { if (h != highlighted) { highlighted = h; repaint(); } }
    BoardSlot getSlot() const { return slot; }

    void paint (juce::Graphics& g) override
    {
        auto r = getLocalBounds().toFloat().reduced (3.0f);
        const bool flashing = juce::Time::getMillisecondCounterHiRes() < flashUntil;
        g.setColour (flashing ? Palette::playing : Palette::panelLight);
        g.fillRoundedRectangle (r, 8.0f);
        if (highlighted)
        {
            g.setColour (Palette::selected);
            g.drawRoundedRectangle (r, 8.0f, 3.0f);
        }
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (8, 6);
        title.setBounds (r.removeFromTop (22));
        if (note.isVisible())
            note.setBounds (r.removeFromTop (15));
        binding.setBounds (r.removeFromTop (18));
        r.removeFromTop (2);
        const auto h = juce::jmin (26, r.getHeight() / 3);
        target.setBounds (r.removeFromTop (h));
        r.removeFromTop (2);
        auto last = r.removeFromTop (h);
        learn.setBounds (last.removeFromRight (juce::jmax (60, last.getWidth() / 2)));
        mode.setBounds (last.withTrimmedRight (2));
    }

private:
    Engine& engine;
    const BoardSlot slot;
    std::function<void()> onChanged;
    juce::Label title, note, binding;
    juce::ComboBox target, mode;
    juce::TextButton learn { "Learn" };
    double flashUntil = 0;
    bool highlighted = false;
};

//==============================================================================
class BoardView : public juce::Component
{
public:
    BoardView (Engine& e, std::function<void()> changed) : engine (e), onChanged (std::move (changed))
    {
        for (int i = 0; i < kNumBoardSlots; ++i)
        {
            slots[(size_t) i] = std::make_unique<SlotEditor> (engine, (BoardSlot) i, onChanged);
            addAndMakeVisible (*slots[(size_t) i]);
        }

        wizardButton.onClick = [this] { startWizard(); };
        clearButton.onClick = [this]
        {
            engine.cancelLearn();
            for (int i = 0; i < kNumBoardSlots; ++i)
                if (const auto idx = engine.mapping().findBoardEntry ((BoardSlot) i); idx >= 0)
                    engine.mapping().clearEntry (idx);
            onChanged();
            refresh();
        };
        addAndMakeVisible (wizardButton);
        addAndMakeVisible (clearButton);

        prompt.setFont (juce::Font (juce::FontOptions (26.0f, juce::Font::bold)));
        prompt.setColour (juce::Label::textColourId, Palette::selected);
        prompt.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (prompt);
        info.setFont (juce::Font (juce::FontOptions (14.0f)));
        info.setColour (juce::Label::textColourId, Palette::textDim);
        info.setJustificationType (juce::Justification::topLeft);
        addAndMakeVisible (info);

        back.onClick = [this] { if (step > 0) { --step; beginStep(); } };
        skip.onClick = [this] { engine.cancelLearn(); advance(); };
        cancel.onClick = [this]
        {
            engine.cancelLearn();
            // leave the mapping exactly as it was before the wizard
            for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
                engine.mapping().setEntry (i, MappingEntry::unpack (snapshot[(size_t) i]));
            step = -1;
            notice = {};
            onChanged();
            refresh();
        };
        for (auto* b : { &back, &skip, &cancel })
            addChildComponent (b);

        refresh();
    }

    void refresh()
    {
        const bool wizard = step >= 0;
        back.setVisible (wizard);
        skip.setVisible (wizard);
        cancel.setVisible (wizard);
        wizardButton.setEnabled (! wizard);
        clearButton.setEnabled (! wizard);

        if (wizard)
        {
            const auto& si = boardSlotInfo ((BoardSlot) step);
            prompt.setText (juce::CharPointer_UTF8 (si.prompt), juce::dontSendNotification);
            info.setText ((notice.isNotEmpty() ? notice + juce::newLine : juce::String())
                              + "Step " + juce::String (step + 1) + " of " + juce::String (kNumBoardSlots)
                              + ". A switch already captured in this run is ignored; a control mapped under 'All actions' "
                              + "moves to this switch. Tap each switch briefly: momentary vs toggle is detected automatically.",
                          juce::dontSendNotification);
        }
        else
        {
            prompt.setText (doneMessage.isNotEmpty() ? doneMessage : juce::String ("FBV Shortboard MkII"), juce::dontSendNotification);
            info.setText ("Run the setup wizard and press each switch when asked. It then applies the looper layout: "
                          "A-D = rec/play/overdub on tracks 1-4, BANK = previous/next scene, FUNCTION 1/2 = undo/redo, "
                          "STOMP = stop track, MODULATION = stop all, DELAY = launch scene, REVERB = metronome, TAP = tap tempo, "
                          "pedal = track volume, and in the board's other pedal mode (after the toe switch) = overdub feedback. "
                          "Both pedal modes are learned, so the pedal keeps working after a toe press. Any control can be "
                          "re-learned or reassigned below. LoopMind never changes the board's LEDs or display.",
                          juce::dontSendNotification);
        }

        for (auto& s : slots)
        {
            s->refresh();
            s->setHighlighted (step >= 0 && s->getSlot() == (BoardSlot) step);
        }
    }

    void learned (const Engine::Learned& l)
    {
        notice = {};
        if (l.stolen >= 0)
        {
            const auto old = MappingEntry::unpack (l.stolenPacked);
            notice = old.binding.describe() + " was mapped to '" + juce::String (targetName (old.target))
                     + "' - reassigned to this switch.";
        }
        if (step >= 0 && l.entry == stepEntry)
            advance();
        else
            refresh();
    }

    void flashEntry (int entry)
    {
        for (auto& s : slots)
            if (engine.mapping().findBoardEntry (s->getSlot()) == entry)
                s->flash();
    }

    void paint (juce::Graphics& g) override
    {
        g.fillAll (Palette::background);
        g.setColour (juce::Colour (0xff0d0e11));
        g.fillRoundedRectangle (boardArea.toFloat(), 14.0f);
        g.setColour (Palette::panelLight);
        g.drawRoundedRectangle (boardArea.toFloat(), 14.0f, 2.0f);
        g.setColour (Palette::textDim);
        g.setFont (juce::FontOptions (13.0f, juce::Font::bold));
        g.drawText ("LINE 6  FBV SHORTBOARD MkII", boardArea.reduced (14, 4).removeFromBottom (18), juce::Justification::bottomLeft);

        // the board's display (not a control)
        const auto d = boardDisplayArea();
        const auto inner = boardInner();
        const juce::Rectangle<float> disp ((float) inner.getX() + d.x * (float) inner.getWidth(),
                                           (float) inner.getY() + d.y * (float) inner.getHeight(),
                                           d.w * (float) inner.getWidth(), d.h * (float) inner.getHeight());
        g.setColour (juce::Colour (0xff1b2a33));
        g.fillRoundedRectangle (disp.reduced (6.0f), 6.0f);
        g.setColour (Palette::panelLight);
        g.drawRoundedRectangle (disp.reduced (6.0f), 6.0f, 1.5f);
        g.setColour (Palette::textDim);
        g.setFont (juce::FontOptions (13.0f));
        g.drawText ("display", disp.reduced (6.0f), juce::Justification::centred);
    }

    juce::Rectangle<int> boardInner() const { return boardArea.reduced (12, 12).withTrimmedBottom (16); }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10);
        auto head = r.removeFromTop (136);
        auto buttons = head.removeFromRight (230);
        wizardButton.setBounds (buttons.removeFromTop (34));
        buttons.removeFromTop (6);
        clearButton.setBounds (buttons.removeFromTop (30));
        prompt.setBounds (head.removeFromTop (36));
        auto wizardRow = head.removeFromBottom (32);
        info.setBounds (head);
        back.setBounds (wizardRow.removeFromLeft (100));
        wizardRow.removeFromLeft (6);
        skip.setBounds (wizardRow.removeFromLeft (100));
        wizardRow.removeFromLeft (6);
        cancel.setBounds (wizardRow.removeFromLeft (120));

        r.removeFromTop (8);
        boardArea = r;
        const auto inner = boardInner();
        for (auto& s : slots)
        {
            const auto& si = boardSlotInfo (s->getSlot());
            s->setBounds ((int) ((float) inner.getX() + si.x * (float) inner.getWidth()),
                          (int) ((float) inner.getY() + si.y * (float) inner.getHeight()),
                          (int) (si.w * (float) inner.getWidth()),
                          (int) (si.h * (float) inner.getHeight()));
        }
    }

private:
    void startWizard()
    {
        engine.cancelLearn();
        doneMessage = {};
        notice = {};

        // Re-learn every switch from scratch: the old board bindings must not block the
        // switches they (maybe wrongly) captured. Cancel restores this snapshot.
        auto& m = engine.mapping();
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
            snapshot[(size_t) i] = m.getEntry (i).pack();
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
            if (m.getEntry (i).used && m.getEntry (i).boardSlot != BoardSlot::None)
                m.updateEntry (i, [] (MappingEntry& e) { e.valid = false; });

        step = 0;
        beginStep();
    }

    void beginStep()
    {
        const auto slot = (BoardSlot) step;
        stepEntry = engine.mapping().prepareEntry (boardSlotInfo (slot).defaultTarget, slot);
        if (stepEntry >= 0)
            engine.beginLearn (stepEntry, true);
        refresh();
    }

    void advance()
    {
        ++step;
        if (step >= kNumBoardSlots)
        {
            step = -1;
            engine.mapping().applyShortboardDefaults();
            doneMessage = "Setup complete - looper layout applied";
            onChanged();
            refresh();
            return;
        }
        beginStep();
    }

    Engine& engine;
    std::function<void()> onChanged;
    std::array<std::unique_ptr<SlotEditor>, kNumBoardSlots> slots;
    juce::TextButton wizardButton { "Run setup wizard" }, clearButton { "Clear board mappings" };
    juce::TextButton back { "Back" }, skip { "Skip" }, cancel { "Cancel wizard" };
    juce::Label prompt, info;
    juce::String doneMessage;
    juce::Rectangle<int> boardArea;
    int step = -1;
    int stepEntry = -1;
    juce::String notice;
    std::array<uint64_t, (size_t) MidiMapping::kMaxEntries> snapshot {};
};

//==============================================================================
class ActionRow : public juce::Component
{
public:
    ActionRow (Engine& e, Target t, std::function<void()> changed) : engine (e), target (t), onChanged (std::move (changed))
    {
        name.setText (targetName (target), juce::dontSendNotification);
        name.setFont (juce::Font (juce::FontOptions (16.0f, juce::Font::bold)));
        addAndMakeVisible (name);
        bindings.setFont (juce::Font (juce::FontOptions (14.0f)));
        addAndMakeVisible (bindings);

        mode.addItem ("momentary", 1);
        mode.addItem ("toggle", 2);
        mode.onChange = [this]
        {
            const auto idx = engine.mapping().findTargetEntry (target);
            if (idx >= 0)
            {
                engine.mapping().setTriggerMode (idx, mode.getSelectedId() == 2 ? TriggerMode::AnyChange : TriggerMode::Press);
                onChanged();
            }
        };
        addChildComponent (mode);

        learn.onClick = [this]
        {
            const auto idx = engine.mapping().prepareEntry (target, BoardSlot::None);
            if (idx < 0)
                return;
            if (engine.isLearning() && engine.getLearnEntry() == idx)
                engine.cancelLearn();
            else
                engine.beginLearn (idx, false);
        };
        clear.onClick = [this]
        {
            const auto idx = engine.mapping().findTargetEntry (target);
            if (idx >= 0)
            {
                if (engine.getLearnEntry() == idx)
                    engine.cancelLearn();
                engine.mapping().clearEntry (idx);
                onChanged();
            }
        };
        addAndMakeVisible (learn);
        addAndMakeVisible (clear);
    }

    void refresh()
    {
        auto& m = engine.mapping();
        const auto own = m.findTargetEntry (target);
        const bool learning = own >= 0 && engine.getLearnEntry() == own;

        juce::StringArray parts;
        MappingEntry ownEntry;
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
        {
            const auto e = m.getEntry (i);
            if (! (e.used && e.valid && e.target == target))
                continue;
            if (e.boardSlot == BoardSlot::None)
            {
                parts.add (e.binding.describe());
                ownEntry = e;
            }
            else
            {
                parts.add (e.binding.describe() + " [FBV " + juce::String (juce::CharPointer_UTF8 (boardSlotInfo (e.boardSlot).label)) + "]");
            }
        }
        bindings.setText (learning ? "press / move the control now..." : (parts.isEmpty() ? "-" : parts.joinIntoString (",  ")),
                          juce::dontSendNotification);
        bindings.setColour (juce::Label::textColourId, learning ? Palette::selected : Palette::text);
        learn.setButtonText (learning ? "Cancel" : "Learn");

        const bool showMode = ownEntry.valid && ! target.isContinuous() && ownEntry.binding.type == MidiBinding::Type::CC;
        mode.setVisible (showMode);
        mode.setSelectedId (ownEntry.binding.mode == TriggerMode::AnyChange ? 2 : 1, juce::dontSendNotification);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (6, 4);
        clear.setBounds (r.removeFromRight (70));
        r.removeFromRight (6);
        learn.setBounds (r.removeFromRight (80));
        r.removeFromRight (6);
        mode.setBounds (r.removeFromRight (120));
        r.removeFromRight (6);
        name.setBounds (r.removeFromLeft (280));
        bindings.setBounds (r);
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (Palette::panel);
        g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (2.0f), 6.0f);
    }

private:
    Engine& engine;
    Target target;
    std::function<void()> onChanged;
    juce::Label name, bindings;
    juce::ComboBox mode;
    juce::TextButton learn { "Learn" }, clear { "Clear" };
};

class ActionListView : public juce::Component
{
public:
    ActionListView (Engine& e, std::function<void()> changed)
    {
        for (int i = 0; i < kNumActions; ++i)
            rows.push_back (std::make_unique<ActionRow> (e, Target::action ((Action) i), changed));
        for (int i = 0; i < kNumContinuous; ++i)
            rows.push_back (std::make_unique<ActionRow> (e, Target::continuous ((Continuous) i), changed));
        for (auto& r : rows)
            content.addAndMakeVisible (*r);
        viewport.setViewedComponent (&content, false);
        viewport.setScrollBarsShown (true, false);
        addAndMakeVisible (viewport);
    }

    void refresh()
    {
        for (auto& r : rows)
            r->refresh();
    }

    void resized() override
    {
        viewport.setBounds (getLocalBounds().reduced (8));
        const int rowH = 44;
        content.setSize (viewport.getWidth() - viewport.getScrollBarThickness(), rowH * (int) rows.size());
        for (size_t i = 0; i < rows.size(); ++i)
            rows[i]->setBounds (0, (int) i * rowH, content.getWidth(), rowH);
    }

private:
    juce::Viewport viewport;
    juce::Component content;
    std::vector<std::unique_ptr<ActionRow>> rows;
};

//==============================================================================
MidiLearnPanel::MidiLearnPanel (Engine& e) : engine (e)
{
    auto changed = [this] { mappingChanged(); };
    board = std::make_unique<BoardView> (engine, changed);
    list = std::make_unique<ActionListView> (engine, changed);
    tabs.addTab ("FBV Shortboard MkII", Palette::panel, board.get(), false);
    tabs.addTab ("All actions", Palette::panel, list.get(), false);
    tabs.setTabBarDepth (36);
    addAndMakeVisible (tabs);

    status.setFont (juce::Font (juce::FontOptions (14.0f)));
    status.setColour (juce::Label::textColourId, Palette::recording);
    addAndMakeVisible (status);

    lastBlocks = engine.transport().blocksProcessed.load();
    startTimerHz (15);
}

MidiLearnPanel::~MidiLearnPanel()
{
    stopTimer();
    engine.cancelLearn();
}

void MidiLearnPanel::mappingChanged()
{
    board->refresh();
    list->refresh();
    if (onMappingChanged)
        onMappingChanged();
}

void MidiLearnPanel::timerCallback()
{
    Engine::Learned l {};
    bool any = false;
    while (engine.popLearned (l))
    {
        any = true;
        board->learned (l);
    }
    if (any && onMappingChanged)
        onMappingChanged();

    const auto hits = engine.transport().midiHits.load();
    if (hits != lastHits)
    {
        lastHits = hits;
        board->flashEntry (engine.transport().lastMidiEntry.load());
    }

    board->refresh();
    list->refresh();

    const auto blocks = engine.transport().blocksProcessed.load();
    idleTicks = blocks == lastBlocks ? idleTicks + 1 : 0;
    lastBlocks = blocks;
    status.setText (idleTicks > 8 ? "The audio device is not running: MIDI learn and footswitches need an active audio device (see Audio / Settings)."
                                  : juce::String(),
                    juce::dontSendNotification);
}

void MidiLearnPanel::paint (juce::Graphics& g)
{
    g.fillAll (Palette::background);
}

void MidiLearnPanel::resized()
{
    auto r = getLocalBounds();
    status.setBounds (r.removeFromBottom (24).reduced (10, 0));
    tabs.setBounds (r);
}
} // namespace lm
