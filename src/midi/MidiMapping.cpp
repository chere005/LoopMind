#include "MidiMapping.h"

#include <iterator>

namespace lm
{
MidiBinding MidiBinding::unpack (uint32_t v) noexcept
{
    MidiBinding b;
    const auto t = (uint8_t) ((v >> 13) & 0x07);
    b.type = t <= (uint8_t) Type::Mmc ? (Type) t : Type::None;
    b.channel = (uint8_t) ((v >> 8) & 0x1f);
    b.number = (uint8_t) ((v >> 1) & 0x7f);
    b.mode = (v & 1) == 1 ? TriggerMode::AnyChange : TriggerMode::Press;
    return b;
}

bool MidiBinding::identify (const uint8_t* data, int size, MidiBinding& out, int& value) noexcept
{
    if (size < 2)
        return false;

    // MMC: F0 7F <device id> 06 <command> F7, or the queue's compact { F4, 06, command }
    const auto mmc = [&out, &value] (uint8_t command)
    {
        if (command == 0 || command >= 0x7f)
            return false;
        out = { Type::Mmc, 1, command, TriggerMode::Press };
        value = 127;
        return true;
    };
    if (data[0] == 0xf0)
        return size >= 6 && data[1] == 0x7f && data[3] == 0x06 && mmc (data[4]);
    if (data[0] == kCompactMmcStatus)
        return size >= 3 && data[1] == 0x06 && mmc (data[2]);

    const auto status = (uint8_t) (data[0] & 0xf0);
    const auto channel = (uint8_t) ((data[0] & 0x0f) + 1);

    switch (status)
    {
        case 0xb0:
            if (size < 3) return false;
            out = { Type::CC, channel, (uint8_t) (data[1] & 0x7f), TriggerMode::Press };
            value = data[2] & 0x7f;
            return true;

        case 0x90:
            if (size < 3 || data[2] == 0) return false;   // note-off-as-velocity-0 is not a press
            out = { Type::Note, channel, (uint8_t) (data[1] & 0x7f), TriggerMode::Press };
            value = data[2] & 0x7f;
            return true;

        case 0xc0:
            out = { Type::Program, channel, (uint8_t) (data[1] & 0x7f), TriggerMode::Press };
            value = data[1] & 0x7f;
            return true;

        default:
            return false;
    }
}

juce::String MidiBinding::describe() const
{
    const auto ch = " ch" + juce::String (channel);
    switch (type)
    {
        case Type::CC:      return "CC " + juce::String (number) + ch + (mode == TriggerMode::AnyChange ? " toggle" : " momentary");
        case Type::Note:    return "Note " + juce::String (number) + ch;
        case Type::Program: return "PC " + juce::String (number) + ch;
        case Type::Mmc:
        {
            static const char* const names[] = { "", "Stop", "Play", "Deferred Play", "Fast Forward", "Rewind",
                                                 "Record", "Record Exit", "Record Pause", "Pause", "Eject", "Chase" };
            return "MMC " + (number < std::size (names) ? juce::String (names[number])
                                                        : juce::String::toHexString ((int) number));
        }
        case Type::None:    break;
    }
    return "-";
}

void MidiMapping::clearAll() noexcept
{
    for (auto& e : entries)
        e.store (0);
}

int MidiMapping::findTargetEntry (Target t) const noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
    {
        const auto e = getEntry (i);
        if (e.used && e.boardSlot == BoardSlot::None && e.target == t)
            return i;
    }
    return -1;
}

int MidiMapping::findBoardEntry (BoardSlot s) const noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
    {
        const auto e = getEntry (i);
        if (e.used && e.boardSlot == s)
            return i;
    }
    return -1;
}

int MidiMapping::prepareEntry (Target t, BoardSlot s) noexcept
{
    int idx = s == BoardSlot::None ? findTargetEntry (t) : findBoardEntry (s);

    if (idx < 0)
    {
        for (int i = 0; i < kMaxEntries; ++i)
            if (! getEntry (i).used) { idx = i; break; }

        if (idx < 0)
            return -1;

        MappingEntry e;
        e.used = true;
        e.target = t;
        e.boardSlot = s;
        if (s != BoardSlot::None)
        {
            e.fxTarget = defaultBoardTarget (s, BoardMode::Pedalboard);
            e.loopHold = defaultBoardHold (s, BoardMode::Loop);
            e.fxHold = defaultBoardHold (s, BoardMode::Pedalboard);
        }
        uint64_t expected = 0;
        if (entries[(size_t) idx].compare_exchange_strong (expected, e.pack()))
            return idx;
        return prepareEntry (t, s);   // the slot was taken meanwhile: search again
    }

    updateEntry (idx, [t] (MappingEntry& e) { e.target = t; });
    return idx;
}

void MidiMapping::setTriggerMode (int entry, TriggerMode m) noexcept
{
    updateEntry (entry, [m] (MappingEntry& e) { e.binding.mode = m; });
}

void MidiMapping::setTarget (int entry, Target t, BoardMode mode) noexcept
{
    updateEntry (entry, [t, mode] (MappingEntry& e)
    {
        if (mode == BoardMode::Loop || e.boardSlot == BoardSlot::None)
            e.target = t;
        else
            e.fxTarget = t;
    });
}

void MidiMapping::setHold (int entry, Action action, BoardMode mode) noexcept
{
    updateEntry (entry, [action, mode] (MappingEntry& e)
    {
        if (mode == BoardMode::Loop)
            e.loopHold = action;
        else
            e.fxHold = action;
    });
}

int MidiMapping::bind (Target t, MidiBinding b, BoardSlot s) noexcept
{
    const auto idx = prepareEntry (t, s);
    if (idx >= 0)
        updateEntry (idx, [b] (MappingEntry& e) { e.binding = b; e.valid = b.isValid(); });
    return idx;
}

void MidiMapping::applyShortboardDefault (BoardSlot slot) noexcept
{
    const auto idx = findBoardEntry (slot);
    if (idx < 0)
        return;

    updateEntry (idx, [slot] (MappingEntry& e)
    {
        if (! e.valid)
            return;
        e.target = defaultBoardTarget (slot, BoardMode::Loop);
        e.fxTarget = defaultBoardTarget (slot, BoardMode::Pedalboard);
        e.loopHold = defaultBoardHold (slot, BoardMode::Loop);
        e.fxHold = defaultBoardHold (slot, BoardMode::Pedalboard);
    });
}

void MidiMapping::applyShortboardDefaults() noexcept
{
    for (int s = 0; s < kNumBoardSlots; ++s)
        applyShortboardDefault ((BoardSlot) s);
}

bool MidiMapping::hasBoardBindings() const noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
    {
        const auto e = getEntry (i);
        if (e.used && e.valid && e.boardSlot != BoardSlot::None)
            return true;
    }
    return false;
}

MidiMapping::Snapshot MidiMapping::snapshot() const noexcept
{
    Snapshot s {};
    for (int i = 0; i < kMaxEntries; ++i)
        s[(size_t) i] = entries[(size_t) i].load();
    return s;
}

void MidiMapping::restore (const Snapshot& s) noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
        entries[(size_t) i].store (s[(size_t) i]);
}

void MidiMapping::closeBoardWizardEarly (const Snapshot& before, BoardSlot current) noexcept
{
    for (int s = 0; s < kNumBoardSlots; ++s)
    {
        const auto slot = (BoardSlot) s;
        const auto idx = findBoardEntry (slot);
        if (idx >= 0 && getEntry (idx).valid)
        {
            applyShortboardDefault (slot);   // captured in this run
            continue;
        }
        if (s < (int) current)
            continue;                        // skipped: stays unmapped

        // not reached yet: its previous binding comes back
        for (const auto packed : before)
        {
            const auto old = MappingEntry::unpack (packed);
            if (! (old.used && old.valid && old.boardSlot == slot))
                continue;
            if (isControlUsedByBoard (old.binding, idx))
                break;
            if (idx >= 0)
                setEntry (idx, old);
            else if (const auto fresh = prepareEntry (old.target, slot); fresh >= 0)
                setEntry (fresh, old);
            break;
        }
    }
}

bool MidiMapping::isControlUsed (const MidiBinding& b, int exceptEntry) const noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
    {
        if (i == exceptEntry)
            continue;
        const auto e = getEntry (i);
        if (e.used && e.valid && e.binding.sameControl (b))
            return true;
    }
    return false;
}

bool MidiMapping::isControlUsedByBoard (const MidiBinding& b, int exceptEntry) const noexcept
{
    for (int i = 0; i < kMaxEntries; ++i)
    {
        if (i == exceptEntry)
            continue;
        const auto e = getEntry (i);
        if (e.used && e.valid && e.boardSlot != BoardSlot::None && e.binding.sameControl (b))
            return true;
    }
    return false;
}

int MidiMapping::match (const uint8_t* data, int size, MidiMatch* out, int maxOut, BoardMode mode) const noexcept
{
    MidiBinding control;
    int value = 0;
    if (! MidiBinding::identify (data, size, control, value))
        return 0;

    int n = 0;
    const auto consider = [&] (int i, const MappingEntry& e)
    {
        if (! (e.used && e.valid && e.binding.sameControl (control)))
            return;

        const auto target = e.targetFor (mode);
        if (! target.isValid())
            return;

        if (target.isContinuous())
        {
            if (control.type == MidiBinding::Type::CC)
                out[n++] = { i, target, (float) value / 127.0f, e };
            return;
        }

        const auto released = control.type == MidiBinding::Type::CC && e.binding.mode == TriggerMode::Press
                           && value <= 63;
        if (released && e.boardSlot == BoardSlot::None)
            return;

        out[n++] = { i, target, 1.0f, e, released };
    };

    for (int i = 0; i < kMaxEntries && n < maxOut; ++i)
        consider (i, getEntry (i));

    // the built-in LoopMind profile, for slots no learned binding replaces
    if (n < maxOut && control.type == MidiBinding::Type::CC)
        if (const auto slot = FbvLoopMindProfile::slotFor (control.channel, control.number); slot != BoardSlot::None)
            consider (kFactoryBase + (int) slot, factoryEntry (slot));

    // the built-in FCB1010 profile (Program Change switches, CC pedals, channel 2)
    if (n < maxOut && (control.type == MidiBinding::Type::Program || control.type == MidiBinding::Type::CC))
        if (const auto row = Fcb1010Profile::rowFor (control.channel, control.type == MidiBinding::Type::Program, control.number); row >= 0)
            consider (kFcbBase + row, fcbFactoryEntry (row));
    return n;
}

MappingEntry MidiMapping::fcbFactoryEntry (int row) const noexcept
{
    MappingEntry e;
    if (row < 0 || row >= Fcb1010Profile::kNumRows)
        return e;

    const auto& r = Fcb1010Profile::kRows[row];
    e.used = true;
    e.binding = { r.program ? MidiBinding::Type::Program : MidiBinding::Type::CC, Fcb1010Profile::kChannel, r.number, TriggerMode::Press };
    e.target = r.target;
    e.fxTarget = r.target;
    e.loopHold = Action::Count;   // Program Change has no release: press only
    e.fxHold = Action::Count;
    const auto own = findTargetEntry (r.target);   // learned onto another control: the built-in one yields
    e.valid = ! isControlUsed (e.binding, -1) && ! (own >= 0 && getEntry (own).valid);
    return e;
}

bool MidiMapping::isFootControllerMessage (const uint8_t* data, int size) const noexcept
{
    MidiBinding control;
    int value = 0;
    if (! MidiBinding::identify (data, size, control, value))
        return false;
    if (control.type != MidiBinding::Type::Program && control.type != MidiBinding::Type::CC)
        return false;
    if (const auto row = Fcb1010Profile::rowFor (control.channel, control.type == MidiBinding::Type::Program, control.number);
        row >= 0 && fcbFactoryEntry (row).valid)
        return true;
    for (int i = 0; i < kMaxEntries; ++i)
        if (const auto e = getEntry (i); e.used && e.valid && e.boardSlot == BoardSlot::None
                                          && e.binding.sameControl (control) && Fcb1010Profile::isFcbTarget (e.target))
            return true;
    return false;
}

MappingEntry MidiMapping::factoryEntry (BoardSlot slot) const noexcept
{
    MappingEntry e;
    if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots)
        return e;

    e.used = true;
    e.boardSlot = slot;
    e.binding = { MidiBinding::Type::CC, FbvLoopMindProfile::kChannel, FbvLoopMindProfile::ccFor (slot), TriggerMode::Press };
    e.target = defaultBoardTarget (slot, BoardMode::Loop);
    e.fxTarget = defaultBoardTarget (slot, BoardMode::Pedalboard);
    e.loopHold = defaultBoardHold (slot, BoardMode::Loop);
    e.fxHold = defaultBoardHold (slot, BoardMode::Pedalboard);

    if (const auto own = findBoardEntry (slot); own >= 0)
    {
        const auto mine = getEntry (own);
        if (mine.valid)
            return e;   // a learned binding replaces the built-in one (valid stays false)
        e.target = mine.target;
        e.fxTarget = mine.fxTarget;
        e.loopHold = mine.loopHold;
        e.fxHold = mine.fxHold;
    }

    e.valid = ! isControlUsed (e.binding, -1);
    return e;
}

bool MidiMapping::slotHasBinding (BoardSlot slot) const noexcept
{
    if (const auto own = findBoardEntry (slot); own >= 0 && getEntry (own).valid)
        return true;
    return factoryEntry (slot).valid;
}

bool MidiMapping::isMapped (const uint8_t* data, int size) const noexcept
{
    MidiBinding control;
    int value = 0;
    if (! MidiBinding::identify (data, size, control, value))
        return false;
    if (isControlUsed (control, -1))
        return true;
    if (control.type == MidiBinding::Type::Program || control.type == MidiBinding::Type::CC)
        if (const auto row = Fcb1010Profile::rowFor (control.channel, control.type == MidiBinding::Type::Program, control.number);
            row >= 0 && fcbFactoryEntry (row).valid)
            return true;
    if (control.type != MidiBinding::Type::CC)
        return false;
    const auto slot = FbvLoopMindProfile::slotFor (control.channel, control.number);
    return slot != BoardSlot::None && factoryEntry (slot).valid;
}

static constexpr const char* kProfileId = "loopmind-13";
// loopmind-9 and older (LoopMind 5.0.0 and before): LOOPER's HOLD BANK DOWN switched the track
// press between MUTE and OVERDUB (TogglePressMode) and BANK UP had no LOOPER hold. A BANK DOWN
// still on that built-in pair (page-down tap, press-mode hold) takes HOLD redo; a BANK UP still on
// its page-up tap with no hold takes HOLD the scene switch (ToggleSceneSwitch, as HOLD FUNCTION 2).
// An edited tap or hold stays.
static constexpr const char* kBeforeBankHoldsProfileId = "loopmind-9";
// loopmind-8 and older (LoopMind 3.7.0 and before): HOLD PEDALBOARD A-D recalled preset 1-4 of
// the page (PagePreset1-4) and STOMP-REVERB had no hold. The preset holds move to STOMP-REVERB in
// both modes: an A-D PEDALBOARD hold still on its built-in preset goes (A-D switch on the press
// again), and a STOMP-REVERB stompbox (StompSwitch) with no hold in a mode gains HOLD preset 1-4.
// LOOPER's TAP tap and HOLD FUNCTION 2 swap: a TAP still on the scene-switch toggle
// (ToggleSceneSwitch) stops / plays all, a FUNCTION 2 LOOPER hold still on stop / play all
// (PlayStopAll) toggles the scene switch. An edited hold or tap stays.
static constexpr const char* kBeforePresetHoldsProfileId = "loopmind-8";
// loopmind-7 and older: BANK UP's LOOPER hold toggled A-D TRACKS / SCENES (it goes) and
// PEDALBOARD A-D had no hold (they took HOLD preset 1-4 in loopmind-8, since moved to
// STOMP-REVERB by the loopmind-9 rule above).
static constexpr const char* kBeforeSceneButtonsProfileId = "loopmind-7";
// loopmind-6 and older (LoopMind 2.4.0 and before): LOOPER's TAP was the two-tap delay time
// (TapDelay). Left on that built-in action it becomes the scene-switch toggle; an edited TAP stays.
// loopmind-5 and older: BANK DOWN had no LOOPER hold. Left on its built-in page-down tap, it
// gains the hold that switches the track press between MUTE and OVERDUB (TogglePressMode).
static constexpr const char* kBeforePressModeProfileId = "loopmind-5";
// loopmind-4 (LoopMind 1.0.2-1.1.0): the first PEDALBOARD layout (FUNCTION 1 records, hold
// undo; HOLD FUNCTION 2 stops / plays all; TAP the delay time). Learned entries still on those
// built-in PEDALBOARD actions move to the Logic layout (FUNCTION 1 / TAP stompboxes, HOLD
// FUNCTION 2 records); an edited action stays.
static constexpr const char* kBeforeLogicLayoutProfileId = "loopmind-4";
// loopmind-3 and older: the one-mode layout (BANK = FX banks, hold BANK pages A-D, FUNCTION 2
// = stop / play all, hold = A-D tracks / scenes, STOMP-REVERB = presets 1-4 of the bank) and
// an unreachable FX layout. Entries still on that layout's built-in actions move to the
// LOOPER / PEDALBOARD layout; an edited action stays.
static constexpr const char* kBeforeTwoModesProfileId = "loopmind-3";

namespace
{
Target oneModeTarget (BoardSlot slot, BoardMode mode) noexcept
{
    if (mode == BoardMode::Loop)
    {
        switch (slot)
        {
            case BoardSlot::BankUp:     return Target::action (Action::NextPresetBank);
            case BoardSlot::BankDown:   return Target::action (Action::PrevPresetBank);
            case BoardSlot::Function2:  return Target::action (Action::PlayStopAll);
            case BoardSlot::Stomp:      return Target::action (Action::RecallPreset1);
            case BoardSlot::Modulation: return Target::action (Action::RecallPreset2);
            case BoardSlot::Delay:      return Target::action (Action::RecallPreset3);
            case BoardSlot::Reverb:     return Target::action (Action::RecallPreset4);
            case BoardSlot::Tap:        return Target::action (Action::TapDelay);
            default:                    return defaultBoardTarget (slot, BoardMode::Loop);
        }
    }
    switch (slot)
    {
        case BoardSlot::A:          return Target::action (Action::RecallPreset1);
        case BoardSlot::B:          return Target::action (Action::RecallPreset2);
        case BoardSlot::C:          return Target::action (Action::RecallPreset3);
        case BoardSlot::D:          return Target::action (Action::RecallPreset4);
        case BoardSlot::BankUp:     return Target::action (Action::NextPresetBank);
        case BoardSlot::BankDown:   return Target::action (Action::PrevPresetBank);
        case BoardSlot::Function1:  return Target::action (Action::Cycle);
        case BoardSlot::Function2:  return Target::action (Action::ToggleBoardMode);
        case BoardSlot::Stomp:      return Target::action (Action::ToggleDrive);
        case BoardSlot::Modulation: return Target::action (Action::ToggleChorus);
        case BoardSlot::Delay:      return Target::action (Action::ToggleDelay);
        case BoardSlot::Reverb:     return Target::action (Action::ToggleReverb);
        case BoardSlot::Tap:        return Target::action (Action::TapDelay);
        case BoardSlot::ToeSwitch:  return Target::action (Action::ToggleFxExpression);
        case BoardSlot::ExpressionPedal:
        case BoardSlot::ExpressionPedal2: return Target::continuous (Continuous::FxExpression);
        case BoardSlot::ExpressionJack: return Target::continuous (Continuous::SelectedTrackVolume);
        case BoardSlot::None:
        case BoardSlot::Count: break;
    }
    return {};
}

/** The PEDALBOARD press / hold of LoopMind 1.0.2-1.1.0 (profile loopmind-4). */
Target firstPedalboardTarget (BoardSlot slot) noexcept
{
    switch (slot)
    {
        case BoardSlot::Function1: return Target::action (Action::Cycle);
        case BoardSlot::Tap:       return Target::action (Action::TapDelay);
        default:                   return defaultBoardTarget (slot, BoardMode::Pedalboard);
    }
}

Action firstPedalboardHold (BoardSlot slot) noexcept
{
    if (slot == BoardSlot::Function1) return Action::UndoLive; // loopmind-4 factory pair
    if (slot == BoardSlot::Function2) return Action::PlayStopAll;
    if (slot >= BoardSlot::Stomp && slot <= BoardSlot::D) return Action::Count;   // STOMP-REVERB, A-D: no hold
    return defaultBoardHold (slot, BoardMode::Pedalboard);
}

Action oneModeHold (BoardSlot slot, BoardMode mode) noexcept
{
    if (slot == BoardSlot::Tap) return Action::ShowTuner;
    if (slot == BoardSlot::Function2) return mode == BoardMode::Loop ? Action::ToggleSwitchMode : Action::ToggleBoardOverlay;
    if (slot == BoardSlot::Function1) return Action::Undo;
    if (mode == BoardMode::Loop && slot == BoardSlot::BankUp) return Action::PageSwitchesUp;
    if (mode == BoardMode::Loop && slot == BoardSlot::BankDown) return Action::PageSwitchesDown;
    if (mode == BoardMode::Loop && slot >= BoardSlot::A && slot <= BoardSlot::D)
        return (Action) ((int) Action::UndoTrack1 + (int) slot - (int) BoardSlot::A);
    return Action::Count;
}
} // namespace

// loopmind-2 and older: FUNCTION 1 was undo (hold redo), FUNCTION 2's hold the board view and
// BANK had no hold. Entries still on those built-in actions move to the current layout.
static constexpr const char* kBeforeSwitchModesProfileId = "loopmind-2";
// loopmind-1 settings may hold learned pedal / toe-switch overrides from when the volume
// pedal did not reach the input (often learned to work around it): they are dropped so the
// pedal is the input volume / wah again. Mappings learned after this are kept.
static constexpr const char* kPedalFixProfileId = "loopmind-1";

static juce::String boardSlotId (BoardSlot s)
{
    return s == BoardSlot::None ? juce::String() : juce::String (boardSlotInfo (s).id);
}

static Target targetFromId (const juce::String& id, bool& ok)
{
    ok = true;
    for (int i = 0; i < kNumActions; ++i)
        if (id == actionId ((Action) i))
            return Target::action ((Action) i);
    for (int i = 0; i < kNumContinuous; ++i)
        if (id == continuousId ((Continuous) i))
            return Target::continuous ((Continuous) i);
    ok = false;
    return {};
}

juce::var MidiMapping::toVar() const
{
    juce::Array<juce::var> list;
    for (int i = 0; i < kMaxEntries; ++i)
    {
        const auto e = getEntry (i);
        if (! e.used)
            continue;

        auto* o = new juce::DynamicObject();
        o->setProperty ("target", juce::String (targetId (e.target)));
        o->setProperty ("board", boardSlotId (e.boardSlot));
        if (e.boardSlot != BoardSlot::None)
        {
            o->setProperty ("fxTarget", targetId (e.fxTarget));
            o->setProperty ("loopHold", actionId (e.loopHold));
            o->setProperty ("fxHold", actionId (e.fxHold));
        }
        o->setProperty ("valid", e.valid);
        o->setProperty ("type", (int) e.binding.type);
        o->setProperty ("channel", (int) e.binding.channel);
        o->setProperty ("number", (int) e.binding.number);
        o->setProperty ("trigger", e.binding.mode == TriggerMode::AnyChange ? "anyChange" : "press");
        list.add (juce::var (o));
    }
    auto* settings = new juce::DynamicObject();
    settings->setProperty ("profile", kProfileId);
    settings->setProperty ("entries", juce::var (list));
    return juce::var (settings);
}

void MidiMapping::fromVar (const juce::var& v)
{
    clearAll();
    // a plain array is the format of the former two-mode layout: its board slots were learned
    // for another FBV preset and layout, so only its generic mappings are kept
    const bool legacy = v.isArray();
    const auto profile = v.getProperty ("profile", "").toString();
    const bool beforePedalFix = ! legacy && profile == kPedalFixProfileId;
    const bool beforeSwitchModes = ! legacy && (beforePedalFix || profile == kBeforeSwitchModesProfileId);
    const bool beforeTwoModes = ! legacy && (beforeSwitchModes || profile == kBeforeTwoModesProfileId);
    const bool beforeLogicLayout = ! legacy && ! beforeTwoModes && profile == kBeforeLogicLayoutProfileId;
    const bool beforeUndoA = ! legacy && profile != kProfileId;
    const bool beforeRecordA = beforeUndoA && profile != "loopmind-12";
    const bool beforeLoopTap = beforeRecordA && profile != "loopmind-11";
    const bool beforeBankHolds = beforeLoopTap && profile != "loopmind-10";
    const bool beforePresetHolds = beforeBankHolds && profile != kBeforeBankHoldsProfileId;
    const bool beforeSceneButtons = beforePresetHolds && profile != kBeforePresetHoldsProfileId;
    const bool beforeSceneSwitchTap = beforeSceneButtons && profile != kBeforeSceneButtonsProfileId;
    const bool beforePressMode = beforeLogicLayout || (! legacy && ! beforeTwoModes && profile == kBeforePressModeProfileId);
    const auto savedTarget = [beforeTwoModes] (BoardSlot slot, BoardMode mode)
    {
        return beforeTwoModes ? oneModeTarget (slot, mode) : defaultBoardTarget (slot, mode);
    };
    const auto savedHold = [beforeTwoModes] (BoardSlot slot, BoardMode mode)
    {
        return beforeTwoModes ? oneModeHold (slot, mode) : defaultBoardHold (slot, mode);
    };
    const auto* list = legacy ? v.getArray() : v.getProperty ("entries", {}).getArray();
    if (list == nullptr)
        return;

    int idx = 0;
    for (const auto& item : *list)
    {
        if (idx >= kMaxEntries)
            break;

        bool ok = false;
        const auto target = targetFromId (item.getProperty ("target", "").toString(), ok);
        if (! ok)
            continue;

        MappingEntry e;
        e.used = true;
        e.target = target;
        e.valid = (bool) item.getProperty ("valid", false);

        const auto boardId = item.getProperty ("board", "").toString();
        for (int s = 0; s < kNumBoardSlots; ++s)
            if (boardId == boardSlotInfo ((BoardSlot) s).id)
                e.boardSlot = (BoardSlot) s;
        if (legacy && (e.boardSlot != BoardSlot::None || boardId.isNotEmpty()))
            continue;

        if (e.boardSlot != BoardSlot::None)
        {
            const auto fxId = item.getProperty ("fxTarget", "").toString();
            e.fxTarget = targetFromId (fxId, ok);
            if (! ok || e.fxTarget.isContinuous() != boardSlotInfo (e.boardSlot).continuous)
                e.fxTarget = savedTarget (e.boardSlot, BoardMode::Pedalboard);

            const auto* object = item.getDynamicObject();
            const auto readHold = [&] (const juce::Identifier& key, BoardMode mode)
            {
                if (object == nullptr || ! object->hasProperty (key))
                    return savedHold (e.boardSlot, mode);
                bool validHold = false;
                const auto hold = targetFromId (item.getProperty (key, "").toString(), validHold);
                return validHold && ! hold.isContinuous() ? hold.getAction() : Action::Count;
            };
            e.loopHold = readHold ("loopHold", BoardMode::Loop);
            e.fxHold = readHold ("fxHold", BoardMode::Pedalboard);
        }

        e.binding.type = (MidiBinding::Type) juce::jlimit (0, (int) MidiBinding::Type::Mmc, (int) item.getProperty ("type", 0));
        e.binding.channel = (uint8_t) juce::jlimit (1, 16, (int) item.getProperty ("channel", 1));
        e.binding.number = (uint8_t) juce::jlimit (0, 127, (int) item.getProperty ("number", 0));
        e.binding.mode = item.getProperty ("trigger", "press").toString() == "anyChange" ? TriggerMode::AnyChange
                                                                                         : TriggerMode::Press;
        if (! e.binding.isValid())
            e.valid = false;

        if (beforePedalFix)
        {
            const bool pedalSlot = e.boardSlot == BoardSlot::ExpressionPedal || e.boardSlot == BoardSlot::ExpressionPedal2
                                || e.boardSlot == BoardSlot::ToeSwitch;
            const bool pedalCc = e.binding.type == MidiBinding::Type::CC && e.binding.channel == FbvLoopMindProfile::kChannel
                              && e.binding.number >= 33 && e.binding.number <= 35;
            if (pedalSlot || pedalCc)
                continue;
        }

        if (beforeSwitchModes)
        {
            if (e.boardSlot == BoardSlot::Function1 && e.target == Target::action (Action::Undo) && e.loopHold == Action::Redo)
            {
                e.target = oneModeTarget (BoardSlot::Function1, BoardMode::Loop);
                e.loopHold = oneModeHold (BoardSlot::Function1, BoardMode::Loop);
            }
            if (e.boardSlot == BoardSlot::Function2 && e.loopHold == Action::ToggleBoardOverlay)
                e.loopHold = oneModeHold (BoardSlot::Function2, BoardMode::Loop);
            if ((e.boardSlot == BoardSlot::BankUp || e.boardSlot == BoardSlot::BankDown) && e.loopHold == Action::Count
                 && e.target == oneModeTarget (e.boardSlot, BoardMode::Loop))
                e.loopHold = oneModeHold (e.boardSlot, BoardMode::Loop);
        }

        if (beforeSceneSwitchTap && e.boardSlot == BoardSlot::Tap && e.target == Target::action (Action::TapDelay))
            e.target = defaultBoardTarget (BoardSlot::Tap, BoardMode::Loop);   // TAP's old LOOPER default: the scene-switch toggle

        if (beforePressMode && e.boardSlot == BoardSlot::BankDown && e.loopHold == Action::Count
             && e.target == defaultBoardTarget (BoardSlot::BankDown, BoardMode::Loop))
            e.loopHold = defaultBoardHold (BoardSlot::BankDown, BoardMode::Loop);

        if (beforeTwoModes && e.boardSlot != BoardSlot::None)
        {
            // each mode on its former built-in action (press and hold) takes the new one
            for (const auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                const bool loop = mode == BoardMode::Loop;
                if ((loop ? e.target : e.fxTarget) != oneModeTarget (e.boardSlot, mode)
                     || (loop ? e.loopHold : e.fxHold) != oneModeHold (e.boardSlot, mode))
                    continue;
                (loop ? e.target : e.fxTarget) = defaultBoardTarget (e.boardSlot, mode);
                (loop ? e.loopHold : e.fxHold) = defaultBoardHold (e.boardSlot, mode);
            }
        }

        if (beforeLogicLayout && e.boardSlot != BoardSlot::None
             && e.fxTarget == firstPedalboardTarget (e.boardSlot) && e.fxHold == firstPedalboardHold (e.boardSlot))
        {
            // PEDALBOARD still on the 1.1.0 built-in press and hold: the Logic layout's
            e.fxTarget = defaultBoardTarget (e.boardSlot, BoardMode::Pedalboard);
            e.fxHold = defaultBoardHold (e.boardSlot, BoardMode::Pedalboard);
        }

        // Keep learned CCs and custom actions. Only replace the previous built-in pairs.
        if (beforeSceneButtons && e.boardSlot == BoardSlot::BankUp && e.loopHold == Action::ToggleSwitchMode
            && e.target == defaultBoardTarget (e.boardSlot, BoardMode::Loop))
            e.loopHold = Action::Count;

        // loopmind-9: the preset holds move from PEDALBOARD A-D to STOMP-REVERB (both modes)
        if (beforePresetHolds && e.boardSlot >= BoardSlot::A && e.boardSlot <= BoardSlot::D
            && e.fxHold == (Action) ((int) Action::PagePreset1 + (int) e.boardSlot - (int) BoardSlot::A))
            e.fxHold = defaultBoardHold (e.boardSlot, BoardMode::Pedalboard);   // none
        if (beforePresetHolds && e.boardSlot >= BoardSlot::Stomp && e.boardSlot <= BoardSlot::Reverb)
            for (const auto mode : { BoardMode::Loop, BoardMode::Pedalboard })
            {
                auto& hold = mode == BoardMode::Loop ? e.loopHold : e.fxHold;
                if (hold == Action::Count && e.targetFor (mode) == Target::action (Action::StompSwitch))
                    hold = defaultBoardHold (e.boardSlot, mode);   // preset 1-4 of the page
            }
        // loopmind-9: LOOPER TAP = stop / play all, HOLD FUNCTION 2 = the scene switch
        if (beforePresetHolds && e.boardSlot == BoardSlot::Tap && e.target == Target::action (Action::ToggleSceneSwitch))
            e.target = defaultBoardTarget (BoardSlot::Tap, BoardMode::Loop);
        if (beforePresetHolds && e.boardSlot == BoardSlot::Function2 && e.loopHold == Action::PlayStopAll)
            e.loopHold = defaultBoardHold (BoardSlot::Function2, BoardMode::Loop);

        // loopmind-10: LOOPER HOLD BANK DOWN = redo, HOLD BANK UP = the scene switch (built-in pairs only)
        if (beforeBankHolds && e.boardSlot == BoardSlot::BankDown && e.loopHold == Action::TogglePressMode
            && e.target == Target::action (Action::PageSwitchesDown))
            e.loopHold = defaultBoardHold (BoardSlot::BankDown, BoardMode::Loop);
        if (beforeBankHolds && e.boardSlot == BoardSlot::BankUp && e.loopHold == Action::Count
            && e.target == Target::action (Action::PageSwitchesUp))
            e.loopHold = defaultBoardHold (BoardSlot::BankUp, BoardMode::Loop);

        // Upgrade the old factory tap/hold pairs without changing learned CCs or LOOPER.
        if (beforeLoopTap && e.boardSlot == BoardSlot::BankUp && e.fxTarget == Target::action (Action::StompSwitch)
            && e.fxHold == Action::NextPreset)
            e.fxHold = Action::Count;
        if (beforeRecordA && e.fxHold == Action::Count)
        {
            if (e.boardSlot == BoardSlot::BankUp && profile == "loopmind-11" && e.fxTarget == Target::action (Action::Cycle))
                e.fxTarget = Target::action (Action::StompSwitch);
            if (e.boardSlot == BoardSlot::A && e.fxTarget == Target::action (Action::StompSwitch))
                e.fxTarget = Target::action (Action::Cycle);
        }
        if (beforeLoopTap && e.boardSlot == BoardSlot::Function2 && e.fxTarget == Target::action (Action::ToggleBoardMode)
            && e.fxHold == Action::Cycle)
            e.fxHold = Action::Count;
        if (beforeUndoA && e.boardSlot == BoardSlot::Function1)
        {
            if (e.target == Target::action (Action::AddTrack) && e.loopHold == Action::Undo)
                e.loopHold = Action::Count;
            if (e.fxTarget == Target::action (Action::StompSwitch) && e.fxHold == Action::UndoLive)
                e.fxHold = Action::Count;
        }
        if (beforeUndoA && e.boardSlot == BoardSlot::A && e.fxTarget == Target::action (Action::Cycle)
            && e.fxHold == Action::Count)
            e.fxHold = Action::UndoLive;
        setEntry (idx++, e);
    }
}

void MidiInputQueue::push (const uint8_t* data, int size) noexcept
{
    // MMC SysEx (Line 6's FBV-Default preset sends it from several switches) is kept in a
    // compact 3-byte form; other SysEx is not a footswitch message
    uint8_t compact[3] {};
    MidiBinding mmc;
    int ignored = 0;
    if (size > 3 && data[0] == 0xf0 && MidiBinding::identify (data, size, mmc, ignored))
    {
        compact[0] = kCompactMmcStatus;
        compact[1] = 0x06;
        compact[2] = mmc.number;
        data = compact;
        size = 3;
    }

    if (size <= 0 || size > 3)
        return;

    std::scoped_lock sl (producerLock);
    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
    {
        auto& m = items[(size_t) scope.startIndex1];
        m.size = (uint8_t) size;
        for (int i = 0; i < size; ++i)
            m.data[i] = data[i];
    }
}

bool MidiInputQueue::pop (RawMidi& m) noexcept
{
    const auto scope = fifo.read (1);
    if (scope.blockSize1 > 0)
    {
        m = items[(size_t) scope.startIndex1];
        return true;
    }
    return false;
}
} // namespace lm
