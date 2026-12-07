#pragma once

#include "Fcb1010Profile.h"
#include "FbvLoopMindProfile.h"
#include "FbvShortboard.h"
#include "MidiAction.h"

#include <juce_core/juce_core.h>
#include <array>
#include <atomic>
#include <mutex>

namespace lm
{
/** How a discrete CC mapping turns messages into presses. */
enum class TriggerMode : uint8_t
{
    Press,      // value > 63 is a press, <= 63 is a release (momentary switches)
    AnyChange   // every message on that CC is one press (toggle switches: 127/0/127...)
};

/** Status byte of the compact 3-byte form MidiInputQueue stores an MMC SysEx in
    ({ kCompactMmcStatus, 0x06, command }). 0xF4 is an undefined System Common status, so no
    device sends it. */
constexpr uint8_t kCompactMmcStatus = 0xf4;

/** One controller binding: a CC, Note or Program Change on a channel, or an MMC command.
    MMC (MIDI Machine Control, SysEx F0 7F <device> 06 <command> F7) is what Line 6's
    "FBV-Default" preset makes several Shortboard switches send. */
struct MidiBinding
{
    enum class Type : uint8_t { None, CC, Note, Program, Mmc };

    Type type = Type::None;
    uint8_t channel = 0;   // 1..16
    uint8_t number = 0;    // CC / note / program number
    TriggerMode mode = TriggerMode::Press;

    bool isValid() const noexcept { return type != Type::None; }

    /** Same physical control (ignores trigger mode). */
    bool sameControl (const MidiBinding& o) const noexcept
    {
        return type == o.type && channel == o.channel && number == o.number;
    }

    uint32_t pack() const noexcept
    {
        return ((uint32_t) type << 13) | ((uint32_t) channel << 8) | ((uint32_t) number << 1) | (uint32_t) mode;
    }

    static MidiBinding unpack (uint32_t v) noexcept;

    /** Identify the control a raw message comes from (CC with any value, Note On with
        velocity > 0, Program Change, an MMC command as raw SysEx or in the compact queue
        form). Returns false for anything else. `value` receives the CC value / velocity /
        program (127 for MMC). */
    static bool identify (const uint8_t* data, int size, MidiBinding& out, int& value) noexcept;

    juce::String describe() const;
};

/** One row of the mapping table. */
struct MappingEntry
{
    bool valid = false;            // has a captured binding
    MidiBinding binding;
    Target target;
    BoardSlot boardSlot = BoardSlot::None;
    bool used = false;             // entry allocated (may still be waiting for learn)

    Target fxTarget;
    Action loopHold = Action::Count;
    Action fxHold = Action::Count;

    Target targetFor (BoardMode mode) const noexcept
    {
        return boardSlot != BoardSlot::None && mode == BoardMode::Pedalboard ? fxTarget : target;
    }

    Action holdFor (BoardMode mode) const noexcept
    {
        return mode == BoardMode::Pedalboard ? fxHold : loopHold;
    }

    bool supportsHold() const noexcept
    {
        return boardSlot != BoardSlot::None && binding.type == MidiBinding::Type::CC
             && binding.mode == TriggerMode::Press && ! target.isContinuous();
    }

    uint64_t pack() const noexcept
    {
        if (! used)
            return 0;

        return ((uint64_t) used << 55) | ((uint64_t) valid << 54)
             | ((uint64_t) (uint8_t) fxHold << 46) | ((uint64_t) (uint8_t) loopHold << 38)
             | ((uint64_t) (uint8_t) ((int) boardSlot + 1) << 32)
             | ((uint64_t) fxTarget.code << 24) | ((uint64_t) target.code << 16) | binding.pack();
    }

    static MappingEntry unpack (uint64_t v) noexcept
    {
        MappingEntry e;
        if (v == 0)
            return e;

        e.used = ((v >> 55) & 1) != 0;
        e.valid = ((v >> 54) & 1) != 0;
        e.fxHold = (Action) ((v >> 46) & 0xff);
        e.loopHold = (Action) ((v >> 38) & 0xff);
        e.boardSlot = (BoardSlot) ((int) ((v >> 32) & 0x3f) - 1);
        e.fxTarget.code = (uint8_t) ((v >> 24) & 0xff);
        e.target.code = (uint8_t) ((v >> 16) & 0xff);
        e.binding = MidiBinding::unpack ((uint32_t) (v & 0xffffu));
        return e;
    }
};

/** Result of matching a MIDI message against the table (audio thread). */
struct MidiMatch
{
    int entry = -1;
    Target target;
    float value = 0.0f;   // continuous targets: 0..1
    MappingEntry mapping;
    bool released = false;
};

/** Fixed-size mapping table. Entries are atomics so the audio thread can read them (and
    write the one being learned) without locks. Every read-modify-write (message thread
    edits and the audio thread's learn) is a compare-and-swap loop, so an edit made while
    a control is being learned can never overwrite the freshly learned binding. */
class MidiMapping
{
public:
    static constexpr int kMaxEntries = 96;

    MidiMapping()                                    { clearAll(); }

    /** Built-in LoopMind board profile entries live after the table: entry kFactoryBase + slot
        (see factoryEntry). They are never stored or saved. */
    static constexpr int kFactoryBase = kMaxEntries;
    /** The FCB1010 profile (Fcb1010Profile.h) follows the FBV's: entry kFcbBase + row. */
    static constexpr int kFcbBase = kFactoryBase + kNumBoardSlots;
    static constexpr bool isFactoryIndex (int i) noexcept { return i >= kFactoryBase && i < kFcbBase + Fcb1010Profile::kNumRows; }

    MappingEntry getEntry (int i) const noexcept
    {
        if (i >= kFactoryBase)
        {
            if (i >= kFcbBase)
                return isFactoryIndex (i) ? fcbFactoryEntry (i - kFcbBase) : MappingEntry {};
            return factoryEntry ((BoardSlot) (i - kFactoryBase));
        }
        return MappingEntry::unpack (entries[(size_t) i].load());
    }

    /** The built-in LoopMind-profile binding of a board slot (FbvLoopMindProfile.h). Its
        action and holds are the slot's own entry when it has one without a captured binding
        (an action edited in the MIDI panel), otherwise the default layout. It is `valid`
        (active) only while no learned binding replaces it: the slot has no valid entry of
        its own and no valid entry uses the same CC. */
    MappingEntry factoryEntry (BoardSlot slot) const noexcept;

    /** The built-in FCB1010 binding of a profile row (Fcb1010Profile::kRows). `valid` (active)
        only while no learned binding replaces it: some valid entry uses the same control, or
        one of the row's own target was learned onto another control. */
    MappingEntry fcbFactoryEntry (int row) const noexcept;

    /** Is the message one the FCB1010 plays: from a row of its profile that is active, or from a
        learned binding of one of its targets? MidiInputRouter sends such a message from any
        non-FBV port (the FCB is on the audio interface's MIDI In) to the engine instead of
        the keyboards. Thread safe (reads atomics). */
    bool isFootControllerMessage (const uint8_t* data, int size) const noexcept;

    /** Does a slot respond to anything (its own learned binding or the built-in one)? */
    bool slotHasBinding (BoardSlot slot) const noexcept;

    /** Is the message from a control that any entry (or the built-in profile) maps?
        Thread safe (reads atomics); MidiInputRouter calls it on MIDI device threads. */
    bool isMapped (const uint8_t* data, int size) const noexcept;
    void setEntry (int i, const MappingEntry& e) noexcept { entries[(size_t) i].store (e.pack()); }

    /** Atomic read-modify-write of one entry: f (MappingEntry&) is retried until the entry
        did not change underneath it. Returns the entry as stored. */
    template <typename F>
    MappingEntry updateEntry (int i, F&& f) noexcept
    {
        auto& a = entries[(size_t) i];
        auto old = a.load();
        for (;;)
        {
            auto e = MappingEntry::unpack (old);
            f (e);
            if (a.compare_exchange_weak (old, e.pack()))
                return e;
        }
    }
    void clearEntry (int i) noexcept                 { entries[(size_t) i].store (0); }
    void clearAll() noexcept;

    // ---- message thread helpers
    /** Entry for a generic (non-board) target, or -1. */
    int findTargetEntry (Target t) const noexcept;
    /** Entry for a board slot, or -1. */
    int findBoardEntry (BoardSlot s) const noexcept;
    /** Find or allocate an entry for (target, boardSlot); returns -1 if the table is full. */
    int prepareEntry (Target t, BoardSlot s) noexcept;
    void setTriggerMode (int entry, TriggerMode m) noexcept;
    void setTarget (int entry, Target t, BoardMode mode = BoardMode::Loop) noexcept;
    void setHold (int entry, Action action, BoardMode mode) noexcept;

    /** Convenience used by tests and code: bind a target directly. */
    int bind (Target t, MidiBinding b, BoardSlot s = BoardSlot::None) noexcept;

    /** Apply the default looper layout to the board slots that already have a captured
        binding (never invents CC numbers). */
    void applyShortboardDefaults() noexcept;
    void applyShortboardDefault (BoardSlot slot) noexcept;

    /** Is any board slot captured (learned)? The built-in profile does not count. */
    bool hasBoardBindings() const noexcept;

    using Snapshot = std::array<uint64_t, (size_t) kMaxEntries>;
    Snapshot snapshot() const noexcept;
    void restore (const Snapshot& s) noexcept;

    /** The setup wizard was closed before its last step. `before` is the table as it was
        when the wizard started and `current` the slot it was asking for. Slots captured in
        this run get the default layout; slots the wizard had not reached get their previous
        binding back, unless that control now belongs to another board slot. Slots the user
        skipped have no learned binding, as after the last step (the built-in LoopMind
        profile binding applies to them again). */
    void closeBoardWizardEarly (const Snapshot& before, BoardSlot current) noexcept;

    /** Is any valid entry other than `exceptEntry` bound to this control? */
    bool isControlUsed (const MidiBinding& b, int exceptEntry) const noexcept;
    /** Same, counting only board-slot entries. */
    bool isControlUsedByBoard (const MidiBinding& b, int exceptEntry) const noexcept;

    // ---- audio thread
    int match (const uint8_t* data, int size, MidiMatch* out, int maxOut, BoardMode mode) const noexcept;

    /** Settings form: { "profile": "loopmind-4", "entries": [ ... ] }. fromVar also reads the
        older plain array; its board-slot entries (learned for an early layout and the
        FBV-Default preset) are dropped so the built-in LoopMind profile takes over, and its
        generic mappings are kept. Board entries of loopmind-3 and older still on the one-mode
        layout's built-in actions move to the LOOPER / PEDALBOARD layout per mode. */
    juce::var toVar() const;
    void fromVar (const juce::var& v);

private:
    std::array<std::atomic<uint64_t>, (size_t) kMaxEntries> entries;
};

/** A Line 6 FBV foot controller port ("FBV Shortboard Mk II", "MIDIIN2 (FBV Shortboard Mk II)", ...). */
inline bool isFbvDeviceName (const juce::String& name)
{
    return name.containsIgnoreCase ("FBV");
}

inline juce::String fbvPresetHintText()
{
    return juce::String::fromUTF8 ("FBV is not on the LoopMind preset \xe2\x80\x94 load LoopMind.fbv in FBV Control");
}

/** Status-bar hint when an FBV sends something no mapping (and not the built-in LoopMind
    profile) understands: the board is not on the LoopMind preset. Empty when nothing to say.
    Never opens a dialog. */
inline juce::String fbvPresetHint (const juce::String& portName, const uint8_t* data, int size, const MidiMapping& mapping)
{
    if (! isFbvDeviceName (portName))
        return {};
    MidiBinding control;
    int value = 0;
    if (! MidiBinding::identify (data, size, control, value) || mapping.isMapped (data, size))
        return {};
    return fbvPresetHintText();
}

/** Raw short MIDI message. */
struct RawMidi
{
    uint8_t data[3] {};
    uint8_t size = 0;
};

/** MIDI device threads -> audio thread queue. The consumer (audio thread) never locks;
    producers are serialised with a mutex because several devices may call back on
    different threads. Short messages are stored as they are; an MMC SysEx is stored in its
    compact form (see kCompactMmcStatus); any other SysEx is dropped. */
class MidiInputQueue
{
public:
    void push (const uint8_t* data, int size) noexcept;
    bool pop (RawMidi& m) noexcept;

private:
    std::mutex producerLock;
    juce::AbstractFifo fifo { 512 };
    std::array<RawMidi, 512> items {};
};
} // namespace lm
