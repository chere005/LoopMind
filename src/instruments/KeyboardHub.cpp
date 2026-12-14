#include "KeyboardHub.h"
#include "../midi/MidiMapping.h"

#include <algorithm>
#include <cmath>

namespace lm
{
uint32_t midiDeviceId (const juce::String& groupKey)
{
    const auto h = (uint32_t) groupKey.toLowerCase().hashCode();
    return h == 0 ? 1u : h;
}

namespace
{
uint64_t pack (const KeyControlConfig& k) noexcept
{
    return (uint64_t) (uint8_t) k.target | ((uint64_t) (uint8_t) k.param << 8) | ((uint64_t) k.binding.type << 16)
           | ((uint64_t) k.binding.channel << 24) | ((uint64_t) k.binding.number << 32)
           | ((uint64_t) k.binding.value << 40) | ((uint64_t) k.binding.port << 48);
}
KeyControlConfig unpack (uint64_t v) noexcept
{
    KeyControlConfig k;
    k.target = (KeyTarget) std::min<uint64_t> (v & 0xff, (uint64_t) KeyTarget::Count - 1);
    k.param = (int) ((v >> 8) & 0xff);
    k.binding.type = (uint8_t) ((v >> 16) & 0xff);
    k.binding.channel = (uint8_t) ((v >> 24) & 0xff);
    k.binding.number = (uint8_t) ((v >> 32) & 0x7f);
    k.binding.value = (uint8_t) ((v >> 40) & 0xff);
    k.binding.port = (uint8_t) ((v >> 48) & 0xff);
    return k;
}

/** The MMC command of F0 7F <dev> 06 <cmd> F7 or of the compact { kCompactMmcStatus, 06, cmd }; 0 if not MMC. */
int mmcCommandOf (const uint8_t* data, int size) noexcept
{
    MidiBinding b;
    int ignored = 0;
    return data != nullptr && size >= 3 && (data[0] == 0xf0 || data[0] == kCompactMmcStatus)
             && MidiBinding::identify (data, size, b, ignored) && b.type == MidiBinding::Type::Mmc ? (int) b.number : 0;
}

/** Deferred Play counts as Play, Record Exit as Record. */
int canonicalMmc (int command) noexcept { return command == 0x03 ? 0x02 : (command == 0x07 ? 0x06 : command); }

bool isPerformance (int status, int d1) noexcept
{
    switch (status)
    {
        case 0x80: case 0x90: case 0xa0: case 0xd0: case 0xe0: return true;
        case 0xb0:
            return d1 == 1 || d1 == 2 || d1 == 4 || d1 == 11 || (d1 >= 64 && d1 <= 67) || d1 >= 120;
        default: return false;
    }
}
} // namespace

KeyboardHub::KeyboardHub()
{
    for (auto& p : profiles)
        applyLayout (p, KeyboardLayouts::kOxygen49);
    for (auto& ch : padNoteOf) ch.fill (-1);
}

const KeyboardHub::Profile* KeyboardHub::get (int profile) const noexcept
{
    return profile >= 0 && profile < kMaxKeyDevices ? &profiles[(size_t) profile] : nullptr;
}

KeyboardHub::Profile* KeyboardHub::get (int profile) noexcept
{
    return profile >= 0 && profile < kMaxKeyDevices ? &profiles[(size_t) profile] : nullptr;
}

KeyboardHub::Profile* KeyboardHub::profileFor (uint32_t device) noexcept
{
    for (auto& p : profiles)
        if (device != 0 && p.device.load (std::memory_order_acquire) == device)
            return &p;
    for (auto& p : profiles)   // an unattached profile serves keyboards that have none
        if (p.device.load (std::memory_order_acquire) == 0)
            return &p;
    return nullptr;
}

void KeyboardHub::applyLayout (Profile& p, int layout) noexcept
{
    layout = juce::jlimit (0, KeyboardLayouts::count() - 1, layout);
    p.layout.store (layout);
    const auto& l = KeyboardLayouts::get (layout);
    for (int c = 0; c < kMaxKeyControls; ++c)
    {
        const auto defaults = c < l.numControls ? l.controls[(size_t) c].defaults : KeyControlConfig {};
        auto alt = defaults;
        alt.binding = l.hasAltMap && c < l.numControls ? l.controls[(size_t) c].altBinding : KeyBinding {};
        p.controls[(size_t) c].store (pack (defaults));
        p.altControls[(size_t) c].store (pack (alt));
        p.controlValues[(size_t) c].store (-1);
    }
    p.preset.store (l.hasAltMap ? -1 : 0);
    p.takeoverReset.store (true);
    p.learnControl.store (-1);
    p.padLearnWanted.store (0);
    int notes[kMaxPads];
    for (int i = 0; i < kMaxPads; ++i)
        notes[i] = l.padNotes[(size_t) i];
    // setPads on this profile
    for (auto& n : p.padOfNote) n.store (-1);
    const auto count = std::clamp (l.numPads, 0, kMaxPads);
    for (int i = 0; i < kMaxPads; ++i)
    {
        const auto n = i < count ? notes[i] : -1;
        p.padNotes[(size_t) i].store (n >= 0 && n < 128 ? n : -1);
        if (n >= 0 && n < 128 && p.padOfNote[(size_t) n].load() < 0)
            p.padOfNote[(size_t) n].store ((int8_t) i);
    }
    p.padChannel.store (std::clamp (l.padChannel, 0, 16));
    p.padCount.store (count);
    p.padsActive.store (! l.padsShareKeys);
}

int KeyboardHub::attachDevice (uint32_t device, int layout)
{
    if (device == 0)
        return -1;
    if (const auto existing = profileOf (device); existing >= 0)
        return existing;
    int slot = -1;
    for (int i = 0; i < kMaxKeyDevices && slot < 0; ++i)
        if (profiles[(size_t) i].device.load() == 0)
            slot = i;
    if (slot < 0)
    {
        slot = 0;
        for (int i = 1; i < kMaxKeyDevices; ++i)
            if (profiles[(size_t) i].attachOrder < profiles[(size_t) slot].attachOrder)
                slot = i;
    }
    auto& p = profiles[(size_t) slot];
    applyLayout (p, layout);
    p.attachOrder = ++attachCounter;
    p.device.store (device, std::memory_order_release);
    configVersion.fetch_add (1);
    return slot;
}

int KeyboardHub::profileOf (uint32_t device) const noexcept
{
    for (int i = 0; i < kMaxKeyDevices; ++i)
        if (device != 0 && profiles[(size_t) i].device.load() == device)
            return i;
    return -1;
}

uint32_t KeyboardHub::getDevice (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->device.load() : 0;
}

int KeyboardHub::getLayout (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->layout.load() : 0;
}

void KeyboardHub::setLayout (int profile, int layout) noexcept
{
    if (auto* p = get (profile))
    {
        applyLayout (*p, layout);
        configVersion.fetch_add (1);
    }
}

void KeyboardHub::push (uint32_t device, const uint8_t* data, int size, int port, int64_t arrivalTicks) noexcept
{
    // channel voice messages only: realtime clock / start / continue / stop / system reset
    // (the Oxygen MKV sends them on Play / Stop) and the rest never get queued. The one SysEx
    // that does is MMC (the original KeyStep's Record / Play / Stop), in its compact 3-byte form.
    uint8_t compact[3] {};
    if (const auto mmc = mmcCommandOf (data, size); mmc != 0)
    {
        compact[0] = kCompactMmcStatus;
        compact[1] = 0x06;
        compact[2] = (uint8_t) mmc;
        data = compact;
        size = 3;
    }
    else if (data == nullptr || size <= 0 || size > 3 || (data[0] & 0x80) == 0 || data[0] >= 0xf0)
        return;
    const auto now = juce::Time::getMillisecondCounter();
    const std::scoped_lock lock (producerLock);
    const auto scope = fifo.write (1);
    if (scope.blockSize1 > 0)
    {
        auto& item = items[(size_t) scope.startIndex1];
        // the queue is played in order: a message is never placed before the one queued ahead of it
        lastPushedTicks = std::max (lastPushedTicks, arrivalTicks);
        item.arrivalTicks = lastPushedTicks;
        item.device = device;
        item.timeMs = now;
        item.port = (uint8_t) std::clamp (port, 1, 255);
        item.size = (uint8_t) size;
        std::copy (data, data + size, item.data);
    }
}

int64_t KeyboardHub::stampTicks (double stampSeconds, double nowMs, int64_t nowTicks, double ticksPerSecond) noexcept
{
    const auto ageMs = nowMs - stampSeconds * 1000.0;
    if (! (stampSeconds > 0.0) || ! (ticksPerSecond > 0.0) || ! (ageMs >= -2.0 && ageMs <= kMaxStampAgeMs))
        return nowTicks;   // no stamp, or one from another clock: the arrival
    return nowTicks - (int64_t) std::llround (std::max (0.0, ageMs) * ticksPerSecond * 0.001);
}

void KeyboardHub::pushStamped (uint32_t device, const uint8_t* data, int size, int port, double stampSeconds,
                               double nowMs, int64_t nowTicks) noexcept
{
    static const auto ticksPerSecond = (double) juce::Time::getHighResolutionTicksPerSecond();
    push (device, data, size, port, stampTicks (stampSeconds, nowMs, nowTicks, ticksPerSecond));
}

void KeyboardHub::discardQueued() noexcept
{
    const auto ready = fifo.getNumReady();
    fifo.finishedRead (ready);
    queued = 0;
    for (auto& pr : profiles)
    {
        pr.awaitingRelease.fill (false);
        pr.holdDown.fill (false);
    }
}

void KeyboardHub::checkHolds (KeyboardHost& host, uint32_t nowMs) noexcept
{
    for (auto& pr : profiles)
    {
        const auto& layout = KeyboardLayouts::get (pr.layout.load (std::memory_order_relaxed));
        for (int c = 0; c < layout.numControls; ++c)
            if (pr.holdDown[(size_t) c] && ! pr.holdFired[(size_t) c] && nowMs - pr.holdStartMs[(size_t) c] >= kHoldMs)
            {
                pr.holdFired[(size_t) c] = true;
                host.action (Action::Undo);   // on the selected track
            }
    }
}

void KeyboardHub::process (KeyboardHost& host) noexcept
{
    beginBlock (host, 0, 0.0, 0, 0);
    dispatchThrough (host, 0);
}

void KeyboardHub::beginBlock (KeyboardHost& host, int64_t nowTicks, double samplesPerTick, int bufferDelay, int frames) noexcept
{
    blockTicks = nowTicks;
    framesPerTick = samplesPerTick;
    blockDelay = bufferDelay;
    blockFrames = frames;
    queued = fifo.getNumReady();
    checkHolds (host, juce::Time::getMillisecondCounter());
    updateFocus (host);
    if (padsRequestPending.load (std::memory_order_acquire) && (padsTrack (host) >= 0 || ++padsRequestBlocks > 400))
        padsRequestPending.store (false, std::memory_order_release);
}

int KeyboardHub::dispatchThrough (KeyboardHost& host, int offset) noexcept
{
    while (queued > 0)
    {
        int first, size, second, size2;
        fifo.prepareToRead (1, first, size, second, size2);
        if (size <= 0) break;
        const auto item = items[(size_t) first];
        if (blockDelay > 0 && blockFrames > 0)
        {
            const auto age = (double) (blockTicks - item.arrivalTicks) * framesPerTick;
            const int at = (int) std::lround (std::clamp (blockDelay - age, 0.0, (double) (blockFrames - 1)));
            if (at > offset) return at;
        }
        fifo.finishedRead (1);
        --queued;
        handle (host, item.device, item.data, item.size, item.port, item.timeMs);
    }
    return blockFrames;
}

int KeyboardHub::padsTrack (const KeyboardHost& host) noexcept
{
    const auto n = host.numTracks();
    const auto sel = host.selectedTrack();
    if (sel >= 0 && sel < n && host.instrument (sel) != nullptr && host.instrument (sel)->isPads())
        return sel;
    for (int t = 0; t < n; ++t)
        if (auto* inst = host.instrument (t); inst != nullptr && inst->isPads())
            return t;
    return -1;
}

void KeyboardHub::stepPadBank (KeyboardHost& host, int step) noexcept
{
    const auto t = padsTrack (host);
    if (t < 0)
        return;
    auto* inst = host.instrument (t);
    std::array<int, 16> padPresets {};
    int count = 0, current = -1;
    for (int i = 0; i < InstrumentPresets::count() && count < 16; ++i)
        if (InstrumentPresets::get (i).engine == InstrumentEngine::Pads)
        {
            if (i == inst->getPresetIndex()) current = count;
            padPresets[(size_t) count++] = i;
        }
    if (count == 0)
        return;
    const auto next = ((std::max (0, current) + step) % count + count) % count;
    inst->selectVariant (padPresets[(size_t) next]);
}

uint16_t KeyboardHub::deviceTracks (const KeyboardHost& host, uint32_t device) const noexcept
{
    uint16_t mask = 0;
    for (int t = 0; t < host.numTracks(); ++t)
        if (host.instrument (t) != nullptr && device != 0 && host.trackMidiInput (t) == device)
            mask |= (uint16_t) (1u << t);
    return mask;
}

void KeyboardHub::sendToMask (KeyboardHost& host, uint16_t mask, const uint8_t* data, int size) noexcept
{
    for (int t = 0; mask != 0 && t < kMaxTracks; ++t, mask >>= 1)
        if ((mask & 1u) != 0)
            if (auto* inst = host.instrument (t))
                inst->handleMidi (data, size);
}


void KeyboardHub::updateFocus (const KeyboardHost& host) noexcept
{
    for (auto& p : profiles)
        if (p.takeoverReset.exchange (false, std::memory_order_acquire))
            for (auto& t : p.takeover)
                t.reset();

    const auto n = host.numTracks();
    const auto sel = host.selectedTrack();
    auto previous = focus;
    if (sel >= 0 && sel < n && host.instrument (sel) != nullptr && ! host.instrument (sel)->isPads())
        focus = sel;
    else if (focus < 0 || focus >= n || host.instrument (focus) == nullptr)
    {
        focus = -1;
        for (int t = 0; t < n && focus < 0; ++t)
            if (auto* inst = host.instrument (t); inst != nullptr && ! inst->isPads())
                focus = t;
        if (focus < 0 && sel >= 0 && sel < n && host.instrument (sel) != nullptr)
            focus = sel;   // only pads tracks: the keys play the selected one
        if (focus < 0)
            for (int t = 0; t < n && focus < 0; ++t)
                if (host.instrument (t) != nullptr)
                    focus = t;
    }
    if (focus != previous)
    {
        for (auto& p : profiles)
            for (int c = 0; c < kMaxKeyControls; ++c)
                if (unpack (p.active()[(size_t) c].load (std::memory_order_relaxed)).target == KeyTarget::Macro)
                    p.takeover[(size_t) c].reset();
        focusPublished.store (focus, std::memory_order_relaxed);
    }
}

void KeyboardHub::handle (KeyboardHost& host, uint32_t device, const uint8_t* data, int size, int port, uint32_t timeMs) noexcept
{
    if (const auto mmc = mmcCommandOf (data, size); mmc != 0)
    {
        handleMmc (host, device, mmc, port, timeMs);
        return;
    }
    if (data == nullptr || size < 1 || (data[0] & 0x80) == 0 || data[0] >= 0xf0)
        return;   // system / realtime messages (clock, start / stop, reset) do nothing here
    const auto status = data[0] & 0xf0;
    const auto channel = (data[0] & 0x0f) + 1;
    const auto d1 = size > 1 ? (int) (data[1] & 0x7f) : 0;
    const auto d2 = size > 2 ? (int) (data[2] & 0x7f) : 0;
    const bool noteOn = status == 0x90 && size >= 3 && d2 > 0;
    const bool noteOff = (status == 0x80 && size >= 2) || (status == 0x90 && size >= 3 && d2 == 0);
    auto* profile = profileFor (device);
    if (profile == nullptr && port > 1)
        return;   // no profile, so no layout to say what an extra port (a DAW port) is: never play it

    if (profile != nullptr)
    {
        auto& pr = *profile;
        const auto& layout = KeyboardLayouts::get (pr.layout.load (std::memory_order_relaxed));
        const auto numControls = layout.numControls;

        // 0. ports: on a layout with a DAW port, that port only drives its own controls
        //    (Mackie transport notes: never an instrument, never the board) and any other
        //    extra port (an editor port) is ignored
        uint8_t portClass = KeyBinding::MainPort;
        if (layout.dawPort > 1 && port > 1)
        {
            if (port != layout.dawPort)
                return;
            portClass = KeyBinding::DawPort;
        }

        // 1. learning a control: the next CC (or struck key / pad) becomes its binding
        if (const auto lc = pr.learnControl.load (std::memory_order_relaxed); lc >= 0 && lc < numControls)
        {
            if (status == 0xb0 && size >= 3 && d1 == 64 && layout.controls[(size_t) lc].neverSustain)
                return;   // sustain stays the instrument's: wait for another CC
            if ((status == 0xb0 && size >= 3) || noteOn)
            {
                KeyBinding b;
                b.type = status == 0xb0 ? KeyBinding::CC : KeyBinding::Note;
                b.channel = 0;
                b.number = (uint8_t) d1;
                b.port = portClass;
                // a (CC, value) button learns the value too, and swallows its doubled message
                // (in the map the keyboard is on: a preset's own buttons may be plain momentary ones)
                const auto& learnedDefault = pr.preset.load (std::memory_order_relaxed) == 1 ? layout.controls[(size_t) lc].altBinding
                                                                                            : layout.controls[(size_t) lc].defaults.binding;
                const bool valueButton = learnedDefault.value != KeyBinding::kAnyValue;
                if (valueButton && b.type == KeyBinding::CC)
                {
                    b.value = (uint8_t) d2;
                    pr.awaitingRelease[(size_t) lc] = true;
                    pr.pressMs[(size_t) lc] = timeMs;
                }
                auto& map = pr.active();
                for (int c = 0; c < kMaxKeyControls; ++c)
                {
                    auto k = unpack (map[(size_t) c].load());
                    if (c != lc && k.binding == b)
                    {
                        k.binding = {};
                        map[(size_t) c].store (pack (k));
                    }
                }
                auto k = unpack (map[(size_t) lc].load());
                k.binding = b;
                map[(size_t) lc].store (pack (k));
                pr.takeover[(size_t) lc].reset();
                pr.learnControl.store (-1);
                configVersion.fetch_add (1);
                return;
            }
            if (noteOff)
                return;
        }

        if (portClass == KeyBinding::DawPort)
        {
            if ((status == 0xb0 && size >= 3) || noteOn || noteOff)
                applyControls (host, pr, status, channel, d1, noteOff ? 0 : d2, portClass, timeMs);
            return;
        }

        // 2. learning the pads: the next N distinct struck notes, in order
        if (const auto wanted = pr.padLearnWanted.load (std::memory_order_relaxed); wanted > 0)
        {
            if (noteOn)
            {
                auto got = pr.padLearnGot.load (std::memory_order_relaxed);
                if (got == 0)
                    pr.learnChannel = channel;
                bool seen = false;
                for (int i = 0; i < got; ++i)
                    seen = seen || pr.learnNotes[(size_t) i] == d1;
                if (! seen && got < kMaxPads)
                    pr.learnNotes[(size_t) got++] = d1;
                pr.padLearnGot.store (got);
                if (got >= wanted)
                {
                    pr.padLearnWanted.store (0);
                    setPads (pr.learnChannel, pr.learnNotes.data(), got, (int) (&pr - profiles.data()));
                    pr.padsActive.store (true);   // learned pads are meant to play the pads
                }
                return;
            }
            if (noteOff)
                return;
        }

        // 3. pads (unless pad mode is off: then they are keys)
        if ((noteOn || noteOff) && size >= 2 && pr.padsActive.load (std::memory_order_relaxed))
        {
            const auto padChannel = pr.padChannel.load (std::memory_order_relaxed);
            const auto pad = (padChannel == 0 || padChannel == channel) ? (int) pr.padOfNote[(size_t) d1].load (std::memory_order_relaxed) : -1;
            if (pad >= 0)
            {
                auto& owners = noteOwners[(size_t) (channel - 1)][(size_t) d1];
                auto& sent = padNoteOf[(size_t) (channel - 1)][(size_t) d1];
                const uint8_t hit[3] { (uint8_t) (noteOn ? 0x90 : 0x80), (uint8_t) (kPadNoteBase + pad), (uint8_t) d2 };
                const bool toSong = host.songPerformance (hit, 3, true);
                if (noteOn)
                {
                    pr.padHits[(size_t) pad].fetch_add (1, std::memory_order_relaxed);
                    if (toSong)
                    {
                        if (owners != 0 && sent >= 0)
                        {
                            const uint8_t off[3] { 0x80, (uint8_t) sent, 0 };
                            sendToMask (host, owners, off, 3);
                        }
                        owners = 0;
                        sent = -1;
                        return;
                    }
                    auto target = padsTrack (host);
                    if (target < 0)
                    {
                        // the pads are their own instrument: ask for a pads track (once) and
                        // swallow this hit and the ones until it exists. Only when every track
                        // is in use do the pads fall back to the keys' instrument.
                        if (padsRequestPending.load (std::memory_order_acquire))
                            target = -2;
                        else if (host.requestPadsTrack())
                        {
                            padsRequestBlocks = 0;
                            padsRequestPending.store (true, std::memory_order_release);
                            target = -2;
                        }
                        else
                            target = focus;
                    }
                    if (target == -2)
                    {
                        if (owners != 0 && sent >= 0)
                        {
                            const uint8_t off[3] { 0x80, (uint8_t) sent, 0 };
                            sendToMask (host, owners, off, 3);
                        }
                        owners = 0;
                        sent = -1;
                        return;
                    }
                    if (owners != 0 && sent >= 0)
                    {
                        const uint8_t off[3] { 0x80, (uint8_t) sent, 0 };
                        sendToMask (host, owners, off, 3);
                    }
                    owners = target >= 0 ? (uint16_t) (1u << target) : 0;
                    // without a pads track the focus instrument plays the pads' own notes
                    sent = (int8_t) (target >= 0 && host.instrument (target)->isPads() ? kPadNoteBase + pad : d1);
                    const uint8_t on[3] { 0x90, (uint8_t) sent, (uint8_t) d2 };
                    sendToMask (host, owners, on, 3);
                }
                else
                {
                    if (owners != 0 && sent >= 0)
                    {
                        const uint8_t off[3] { 0x80, (uint8_t) sent, 0 };
                        sendToMask (host, owners, off, 3);
                    }
                    owners = 0;
                    sent = -1;
                }
                return;
            }
        }

        // 4. program change on the pad channel: pad bank
        if (status == 0xc0 && size >= 2 && channel == pr.padChannel.load (std::memory_order_relaxed))
        {
            const auto t = padsTrack (host);
            if (t >= 0)
            {
                int k = 0;
                for (int i = 0; i < InstrumentPresets::count(); ++i)
                    if (InstrumentPresets::get (i).engine == InstrumentEngine::Pads && k++ == d1 % 5)
                    {
                        host.instrument (t)->selectVariant (i);
                        break;
                    }
                return;
            }
        }

        // 5. faders / knobs / encoders / buttons
        if ((status == 0xb0 && size >= 3) || noteOn || noteOff)
            if (applyControls (host, pr, status, channel, d1, noteOff ? 0 : d2, portClass, timeMs))
                return;

        if (status == 0xe0 && size >= 3)
            pr.pitchBend.store (d1 | (d2 << 7), std::memory_order_relaxed);
        else if (status == 0xb0 && d1 == 1 && size >= 3)
            pr.modWheel.store (d2, std::memory_order_relaxed);
        else if (noteOn)
        {
            pr.noteHits.fetch_add (1, std::memory_order_relaxed);
            pr.lastNote.store (d1, std::memory_order_relaxed);
        }
    }

    // 6. playing
    if (isPerformance (status, d1))
    {
        if (noteOn || noteOff)
        {
            auto& owners = noteOwners[(size_t) (channel - 1)][(size_t) d1];
            if (noteOn)
            {
                if (owners != 0)
                {
                    const uint8_t off[3] { (uint8_t) (0x80 | (channel - 1)), (uint8_t) d1, 0 };
                    sendToMask (host, owners, off, 3);
                }
                if (host.songPerformance (data, size, false))
                {
                    owners = 0;
                    return;
                }
                auto mask = deviceTracks (host, device);
                if (mask == 0 && focus >= 0 && host.trackMidiInput (focus) == 0)
                    mask = (uint16_t) (1u << focus);
                owners = mask;
                sendToMask (host, mask, data, size);
            }
            else
            {
                host.songPerformance (data, size, false);
                sendToMask (host, owners, data, size);
                owners = 0;
            }
            return;
        }

        uint16_t mask = 0;
        const bool releaseAll = (status == 0xb0 && ((d1 == 64 && d2 < 64) || d1 >= 120));
        if (host.songPerformance (data, size, false) && ! releaseAll)
            return;
        if (releaseAll)
        {
            // pedal up / all notes off reach every instrument track (no hanging sustain)
            for (int t = 0; t < host.numTracks(); ++t)
                if (host.instrument (t) != nullptr)
                    mask |= (uint16_t) (1u << t);
        }
        else
        {
            mask = deviceTracks (host, device);
            if (focus >= 0 && host.trackMidiInput (focus) == 0)
                mask |= (uint16_t) (1u << focus);
        }
        sendToMask (host, mask, data, size);
        return;
    }

    // 7. other CC / program change: learned board mappings only
    if (status == 0xb0 || status == 0xc0)
        host.boardMidi (data, size);
}

void KeyboardHub::handleMmc (KeyboardHost& host, uint32_t device, int command, int port, uint32_t timeMs) noexcept
{
    auto* profile = profileFor (device);
    if (profile == nullptr || port > 1)
        return;   // MMC only drives controls bound to it, on the main port; it never reaches an instrument
    auto& pr = *profile;
    const auto numControls = KeyboardLayouts::get (pr.layout.load (std::memory_order_relaxed)).numControls;
    if (const auto lc = pr.learnControl.load (std::memory_order_relaxed); lc >= 0 && lc < numControls)
    {
        KeyBinding b;
        b.type = KeyBinding::Mmc;
        b.number = (uint8_t) command;
        auto& map = pr.active();
        for (int c = 0; c < kMaxKeyControls; ++c)
        {
            auto k = unpack (map[(size_t) c].load());
            if (c != lc && k.binding == b)
            {
                k.binding = {};
                map[(size_t) c].store (pack (k));
            }
        }
        auto k = unpack (map[(size_t) lc].load());
        k.binding = b;
        map[(size_t) lc].store (pack (k));
        pr.takeover[(size_t) lc].reset();
        pr.learnControl.store (-1);
        configVersion.fetch_add (1);
        return;
    }
    applyControls (host, pr, 0xf0, 1, command, 127, KeyBinding::MainPort, timeMs);
}

bool KeyboardHub::applyControls (KeyboardHost& host, Profile& pr, int status, int channel, int number, int value,
                                 uint8_t port, uint32_t timeMs) noexcept
{
    const auto& layout = KeyboardLayouts::get (pr.layout.load (std::memory_order_relaxed));
    const auto type = status == 0xb0 ? KeyBinding::CC : (status == 0xf0 ? KeyBinding::Mmc : KeyBinding::Note);
    const auto matches = [&] (const KeyBinding& b)
    {
        return b.type == type && b.port == port
            && (type == KeyBinding::Mmc ? canonicalMmc (b.number) == canonicalMmc (number) : b.number == number)
            && (b.channel == 0 || b.channel == channel)
            && (b.value == KeyBinding::kAnyValue || b.value == value);
    };
    const auto bindingOf = [] (const Profile::ControlMap& map, int c) { return unpack (map[(size_t) c].load (std::memory_order_relaxed)).binding; };

    // A layout with two factory maps (presets): the map is the one this message belongs to when it is
    // a fader or fader button of one map and nothing in the other. Until the map is known, a message
    // that means different things in the two (the Oxygen's CC 33: K2 or F1) does nothing; one that only
    // one map binds does what it does there.
    bool bothMapsOnly = false;
    int unknownUses = 0;
    if (layout.hasAltMap)
    {
        bool in[2] {}, identifies[2] {};
        for (int c = 0; c < layout.numControls; ++c)
            for (int m = 0; m < 2; ++m)
                if (matches (bindingOf (m == 0 ? pr.controls : pr.altControls, c)))
                {
                    in[m] = true;
                    identifies[m] = identifies[m] || layout.controls[(size_t) c].identifiesMap;
                }
        for (int m = 0; m < 2; ++m)
            if (const auto was = pr.preset.load (std::memory_order_relaxed); identifies[m] && ! in[1 - m] && was != m)
            {
                pr.preset.store (m, std::memory_order_relaxed);
                if (was >= 0)
                {
                    pr.awaitingRelease.fill (false);   // the other map's half-pairs mean nothing now
                    pr.takeoverReset.store (true);     // its faders' pickups too
                }
                configVersion.fetch_add (1);           // remembered with the profile
            }
        if (pr.preset.load (std::memory_order_relaxed) < 0)
        {
            if (in[1] && ! in[0])
                unknownUses = 1;         // only map 1 knows it: what it does there
            else if (in[0] && in[1])
                bothMapsOnly = true;     // both know it: act only where they agree (the DAW-port transport)
        }
    }
    const auto& map = unknownUses == 1 ? pr.altControls : pr.active();
    bool consumed = false;
    for (int c = 0; c < layout.numControls; ++c)
    {
        const auto k = unpack (map[(size_t) c].load (std::memory_order_relaxed));
        if (! matches (k.binding) || (bothMapsOnly && ! matches (bindingOf (pr.altControls, c))))
            continue;
        const bool valueButton = k.binding.value != KeyBinding::kAnyValue;
        consumed = true;
        const auto kind = layout.controls[(size_t) c].kind;
        const bool trackButton = kind == KeyControlKind::Button && k.target == KeyTarget::Action
                              && k.param >= (int) Action::CycleTrack1 && k.param <= (int) Action::CycleTrack8
                              && ! layout.controls[(size_t) c].tapHold && type != KeyBinding::Mmc;
        if (valueButton)
        {
            // sent twice per press: the copy that follows is the release
            auto& waiting = pr.awaitingRelease[(size_t) c];
            if (waiting && (trackButton || timeMs - pr.pressMs[(size_t) c] <= kButtonPairMs))
            {
                waiting = false;
                if (trackButton)
                    host.trackButton (k.param - (int) Action::CycleTrack1, false);
                continue;
            }
            waiting = true;
            pr.pressMs[(size_t) c] = timeMs;
        }
        if (layout.controls[(size_t) c].tapHold && k.target == KeyTarget::Action && type != KeyBinding::Mmc)
        {
            // momentary tap / hold button: value > 0 presses, 0 releases. A tap acts on the release,
            // a hold fires Undo at the threshold (checkHolds) and its release does nothing.
            pr.controlValues[(size_t) c].store (value, std::memory_order_relaxed);
            if (value > 0)
            {
                pr.controlHits[(size_t) c].fetch_add (1, std::memory_order_relaxed);
                pr.holdDown[(size_t) c] = true;
                pr.holdFired[(size_t) c] = false;
                pr.holdStartMs[(size_t) c] = timeMs;
            }
            else
            {
                if (pr.holdDown[(size_t) c] && ! pr.holdFired[(size_t) c] && k.param < (int) Action::Count)
                    host.action ((Action) k.param);
                pr.holdDown[(size_t) c] = false;
            }
            continue;
        }
        pr.controlValues[(size_t) c].store (value, std::memory_order_relaxed);
        if (! trackButton || valueButton || value > 0)
            pr.controlHits[(size_t) c].fetch_add (1, std::memory_order_relaxed);
        if (trackButton)
        {
            const auto down = valueButton || value > 0;
            host.trackButton (k.param - (int) Action::CycleTrack1, down);
            if (down) updateFocus (host);  // a note in this same buffer belongs to the new track
            continue;
        }
        const auto v01 = (float) value / 127.0f;
        // an encoder sends relative steps around 64 (binary offset); a (CC, value) button
        // presses whatever its value; anything else is absolute
        const int step = valueButton ? 1
                                     : kind == KeyControlKind::Encoder ? (value > 64 ? 1 : (value < 64 ? -1 : 0))
                                                                       : (value >= 64 ? 1 : 0);
        switch (k.target)
        {
            case KeyTarget::None:
            case KeyTarget::Count:
                break;
            case KeyTarget::Action:
                if (step != 0 && k.param < (int) Action::Count)
                    host.action ((Action) k.param);
                break;
            case KeyTarget::PadBankNext: if (step != 0) stepPadBank (host, step); break;
            case KeyTarget::PadBankPrev: if (step != 0) stepPadBank (host, -step); break;
            case KeyTarget::TrackSelect:
                if (step != 0)
                    host.action (step > 0 ? Action::NextTrack : Action::PrevTrack);
                break;
            case KeyTarget::Macro:
            {
                auto* inst = focus >= 0 ? host.instrument (focus) : nullptr;
                if (inst == nullptr)
                    break;
                float out = 0.0f;
                if (kind == KeyControlKind::Encoder)
                    inst->setMacro (k.param, std::clamp (inst->getMacro (k.param) + (float) step / 64.0f, 0.0f, 1.0f));
                else if (pr.takeover[(size_t) c].apply (v01, inst->getMacro (k.param), out))
                    inst->setMacro (k.param, out);
                break;
            }
            default:
            {
                float out = 0.0f;
                if (kind == KeyControlKind::Encoder)
                    host.setValue (k.target, k.param, std::clamp (host.getValue (k.target, k.param) + (float) step / 64.0f, 0.0f, 1.0f));
                else if (kind != KeyControlKind::Button && pr.takeover[(size_t) c].apply (v01, host.getValue (k.target, k.param), out))
                    host.setValue (k.target, k.param, out);
                break;
            }
        }
    }
    return consumed || bothMapsOnly;   // a control either way: never the board's
}

KeyControlConfig KeyboardHub::getControl (int c, int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && c >= 0 && c < kMaxKeyControls ? unpack (p->active()[(size_t) c].load()) : KeyControlConfig {};
}

void KeyboardHub::setControl (int c, const KeyControlConfig& k, int profile) noexcept
{
    auto* p = get (profile);
    if (p == nullptr || c < 0 || c >= kMaxKeyControls)
        return;
    p->active()[(size_t) c].store (pack (k));
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
}

void KeyboardHub::resetControls (int profile) noexcept
{
    if (auto* p = get (profile))
    {
        const auto preset = p->preset.load();
        applyLayout (*p, p->layout.load());
        if (KeyboardLayouts::get (p->layout.load()).hasAltMap)
            p->preset.store (preset);   // the keyboard is still on the map it was on
        configVersion.fetch_add (1);
    }
}

int KeyboardHub::getPreset (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->preset.load() : 0;
}

void KeyboardHub::setPreset (int preset, int profile) noexcept
{
    auto* p = get (profile);
    if (p == nullptr || ! KeyboardLayouts::get (p->layout.load()).hasAltMap)
        return;
    p->preset.store (std::clamp (preset, -1, 1));
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
}

int KeyboardHub::getPadChannel (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->padChannel.load() : 10; }
int KeyboardHub::getPadCount (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->padCount.load() : 0; }

int KeyboardHub::getPadNote (int pad, int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && pad >= 0 && pad < kMaxPads ? p->padNotes[(size_t) pad].load() : -1;
}

void KeyboardHub::setPads (int channel, const int* notes, int count, int profile) noexcept
{
    auto* p = get (profile);
    if (p == nullptr)
        return;
    count = std::clamp (count, 0, kMaxPads);
    for (auto& n : p->padOfNote) n.store (-1);
    for (int i = 0; i < kMaxPads; ++i)
    {
        const auto n = i < count && notes != nullptr ? notes[i] : -1;
        p->padNotes[(size_t) i].store (n >= 0 && n < 128 ? n : -1);
        if (n >= 0 && n < 128 && p->padOfNote[(size_t) n].load() < 0)
            p->padOfNote[(size_t) n].store ((int8_t) i);
    }
    p->padChannel.store (std::clamp (channel, 0, 16));
    p->padCount.store (count);
    configVersion.fetch_add (1);
}

int KeyboardHub::padForNote (int channel, int note, int profile) const noexcept
{
    const auto* p = get (profile);
    if (p == nullptr || note < 0 || note > 127)
        return -1;
    const auto ch = p->padChannel.load (std::memory_order_relaxed);
    if (ch != 0 && ch != channel)
        return -1;
    return p->padOfNote[(size_t) note].load (std::memory_order_relaxed);
}

bool KeyboardHub::arePadsActive (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && p->padsActive.load();
}

void KeyboardHub::setPadsActive (bool active, int profile) noexcept
{
    if (auto* p = get (profile); p != nullptr && p->padsActive.exchange (active) != active)
        configVersion.fetch_add (1);
}

void KeyboardHub::beginPadLearn (int pads, int profile) noexcept
{
    if (auto* p = get (profile))
    {
        p->learnControl.store (-1);
        p->padLearnGot.store (0);
        p->padLearnWanted.store (std::clamp (pads, 1, kMaxPads));
    }
}

bool KeyboardHub::isPadLearning (int profile) const noexcept { const auto* p = get (profile); return p != nullptr && p->padLearnWanted.load() > 0; }
int KeyboardHub::getPadLearnProgress (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->padLearnGot.load() : 0; }

void KeyboardHub::beginControlLearn (int control, int profile) noexcept
{
    if (auto* p = get (profile))
    {
        p->padLearnWanted.store (0);
        p->learnControl.store (control);
    }
}

int KeyboardHub::getControlLearn (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->learnControl.load() : -1; }

void KeyboardHub::cancelLearn() noexcept
{
    for (auto& p : profiles)
    {
        p.learnControl.store (-1);
        p.padLearnWanted.store (0);
    }
}

uint32_t KeyboardHub::getPadHits (int pad, int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && pad >= 0 && pad < kMaxPads ? p->padHits[(size_t) pad].load() : 0;
}
uint32_t KeyboardHub::getControlHits (int c, int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && c >= 0 && c < kMaxKeyControls ? p->controlHits[(size_t) c].load() : 0;
}
int KeyboardHub::getControlValue (int c, int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && c >= 0 && c < kMaxKeyControls ? p->controlValues[(size_t) c].load() : -1;
}
uint32_t KeyboardHub::getNoteHits (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->noteHits.load() : 0; }
int KeyboardHub::getLastNote (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->lastNote.load() : -1; }
int KeyboardHub::getPitchBend (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->pitchBend.load() : 8192; }
int KeyboardHub::getModWheel (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->modWheel.load() : 0; }

juce::var KeyboardHub::toVar (int profile) const
{
    const auto& layout = layoutOf (profile);
    auto* root = new juce::DynamicObject();
    root->setProperty ("layout", juce::String (layout.id));
    root->setProperty ("mapVersion", layout.mapVersion);
    const auto* p = get (profile);
    if (p == nullptr)
        return juce::var (root);
    root->setProperty ("controls", controlsToVar (layout, p->controls));
    if (layout.hasAltMap)
    {
        // the second factory map and which one the keyboard is on (older versions ignore both)
        if (const auto preset = p->preset.load(); preset >= 0)
            root->setProperty ("preset", preset == 1 ? "b" : "a");
        root->setProperty ("altControls", controlsToVar (layout, p->altControls));
    }
    auto* pads = new juce::DynamicObject();
    pads->setProperty ("channel", getPadChannel (profile));
    juce::Array<juce::var> notes;
    for (int i = 0; i < getPadCount (profile); ++i)
        notes.add (getPadNote (i, profile));
    pads->setProperty ("notes", notes);
    pads->setProperty ("active", arePadsActive (profile));
    root->setProperty ("pads", juce::var (pads));
    return juce::var (root);
}

juce::var KeyboardHub::controlsToVar (const KeyboardLayout& layout, const Profile::ControlMap& map)
{
    juce::Array<juce::var> list;
    for (int c = 0; c < layout.numControls; ++c)
    {
        const auto k = unpack (map[(size_t) c].load());
        auto* o = new juce::DynamicObject();
        o->setProperty ("control", juce::String (layout.controls[(size_t) c].name));
        o->setProperty ("target", keyTargetId (k.target));
        if (k.target == KeyTarget::Action)
            o->setProperty ("action", actionId ((Action) k.param));
        else
            o->setProperty ("param", k.param);
        o->setProperty ("type", k.binding.type == KeyBinding::CC ? "cc" : (k.binding.type == KeyBinding::Note ? "note" : (k.binding.type == KeyBinding::Mmc ? "mmc" : "none")));
        o->setProperty ("channel", (int) k.binding.channel);
        o->setProperty ("number", (int) k.binding.number);
        if (k.binding.value != KeyBinding::kAnyValue)
            o->setProperty ("value", (int) k.binding.value);
        if (k.binding.port == KeyBinding::DawPort)
            o->setProperty ("port", "daw");
        list.add (juce::var (o));
    }
    return list;
}

void KeyboardHub::fromVar (const juce::var& v, int profile)
{
    auto* p = get (profile);
    if (p == nullptr || ! v.isObject())
        return;
    if (const auto layoutIndex = KeyboardLayouts::indexOf (v.getProperty ("layout", "").toString());
        layoutIndex >= 0 && layoutIndex != p->layout.load())
        applyLayout (*p, layoutIndex);
    const auto& layout = layoutOf (profile);
    // a map saved for an older default map (the Oxygen's MK IV guess) keeps what each control
    // does, but its MIDI bindings and pads give way to the new defaults
    const bool stale = (int) v.getProperty ("mapVersion", 1) < layout.mapVersion;
    controlsFromVar (layout, v.getProperty ("controls", {}), p->controls, stale, false);
    if (layout.hasAltMap)
    {
        controlsFromVar (layout, v.getProperty ("altControls", {}), p->altControls, stale, true);
        const auto preset = v.getProperty ("preset", "").toString();
        p->preset.store (preset == "b" ? 1 : (preset == "a" ? 0 : -1));   // none saved: found again from what arrives
    }
    const auto pads = v.getProperty ("pads", {});
    if (const auto* notes = pads.getProperty ("notes", {}).getArray(); notes != nullptr && ! stale)
    {
        std::array<int, kMaxPads> n {};
        int count = 0;
        for (const auto& note : *notes)
            if (count < kMaxPads)
                n[(size_t) count++] = (int) note;
        setPads ((int) pads.getProperty ("channel", 10), n.data(), count, profile);
        if (pads.hasProperty ("active"))
            p->padsActive.store ((bool) pads.getProperty ("active", true));
    }
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
}

void KeyboardHub::controlsFromVar (const KeyboardLayout& layout, const juce::var& controls, Profile::ControlMap& map,
                                   bool stale, bool alt)
{
    if (const auto* list = controls.getArray())
        for (const auto& entry : *list)
        {
            const auto c = layout.find (entry.getProperty ("control", "").toString().toRawUTF8());
            if (c < 0)
                continue;
            KeyControlConfig k;
            const auto target = entry.getProperty ("target", "none").toString();
            for (int t = 0; t < (int) KeyTarget::Count; ++t)
                if (target == keyTargetId ((KeyTarget) t))
                    k.target = (KeyTarget) t;
            if (k.target == KeyTarget::Action)
            {
                const auto id = entry.getProperty ("action", "").toString();
                k.target = KeyTarget::None;
                for (int a = 0; a < (int) Action::Count; ++a)
                    if (id == actionId ((Action) a))
                    {
                        k.target = KeyTarget::Action;
                        k.param = a;
                    }
            }
            else
            {
                k.param = juce::jlimit (0, 255, (int) entry.getProperty ("param", 0));
            }
            const auto type = entry.getProperty ("type", "none").toString();
            k.binding.type = type == "cc" ? KeyBinding::CC : (type == "note" ? KeyBinding::Note : (type == "mmc" ? KeyBinding::Mmc : KeyBinding::None));
            k.binding.channel = (uint8_t) juce::jlimit (0, 16, (int) entry.getProperty ("channel", 0));
            k.binding.number = (uint8_t) juce::jlimit (0, 127, (int) entry.getProperty ("number", 0));
            k.binding.value = entry.hasProperty ("value") ? (uint8_t) juce::jlimit (0, 127, (int) entry.getProperty ("value", 0))
                                                          : KeyBinding::kAnyValue;
            k.binding.port = entry.getProperty ("port", "").toString() == "daw" ? KeyBinding::DawPort : KeyBinding::MainPort;
            if (stale)
                k.binding = alt ? layout.controls[(size_t) c].altBinding : layout.controls[(size_t) c].defaults.binding;
            map[(size_t) c].store (pack (k));
        }
}
} // namespace lm
