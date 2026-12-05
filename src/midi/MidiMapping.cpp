#include "MidiMapping.h"

namespace lm
{
MidiBinding MidiBinding::unpack (uint32_t v) noexcept
{
    MidiBinding b;
    const auto t = (uint8_t) ((v >> 13) & 0x03);
    b.type = t <= (uint8_t) Type::Program ? (Type) t : Type::None;
    b.channel = (uint8_t) ((v >> 8) & 0x1f);
    b.number = (uint8_t) ((v >> 1) & 0x7f);
    b.mode = (v & 1) == 1 ? TriggerMode::AnyChange : TriggerMode::Press;
    return b;
}

bool MidiBinding::identify (const uint8_t* data, int size, MidiBinding& out, int& value) noexcept
{
    if (size < 2)
        return false;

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
            e.fxTarget = defaultBoardTarget (s, BoardMode::Fx);
            e.loopHold = defaultBoardHold (s, BoardMode::Loop);
            e.fxHold = defaultBoardHold (s, BoardMode::Fx);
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

void MidiMapping::applyShortboardDefaults() noexcept
{
    for (int s = 0; s < kNumBoardSlots; ++s)
    {
        const auto idx = findBoardEntry ((BoardSlot) s);
        if (idx < 0)
            continue;

        updateEntry (idx, [s] (MappingEntry& e)
        {
            if (! e.valid)
                return;
            const auto slot = (BoardSlot) s;
            e.target = defaultBoardTarget (slot, BoardMode::Loop);
            e.fxTarget = defaultBoardTarget (slot, BoardMode::Fx);
            e.loopHold = defaultBoardHold (slot, BoardMode::Loop);
            e.fxHold = defaultBoardHold (slot, BoardMode::Fx);
        });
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
    for (int i = 0; i < kMaxEntries && n < maxOut; ++i)
    {
        const auto e = getEntry (i);
        if (! (e.used && e.valid && e.binding.sameControl (control)))
            continue;

        const auto target = e.targetFor (mode);
        if (! target.isValid())
            continue;

        if (target.isContinuous())
        {
            if (control.type != MidiBinding::Type::CC)
                continue;
            out[n++] = { i, target, (float) value / 127.0f, e };
            continue;
        }

        const auto released = control.type == MidiBinding::Type::CC && e.binding.mode == TriggerMode::Press
                           && value <= 63;
        if (released && e.boardSlot == BoardSlot::None)
            continue;

        out[n++] = { i, target, 1.0f, e, released };
    }
    return n;
}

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
    return juce::var (list);
}

void MidiMapping::fromVar (const juce::var& v)
{
    clearAll();
    const auto* list = v.getArray();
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

        if (e.boardSlot != BoardSlot::None)
        {
            const auto fxId = item.getProperty ("fxTarget", "").toString();
            e.fxTarget = targetFromId (fxId, ok);
            if (! ok || e.fxTarget.isContinuous() != boardSlotInfo (e.boardSlot).continuous)
                e.fxTarget = defaultBoardTarget (e.boardSlot, BoardMode::Fx);

            const auto* object = item.getDynamicObject();
            const auto readHold = [&] (const juce::Identifier& key, BoardMode mode)
            {
                if (object == nullptr || ! object->hasProperty (key))
                    return defaultBoardHold (e.boardSlot, mode);
                bool validHold = false;
                const auto hold = targetFromId (item.getProperty (key, "").toString(), validHold);
                return validHold && ! hold.isContinuous() ? hold.getAction() : Action::Count;
            };
            e.loopHold = readHold ("loopHold", BoardMode::Loop);
            e.fxHold = readHold ("fxHold", BoardMode::Fx);

            if (fxId.isEmpty() && e.boardSlot == BoardSlot::Function2 && e.target.getAction() == Action::Redo)
                e.target = defaultBoardTarget (e.boardSlot, BoardMode::Loop);
        }

        e.binding.type = (MidiBinding::Type) juce::jlimit (0, 3, (int) item.getProperty ("type", 0));
        e.binding.channel = (uint8_t) juce::jlimit (1, 16, (int) item.getProperty ("channel", 1));
        e.binding.number = (uint8_t) juce::jlimit (0, 127, (int) item.getProperty ("number", 0));
        e.binding.mode = item.getProperty ("trigger", "press").toString() == "anyChange" ? TriggerMode::AnyChange
                                                                                         : TriggerMode::Press;
        if (! e.binding.isValid())
            e.valid = false;

        setEntry (idx++, e);
    }
}

void MidiInputQueue::push (const uint8_t* data, int size) noexcept
{
    if (size <= 0 || size > 3)
        return; // sysex and friends are not footswitch messages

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
