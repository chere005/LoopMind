#include "MidiLearnPanel.h"
#include "FbvBoard.h"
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
        binding.setFont (uiFont (14.0f));
        binding.setJustificationType (juce::Justification::centred);
        addAndMakeVisible (binding);

        MidiLearnPanel::fillTargetCombo (target, boardSlotInfo (slot).continuous);
        target.setTooltip ("Press action for this mode");
        target.onChange = [this]
        {
            const Target selected { (uint8_t) (target.getSelectedId() - 1) };
            if (const auto idx = ensureEntry(); idx >= 0)
            {
                engine.mapping().setTarget (idx, selected, boardMode);
                if (onChanged) onChanged();
            }
        };
        addAndMakeVisible (target);

        hold.addItem ("No hold action", kNumActions + 1);
        hold.addSeparator();
        for (int i = 0; i < kNumActions; ++i)
            hold.addItem (actionName ((Action) i), i + 1);
        hold.setTooltip ("Action after a 600 ms momentary press");
        hold.onChange = [this]
        {
            if (const auto idx = ensureEntry(); idx >= 0)
            {
                engine.mapping().setHold (idx, (Action) (hold.getSelectedId() - 1), boardMode);
                if (onChanged) onChanged();
            }
        };
        addChildComponent (hold);

        trigger.addItem ("Momentary", 1);
        trigger.addItem ("Toggle", 2);
        trigger.setTooltip ("Holds require momentary CC switches.");
        trigger.onChange = [this]
        {
            const auto idx = engine.mapping().findBoardEntry (slot);
            if (idx >= 0)
            {
                engine.mapping().setTriggerMode (idx, trigger.getSelectedId() == 2 ? TriggerMode::AnyChange : TriggerMode::Press);
                if (onChanged) onChanged();
            }
        };
        addChildComponent (trigger);

        learn.onClick = [this]
        {
            const auto idx = ensureEntry();
            if (idx < 0)
                return;
            if (engine.getLearnEntry() == idx)
                engine.cancelLearn();
            else
                engine.beginLearn (idx);
        };
        addAndMakeVisible (learn);
        refresh (BoardMode::Loop, false);
    }

    void refresh (BoardMode mode, bool wizard)
    {
        boardMode = mode;
        const auto idx = engine.mapping().findBoardEntry (slot);
        const auto entry = idx >= 0 ? engine.mapping().getEntry (idx) : MappingEntry {};
        const bool learning = idx >= 0 && engine.getLearnEntry() == idx;
        auto bound = MidiLearnPanel::bindingText (entry);
        if (! entry.valid)
            if (const auto builtIn = engine.mapping().factoryEntry (slot); builtIn.valid)
                bound = "CC " + juce::String ((int) builtIn.binding.number) + " (LoopMind preset)";
        binding.setText (learning ? "Press it now..." : bound, juce::dontSendNotification);
        binding.setColour (juce::Label::textColourId, learning ? Palette::selected : Palette::textDim);
        learn.setButtonText (learning ? "Cancel" : "Learn");

        const auto mapped = entry.used ? entry.targetFor (boardMode) : defaultBoardTarget (slot, boardMode);
        const auto held = entry.used ? entry.holdFor (boardMode) : defaultBoardHold (slot, boardMode);
        target.setSelectedId (mapped.code + 1, juce::dontSendNotification);
        hold.setSelectedId ((int) held + 1, juce::dontSendNotification);
        hold.setVisible (! mapped.isContinuous());
        hold.setEnabled (! wizard && (! entry.valid || entry.supportsHold()));

        const auto showTrigger = entry.valid && ! mapped.isContinuous() && entry.binding.type == MidiBinding::Type::CC;
        if (showTrigger != trigger.isVisible())
        {
            trigger.setVisible (showTrigger);
            resized();
        }
        trigger.setSelectedId (entry.binding.mode == TriggerMode::AnyChange ? 2 : 1, juce::dontSendNotification);
        setEnabled (! wizard);
    }

    void resized() override
    {
        auto r = getLocalBounds().reduced (9, 7);
        r.removeFromTop (27); // physical switch label, drawn by the shared board
        binding.setBounds (r.removeFromTop (19));
        r.removeFromTop (3);

        const auto rows = hold.isVisible() ? 3 : 2;
        const auto controlHeight = juce::jlimit (12, 31, (r.getHeight() - 3 * (rows - 1)) / rows);
        target.setBounds (r.removeFromTop (controlHeight));
        if (hold.isVisible())
        {
            r.removeFromTop (3);
            hold.setBounds (r.removeFromTop (controlHeight));
        }
        r.removeFromTop (3);
        auto input = r.removeFromTop (controlHeight);
        learn.setBounds (input.removeFromRight (trigger.isVisible() ? input.getWidth() / 2 : input.getWidth()));
        trigger.setBounds (input.withTrimmedRight (2));
    }

    BoardSlot getSlot() const { return slot; }

private:
    int ensureEntry()
    {
        auto& mapping = engine.mapping();
        if (const auto existing = mapping.findBoardEntry (slot); existing >= 0)
            return existing;
        return mapping.prepareEntry (defaultBoardTarget (slot, BoardMode::Loop), slot);
    }

    Engine& engine;
    const BoardSlot slot;
    std::function<void()> onChanged;
    BoardMode boardMode = BoardMode::Loop;
    juce::Label binding;
    juce::ComboBox target, hold, trigger;
    juce::TextButton learn { "Learn" };
};

//==============================================================================
class BoardView : public juce::Component
{
public:
    BoardView (Engine& e, std::function<void()> changed)
        : engine (e), onChanged (std::move (changed)), diagram (engine, true)
    {
        addAndMakeVisible (diagram);
        loop.onClick = [this] { mode = BoardMode::Loop; refresh(); };
        fx.onClick = [this] { mode = BoardMode::Fx; refresh(); };
        // one layout: the former LOOP / FX switch stays hidden
        addChildComponent (loop);
        addChildComponent (fx);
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

        prompt.setFont (uiFont (27.0f, true));
        prompt.setColour (juce::Label::textColourId, Palette::selected);
        prompt.setJustificationType (juce::Justification::centredLeft);
        addAndMakeVisible (prompt);
        info.setFont (uiFont (15.0f));
        info.setColour (juce::Label::textColourId, Palette::textDim);
        info.setJustificationType (juce::Justification::topLeft);
        addAndMakeVisible (info);

        back.onClick = [this] { if (step > 0) { --step; beginStep(); } };
        skip.onClick = [this] { engine.cancelLearn(); advance(); };
        cancel.onClick = [this]
        {
            engine.cancelLearn();
            // leave the mapping exactly as it was before the wizard
            engine.mapping().restore (snapshot);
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
        loop.setEnabled (! wizard);
        fx.setEnabled (! wizard);
        const auto shownMode = wizard ? BoardMode::Loop : mode;
        loop.setToggleState (shownMode == BoardMode::Loop, juce::dontSendNotification);
        fx.setToggleState (shownMode == BoardMode::Fx, juce::dontSendNotification);
        diagram.setMode (shownMode);
        diagram.setHighlighted (wizard ? (BoardSlot) step : BoardSlot::None);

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
            info.setText ("Nothing to set up: with the LoopMind preset loaded in FBV Control every switch sends its "
                          "own CC (shown on each switch) and works as labelled. Learn a switch only to use another "
                          "binding; \"Use the LoopMind preset\" forgets every learned switch. Momentary switches "
                          "support a 600 ms hold.",
                          juce::dontSendNotification);
        }

        for (auto& slot : slots)
            slot->refresh (shownMode, wizard);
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

    void paint (juce::Graphics& g) override { g.fillAll (Palette::background); }

    void resized() override
    {
        auto r = getLocalBounds().reduced (10);
        auto head = r.removeFromTop (136);
        auto buttons = head.removeFromRight (230);
        wizardButton.setBounds (buttons.removeFromTop (34));
        buttons.removeFromTop (6);
        clearButton.setBounds (buttons.removeFromTop (30));
        buttons.removeFromTop (6);
        auto modes = buttons.removeFromTop (28);
        loop.setBounds (modes.removeFromLeft (modes.getWidth() / 2).withTrimmedRight (3));
        fx.setBounds (modes.withTrimmedLeft (3));
        prompt.setBounds (head.removeFromTop (36));
        auto wizardRow = head.removeFromBottom (32);
        info.setBounds (head);
        back.setBounds (wizardRow.removeFromLeft (100));
        wizardRow.removeFromLeft (6);
        skip.setBounds (wizardRow.removeFromLeft (100));
        wizardRow.removeFromLeft (6);
        cancel.setBounds (wizardRow.removeFromLeft (120));

        r.removeFromTop (8);
        diagram.setBounds (r);
        for (auto& slot : slots)
            slot->setBounds (diagram.slotBounds (slot->getSlot()).translated (r.getX(), r.getY()));
    }

    bool isWizardRunning() const { return step >= 0; }

    /** The window closes mid-wizard: keep what was captured, give unreached switches their
        old bindings back (closing must not silently wipe a working board). */
    void closeWizard()
    {
        if (step < 0)
            return;
        engine.cancelLearn();
        engine.mapping().closeBoardWizardEarly (snapshot, (BoardSlot) step);
        step = -1;
    }

    void startWizard (const juce::String& reason = {})
    {
        engine.cancelLearn();
        doneMessage = {};
        notice = reason;

        // Re-learn every switch from scratch: the old board bindings must not block the
        // switches they (maybe wrongly) captured. Cancel restores this snapshot.
        auto& m = engine.mapping();
        snapshot = m.snapshot();
        for (int i = 0; i < MidiMapping::kMaxEntries; ++i)
            if (m.getEntry (i).used && m.getEntry (i).boardSlot != BoardSlot::None)
                m.updateEntry (i, [] (MappingEntry& e) { e.valid = false; });

        step = 0;
        beginStep();
    }

private:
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
            juce::StringArray noHolds;
            for (int i = 0; i < kNumBoardSlots; ++i)
            {
                const auto slot = (BoardSlot) i;
                const auto index = engine.mapping().findBoardEntry (slot);
                if (index < 0)
                    continue;
                const auto entry = engine.mapping().getEntry (index);
                if (entry.valid && ! entry.supportsHold()
                     && (entry.loopHold != Action::Count || entry.fxHold != Action::Count))
                    noHolds.add (juce::String (juce::CharPointer_UTF8 (boardSlotInfo (slot).label)));
            }
            doneMessage = noHolds.isEmpty() ? "Setup complete" : "Holds disabled: " + noHolds.joinIntoString (", ");
            // the new layout is the LOOP layout: a board left in FX mode (FUNCTION 2 pressed
            // earlier) would make A-D recall presets instead of recording
            if (engine.fbv().mode() == BoardMode::Fx)
                engine.postAction (Action::ToggleBoardMode);
            onChanged();
            refresh();
            return;
        }
        beginStep();
    }

    Engine& engine;
    std::function<void()> onChanged;
    FbvBoardDiagram diagram;
    BoardMode mode = BoardMode::Loop;
    std::array<std::unique_ptr<SlotEditor>, kNumBoardSlots> slots;
    juce::TextButton loop { "LOOP" }, fx { "FX" };
    juce::TextButton wizardButton { "Learn every switch..." }, clearButton { "Use the LoopMind preset" };
    juce::TextButton back { "Back" }, skip { "Skip" }, cancel { "Cancel wizard" };
    juce::Label prompt, info;
    juce::String doneMessage;
    int step = -1;
    int stepEntry = -1;
    juce::String notice;
    MidiMapping::Snapshot snapshot {};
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
            if (! (e.used && e.valid))
                continue;
            if (e.boardSlot == BoardSlot::None)
            {
                if (e.target == target)
                {
                    parts.add (e.binding.describe());
                    ownEntry = e;
                }
                continue;
            }

            const auto label = juce::String (juce::CharPointer_UTF8 (boardSlotInfo (e.boardSlot).label));
            for (const auto boardMode : { BoardMode::Loop, BoardMode::Fx })
            {
                const auto modeName = boardMode == BoardMode::Loop ? " LOOP]" : " FX]";
                if (e.targetFor (boardMode) == target)
                    parts.add (e.binding.describe() + " [" + label + modeName);
                if (! target.isContinuous() && e.supportsHold() && e.holdFor (boardMode) == target.getAction())
                    parts.add (e.binding.describe() + " [hold " + label + modeName);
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

    // a learn that finished after the last timer tick is already in the table: just drain
    Engine::Learned l {};
    bool changed = false;
    while (engine.popLearned (l))
        changed = true;

    engine.cancelLearn();
    if (board->isWizardRunning())
    {
        board->closeWizard();
        changed = true;
    }
    if (changed && onMappingChanged)
        onMappingChanged();   // persist now, not only at quit
}

void MidiLearnPanel::startBoardWizard (const juce::String& reason)
{
    tabs.setCurrentTabIndex (0);
    board->startWizard (reason);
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
