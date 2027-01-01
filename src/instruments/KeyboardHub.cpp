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
    const auto factory = l.hasAltMap ? 2 : 1;
    p.numMaps.store (factory);
    p.factoryMaps.store (factory);
    for (int c = 0; c < kMaxKeyControls; ++c)
    {
        const auto defaults = c < l.numControls ? l.controls[(size_t) c].defaults : KeyControlConfig {};
        for (int m = 0; m < kMaxKeyMaps; ++m)
        {
            auto k = defaults;
            k.binding = m < factory && c < l.numControls ? factoryBinding (l, m, c) : KeyBinding {};
            p.maps[(size_t) m][(size_t) c].store (pack (k));
        }
        p.controlValues[(size_t) c].store (-1);
    }
    for (auto& name : p.mapNames)
        name = {};
    p.preset.store (factory > 1 ? -1 : 0);
    p.stray.store (false);
    p.sharedControl.store (false);
    p.mapChoice.store (-1);
    p.controlSeen.store (false);
    p.mapStatusVersion.fetch_add (1);
    p.takeoverReset.store (true);
    if (mapLearnProfile.load() == indexOf (p))
        cancelMapLearn();   // its steps are the old layout's controls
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
    const bool noteOn = size >= 3 && (data[0] & 0xf0) == 0x90 && data[2] != 0;
    for (int t = 0; mask != 0 && t < kMaxTracks; ++t, mask >>= 1)
        if ((mask & 1u) != 0)
            if (auto* inst = host.instrument (t))
            {
                if (noteOn)
                    inst->countNoteOn();
                inst->handleMidi (data, size);
                host.delivered (t, data, size);
            }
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
    const auto effect = host.effectTrack();
    if (focus != previous || effect != std::exchange (effectFocus, effect))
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

        // 0b. "Learn this keyboard": its steps take the main port's control messages
        if (portClass == KeyBinding::MainPort && mapLearnProfile.load (std::memory_order_acquire) == indexOf (pr)
            && mapLearnMessage (pr, status, channel, d1, size >= 3 ? d2 : 0, noteOn, noteOff))
            return;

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
                // (a learned map: as that map has it)
                const auto activeMap = pr.activeIndex();
                const auto learnedDefault = activeMap < pr.factoryMaps.load (std::memory_order_relaxed)
                                                ? factoryBinding (layout, activeMap, lc)
                                                : unpack (pr.active()[(size_t) lc].load()).binding;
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

    // a key (a note on the main port) is not a control message
    if (! (type == KeyBinding::Note && port == KeyBinding::MainPort) && ! pr.controlSeen.exchange (true, std::memory_order_relaxed))
        pr.mapStatusVersion.fetch_add (1, std::memory_order_relaxed);   // the first control: show the map

    // More than one map (presets), found from what arrives (the map choice is Auto): a control message
    // that only one map binds is evidence the keyboard is on that map's preset and settles it (the
    // Dec 14 preset's B1 / B2 = CC 49 / 50; the Dec 5 preset's faders, knobs and fader buttons), from
    // not known or from another map. Nothing else changes the map: a message no map binds (bank select,
    // CC 7 / 10 / 91, a control no map has measured) only says the map in use does not have it, and a
    // message two maps read differently (the Oxygen's CC 33: Dec 5 K2, Dec 14 F1) cannot tell them
    // apart. Until a map is known such a message acts only where those maps agree. A fixed map choice
    // (setMapChoice) uses its map and detects nothing.
    uint32_t agreeMask = 0;   // the maps that must all bind a control for it to act (more than one)
    int chosen = -1;
    if (const auto count = pr.numMaps.load (std::memory_order_relaxed);
        count > 1 && pr.mapChoice.load (std::memory_order_relaxed) < 0)
    {
        uint32_t inMask = 0, identifyMask = 0;
        for (int m = 0; m < count; ++m)
            for (int c = 0; c < layout.numControls; ++c)
                if (matches (bindingOf (pr.maps[(size_t) m], c)))
                {
                    inMask |= 1u << m;
                    if (identifiesMap (layout, c))
                        identifyMask |= 1u << m;
                }
        auto preset = pr.preset.load (std::memory_order_relaxed);
        const bool oneMap = inMask != 0 && (inMask & (inMask - 1)) == 0;
        if (oneMap && (preset < 0 || inMask != 1u << preset))
        {
            if (preset >= 0)
            {
                pr.awaitingRelease.fill (false);   // the other map's half-pairs mean nothing now
                pr.takeoverReset.store (true);     // its faders' pickups too
            }
            for (int m = 0; m < count; ++m)
                if (inMask == 1u << m)
                    preset = m;
            configVersion.fetch_add (1);           // remembered with the profile
        }
        // a control message no map knows: the map in use does not have it (the keyboard is on another
        // preset, or this is a control of it nobody measured). Bank select is not a control.
        auto stray = pr.stray.load (std::memory_order_relaxed);
        auto shared = pr.sharedControl.load (std::memory_order_relaxed);
        const bool unknownControl = inMask == 0 && type == KeyBinding::CC && port == KeyBinding::MainPort
                                 && ! isPerformance (0xb0, number) && number != 0 && number != 32;
        if (unknownControl)
            stray = true;
        else if (preset >= 0 && inMask == 1u << preset)
            stray = false;                         // evidence for the map in use
        // a fader or fader button of one map that another map binds too: it cannot tell them apart
        if (preset >= 0 || unknownControl)
            shared = false;
        else if (identifyMask != 0)
            shared = true;
        setMapState (pr, preset, stray, shared);
        if (preset < 0 && inMask != 0)
        {
            for (int m = count; --m >= 0;)
                if ((inMask & (1u << m)) != 0)
                    chosen = m;                    // the first map that knows it
            agreeMask = inMask;                    // more than one knows it: act only where they agree
        }
    }
    const auto& map = chosen >= 0 ? pr.maps[(size_t) chosen] : pr.active();
    bool consumed = false;
    for (int c = 0; c < layout.numControls; ++c)
    {
        const auto k = unpack (map[(size_t) c].load (std::memory_order_relaxed));
        if (! matches (k.binding))
            continue;
        bool agreed = true;
        for (int m = 0; m < kMaxKeyMaps && agreeMask != 0; ++m)
            if ((agreeMask & (1u << m)) != 0 && ! matches (bindingOf (pr.maps[(size_t) m], c)))
                agreed = false;
        if (! agreed)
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
                float out = 0.0f;
                if (effectFocus >= 0)
                {
                    const auto now = host.getEffectKnob (k.param);
                    if (now < 0.0f)
                        break;
                    if (kind == KeyControlKind::Encoder)
                        host.setEffectKnob (k.param, std::clamp (now + (float) step / 64.0f, 0.0f, 1.0f));
                    else if (pr.takeover[(size_t) c].apply (v01, now, out))
                        host.setEffectKnob (k.param, out);
                    break;
                }
                auto* inst = focus >= 0 ? host.instrument (focus) : nullptr;
                if (inst == nullptr)
                    break;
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
    return consumed || agreeMask != 0;   // a control either way: never the board's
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
        // the factory maps go back to the layout's; learned maps are what the hardware sends: kept
        const auto preset = p->preset.load(), choice = p->mapChoice.load();
        const auto count = p->numMaps.load();
        std::array<std::array<uint64_t, kMaxKeyControls>, kMaxKeyMaps> learned {};
        for (int m = 0; m < count; ++m)
            for (int c = 0; c < kMaxKeyControls; ++c)
                learned[(size_t) m][(size_t) c] = p->maps[(size_t) m][(size_t) c].load();
        const auto names = p->mapNames;
        applyLayout (*p, p->layout.load());
        for (int m = p->factoryMaps.load(); m < count; ++m)
        {
            for (int c = 0; c < kMaxKeyControls; ++c)
                p->maps[(size_t) m][(size_t) c].store (learned[(size_t) m][(size_t) c]);
            p->mapNames[(size_t) m] = names[(size_t) m];
        }
        p->numMaps.store (count);
        if (count > 1)
        {
            p->preset.store (preset);       // the keyboard is still on the map it was on
            p->mapChoice.store (choice);    // and the player's choice stays
        }
        configVersion.fetch_add (1);
    }
}

KeyBinding KeyboardHub::factoryBinding (const KeyboardLayout& l, int map, int c) noexcept
{
    if (c < 0 || c >= l.numControls)
        return {};
    return map == 0 ? l.controls[(size_t) c].defaults.binding : (map == 1 && l.hasAltMap ? l.controls[(size_t) c].altBinding : KeyBinding {});
}

bool KeyboardHub::identifiesMap (const KeyboardLayout& l, int c) noexcept
{
    const auto& control = l.controls[(size_t) c];
    return control.identifiesMap || control.kind == KeyControlKind::Fader || control.underFaders;
}

void KeyboardHub::setMapState (Profile& p, int preset, bool stray, bool sharedControl) noexcept
{
    const bool presetChanged = p.preset.exchange (preset, std::memory_order_relaxed) != preset;
    const bool strayChanged = p.stray.exchange (stray, std::memory_order_relaxed) != stray;
    const bool sharedChanged = p.sharedControl.exchange (sharedControl, std::memory_order_relaxed) != sharedControl;
    if (presetChanged || strayChanged || sharedChanged)
        p.mapStatusVersion.fetch_add (1, std::memory_order_relaxed);
}

int KeyboardHub::getPreset (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->presetIndex() : 0;
}

void KeyboardHub::setPreset (int preset, int profile) noexcept
{
    auto* p = get (profile);
    if (p == nullptr || p->numMaps.load() < 2)
        return;
    preset = std::clamp (preset, -1, p->numMaps.load() - 1);
    if (preset < 0)
        p->mapChoice.store (-1);        // found again from what arrives
    else if (p->mapChoice.load() >= 0)
        p->mapChoice.store (preset);    // a fixed choice stays fixed, on this map
    setMapState (*p, preset, false);
    p->mapStatusVersion.fetch_add (1);
    p->awaitingRelease.fill (false);
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
}

int KeyboardHub::getMapChoice (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->mapChoice.load() : -1;
}

void KeyboardHub::setMapChoice (int map, int profile) noexcept
{
    auto* p = get (profile);
    if (p == nullptr || p->numMaps.load() < 2)
        return;
    map = std::clamp (map, -1, p->numMaps.load() - 1);
    p->mapChoice.store (map);
    // Auto starts from the map in use (nothing changes until a message only another map binds arrives)
    setMapState (*p, map >= 0 ? map : p->preset.load(), false);
    p->mapStatusVersion.fetch_add (1);
    p->awaitingRelease.fill (false);
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
}

juce::String KeyboardHub::mapId (int map, int factoryMaps)
{
    return map < factoryMaps ? juce::String (map == 1 ? "b" : "a") : "learned-" + juce::String (map - factoryMaps + 1);
}

int KeyboardHub::mapFromId (const juce::String& id, int factoryMaps, int numMaps)
{
    auto index = id == "a" ? 0 : (id == "b" && factoryMaps > 1 ? 1 : -1);
    if (id.startsWith ("learned-"))
        if (const auto n = id.fromFirstOccurrenceOf ("learned-", false, false).getIntValue(); n >= 1 && factoryMaps + n - 1 < numMaps)
            index = factoryMaps + n - 1;
    return index < numMaps ? index : -1;
}

int KeyboardHub::getMapCount (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->numMaps.load() : 1; }
int KeyboardHub::getFactoryMapCount (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->factoryMaps.load() : 1; }

juce::String KeyboardHub::getMapName (int map, int profile) const
{
    const auto* p = get (profile);
    if (p == nullptr || map < 0 || map >= p->numMaps.load())
        return {};
    if (map < p->factoryMaps.load())
        return juce::String (layoutOf (profile).mapNames[(size_t) std::min (map, 1)]);
    const auto& name = p->mapNames[(size_t) map];
    return name.isNotEmpty() ? name : "learned map " + juce::String (map - p->factoryMaps.load() + 1);
}

bool KeyboardHub::removeLearnedMap (int map, int profile)
{
    auto* p = get (profile);
    if (p == nullptr || map < p->factoryMaps.load() || map >= p->numMaps.load())
        return false;
    const auto count = p->numMaps.load();
    const auto preset = p->preset.load(), choice = p->mapChoice.load();
    // a choice fixed on the map forgotten goes back to Auto (found again); one on a later map follows it
    p->mapChoice.store (choice == map ? -1 : (choice > map ? choice - 1 : choice));
    p->numMaps.store (count - 1);   // shrink first: the audio thread never reads past it
    for (int m = map; m + 1 < count; ++m)
    {
        for (int c = 0; c < kMaxKeyControls; ++c)
            p->maps[(size_t) m][(size_t) c].store (p->maps[(size_t) m + 1][(size_t) c].load());
        p->mapNames[(size_t) m] = p->mapNames[(size_t) m + 1];
    }
    p->mapNames[(size_t) count - 1] = {};
    setMapState (*p, preset == map ? (count - 1 > 1 ? -1 : 0) : (preset > map ? preset - 1 : preset), false);
    if (count - 1 < 2)
        p->mapChoice.store (-1);    // one map left: nothing to choose
    p->mapStatusVersion.fetch_add (1);
    p->awaitingRelease.fill (false);
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
    return true;
}

bool KeyboardHub::isMapRecognised (int profile) const noexcept
{
    const auto* p = get (profile);
    return p == nullptr || p->numMaps.load() < 2 || p->mapChoice.load() >= 0 || (p->preset.load() >= 0 && ! p->stray.load());
}

uint32_t KeyboardHub::getMapStatusVersion (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr ? p->mapStatusVersion.load() : 0;
}

bool KeyboardHub::hasControlArrived (int profile) const noexcept
{
    const auto* p = get (profile);
    return p != nullptr && p->controlSeen.load();
}

juce::String KeyboardHub::mapStatus (int profile) const
{
    const auto* p = get (profile);
    if (p == nullptr || p->numMaps.load() < 2)
        return {};
    const auto& layout = layoutOf (profile);
    const juce::String name (layout.name), pick ("pick the map in Keys > Pads & mapping");
    const auto preset = p->presetIndex();
    if (p->mapChoice.load() >= 0)
        return name + ": " + getMapName (preset, profile) + ", picked in Keys > Pads & mapping";

    // What settles the map from any known preset: a control that, in every map, sends a message only
    // that map binds (faders first, then fader buttons, then the rest). The Oxygen: B1 (Dec 5 CC 15
    // value 0, Dec 14 CC 49); never F1, whose Dec 14 CC 33 is the Dec 5 map's K2.
    const auto count = p->numMaps.load();
    const auto bindingOf = [p] (int m, int c) { return unpack (p->maps[(size_t) m][(size_t) c].load()).binding; };
    const auto sendsSame = [] (const KeyBinding& a, const KeyBinding& b)
    {
        return a.type != KeyBinding::None && a.type == b.type && a.number == b.number && a.port == b.port
            && (a.channel == 0 || b.channel == 0 || a.channel == b.channel)
            && (a.value == KeyBinding::kAnyValue || b.value == KeyBinding::kAnyValue || a.value == b.value);
    };
    const auto settles = [&] (int c)
    {
        for (int m = 0; m < count; ++m)
        {
            const auto b = bindingOf (m, c);
            if (b.type == KeyBinding::None)
                return false;
            for (int o = 0; o < count; ++o)
                for (int oc = 0; oc < layout.numControls && o != m; ++oc)
                    if (sendsSame (b, bindingOf (o, oc)))
                        return false;
        }
        return true;
    };
    int settle = -1;
    for (int pass = 0; pass < 3 && settle < 0; ++pass)
        for (int c = 0; c < layout.numControls && settle < 0; ++c)
        {
            const auto& control = layout.controls[(size_t) c];
            const auto group = control.kind == KeyControlKind::Fader ? 0 : (control.underFaders ? 1 : 2);
            if (group == pass && settles (c))
                settle = c;
        }
    auto settleOr = pick;
    if (settle >= 0)
    {
        auto phrase = learnPhrase (layout, settle).upToLastOccurrenceOf (" (", false, false);   // "Press the button under fader 1"
        settleOr = phrase.substring (0, 1).toLowerCase() + phrase.substring (1) + " or " + pick;
    }
    if (isMapRecognised (profile))
        return name + ": " + getMapName (preset, profile) + ", found automatically - if that is wrong, " + settleOr;
    if (preset >= 0)   // the last control message is on no map: the map in use does not have it
        return name + ": " + getMapName (preset, profile) + " in use, but that control is not on it - if the keyboard is on "
               "another preset, " + settleOr + "; if not, Learn this keyboard";
    // the control just moved is on more than one preset's map: moving it again never settles it
    if (p->sharedControl.load())
        return name + ": preset not recognised - that control is on more than one preset's map: " + settleOr;
    return name + ": preset not recognised - " + settleOr + " (on another preset: " + juce::String (layout.presetHint)
           + " first, or Learn this keyboard)";
}

juce::String KeyboardHub::learnPhrase (const KeyboardLayout& l, int control)
{
    if (control < 0 || control >= l.numControls)
        return {};
    const auto& k = l.controls[(size_t) control];
    int ordinal = 0;   // among the controls of its kind
    for (int c = 0; c <= control; ++c)
    {
        const auto& o = l.controls[(size_t) c];
        if (o.kind == k.kind && o.underFaders == k.underFaders)
            ++ordinal;
    }
    const juce::String name (k.name), n (ordinal);
    switch (k.kind)
    {
        case KeyControlKind::Fader:   return "Move fader " + n + " (" + name + ")";
        case KeyControlKind::Knob:    return "Turn knob " + n + " (" + name + ")";
        case KeyControlKind::Encoder: return "Turn " + name;
        case KeyControlKind::Button:  break;
    }
    return k.underFaders ? "Press the button under fader " + n + " (" + name + ")" : "Press " + name;
}

bool KeyboardHub::beginMapLearn (int profile)
{
    auto* p = get (profile);
    if (p == nullptr || p->numMaps.load() >= kMaxKeyMaps)
        return false;
    cancelLearn();
    const auto& l = layoutOf (profile);
    // faders, the buttons under them, then (optional) knobs, encoders and the other main-port buttons
    int steps = 0;
    const auto addIf = [&] (auto&& wanted)
    {
        for (int c = 0; c < l.numControls; ++c)
            if (wanted (l.controls[(size_t) c]))
                mapLearnControls[(size_t) steps++] = c;
    };
    addIf ([] (const KeyLayoutControl& k) { return k.kind == KeyControlKind::Fader; });
    addIf ([] (const KeyLayoutControl& k) { return k.kind == KeyControlKind::Button && k.underFaders; });
    mapLearnRequired = steps;
    addIf ([] (const KeyLayoutControl& k) { return k.kind == KeyControlKind::Knob || k.kind == KeyControlKind::Encoder; });
    addIf ([] (const KeyLayoutControl& k)
    {
        return k.kind == KeyControlKind::Button && ! k.underFaders && k.defaults.binding.type != KeyBinding::Mmc
            && k.defaults.binding.port == KeyBinding::MainPort;
    });
    if (steps == 0)
        return false;
    mapLearnSteps = steps;
    mapLearnBase = p->activeIndex();
    for (auto& c : mapLearnCaptures)
        c.store (0);
    mapLearnLast.store (-1);
    mapLearnRefused.store (-1);
    mapLearnStep.store (0);
    mapLearnReleaseClear.store (true);
    mapLearnProfile.store (profile, std::memory_order_release);
    return true;
}

bool KeyboardHub::isMapLearning (int profile) const noexcept { return mapLearnProfile.load() == profile && profile >= 0; }
int KeyboardHub::getMapLearnStep() const noexcept { return mapLearnStep.load(); }
int KeyboardHub::getMapLearnStepCount() const noexcept { return mapLearnProfile.load() >= 0 ? mapLearnSteps : 0; }
int KeyboardHub::getMapLearnRequiredSteps() const noexcept { return mapLearnProfile.load() >= 0 ? mapLearnRequired : 0; }

int KeyboardHub::getMapLearnStepControl (int step) const noexcept
{
    return mapLearnProfile.load() >= 0 && step >= 0 && step < mapLearnSteps ? mapLearnControls[(size_t) step] : -1;
}

int KeyboardHub::getMapLearnControl (int profile) const noexcept
{
    return isMapLearning (profile) ? getMapLearnStepControl (mapLearnStep.load()) : -1;
}

KeyBinding KeyboardHub::getMapLearnCapture (int step) const noexcept
{
    return step >= 0 && step < kMaxKeyControls ? unpack (mapLearnCaptures[(size_t) step].load()).binding : KeyBinding {};
}

juce::String KeyboardHub::mapLearnPrompt() const
{
    const auto profile = mapLearnProfile.load();
    if (profile < 0)
        return {};
    const auto step = mapLearnStep.load();
    if (step >= mapLearnSteps)
        return "All " + juce::String (mapLearnSteps) + " steps done: Save map keeps them as a map of this keyboard";
    auto text = "Step " + juce::String (step + 1) + " of " + juce::String (mapLearnSteps) + ": "
                + learnPhrase (layoutOf (profile), mapLearnControls[(size_t) step]);
    if (step >= mapLearnRequired)
        text << "  (optional: Save map now if you are done)";
    return text;
}

juce::String KeyboardHub::mapLearnCheck() const
{
    const auto profile = mapLearnProfile.load();
    const auto last = mapLearnLast.load();
    if (profile < 0 || last < 0 || last >= mapLearnSteps)
        return {};
    const auto b = getMapLearnCapture (last);
    if (b.type == KeyBinding::None)
        return {};
    const juce::String name (layoutOf (profile).controls[(size_t) mapLearnControls[(size_t) last]].name);
    return name + ": " + (b.type == KeyBinding::CC ? "CC " : "note ") + juce::String (b.number)
           + (b.type == KeyBinding::CC && layoutOf (profile).controls[(size_t) mapLearnControls[(size_t) last]].kind == KeyControlKind::Button
                  ? " (value " + juce::String (b.value) + ")" : juce::String());
}

juce::String KeyboardHub::mapLearnRefusal() const
{
    const auto cc = mapLearnRefused.load();
    if (mapLearnProfile.load() < 0 || cc < 0)
        return {};
    const char* what = cc == 1 ? "mod wheel" : cc == 2 ? "breath" : cc == 4 ? "foot pedal" : cc == 11 ? "expression"
                     : cc == 64 ? "sustain pedal" : cc == 65 ? "portamento" : cc == 66 ? "sostenuto" : cc == 67 ? "soft pedal"
                     : "channel mode";
    return "CC " + juce::String (cc) + " (" + what + ") is a performance controller: it stays with the instrument - Skip this control";
}

void KeyboardHub::mapLearnSkip() noexcept
{
    if (mapLearnProfile.load() < 0)
        return;
    mapLearnRefused.store (-1);
    const auto step = mapLearnStep.load();
    if (step < mapLearnSteps)
    {
        mapLearnCaptures[(size_t) step].store (0);
        mapLearnStep.store (step + 1);
    }
}

void KeyboardHub::mapLearnBack() noexcept
{
    if (mapLearnProfile.load() < 0)
        return;
    const auto step = std::max (0, mapLearnStep.load() - 1);
    mapLearnCaptures[(size_t) step].store (0);
    mapLearnStep.store (step);
    if (mapLearnLast.load() >= step)
        mapLearnLast.store (step - 1);
    mapLearnRefused.store (-1);
    mapLearnReleaseClear.store (true);
}

void KeyboardHub::cancelMapLearn() noexcept
{
    mapLearnProfile.store (-1);
}

bool KeyboardHub::mapLearnMessage (Profile& pr, int status, int channel, int d1, int d2, bool noteOn, bool noteOff) noexcept
{
    juce::ignoreUnused (channel);
    const bool cc = status == 0xb0;
    if (! cc && ! noteOn && ! noteOff)
        return false;
    if (cc && isPerformance (status, d1))
    {
        // mod wheel, sustain...: still the instrument's. A control that sends it cannot be learned: say so
        if (const auto s = mapLearnStep.load (std::memory_order_acquire); s >= 0 && s < mapLearnSteps)
            mapLearnRefused.store (d1);
        return false;
    }
    if (mapLearnReleaseClear.exchange (false, std::memory_order_acquire))
        mapLearnRelease = {};
    // the release of the button just taken
    if (auto& r = mapLearnRelease; r.type != KeyBinding::None && r.number == d1
        && ((cc && r.type == KeyBinding::CC && (d2 == 0 || d2 == r.value)) || (! cc && r.type == KeyBinding::Note && noteOff)))
    {
        // a release that repeats the press's value: a paired (CC, value) button, which keeps its value
        // (marked in the capture's unused param)
        if (cc && d2 == r.value && r.step < kMaxKeyControls)
        {
            auto raw = mapLearnCaptures[(size_t) r.step].load();
            auto k = unpack (raw);
            if (k.binding.type == KeyBinding::CC && k.binding.number == d1 && k.binding.value == r.value)
            {
                k.param = 1;
                mapLearnCaptures[(size_t) r.step].compare_exchange_strong (raw, pack (k));   // unless Back cleared it
            }
        }
        r = {};
        return true;
    }
    const auto step = mapLearnStep.load (std::memory_order_acquire);
    const auto& layout = KeyboardLayouts::get (pr.layout.load (std::memory_order_relaxed));
    if (step < 0 || step >= mapLearnSteps)
        return cc;   // all done: the controls wait for Save
    const auto control = mapLearnControls[(size_t) step];
    const auto kind = layout.controls[(size_t) control].kind;
    const bool button = kind == KeyControlKind::Button;
    if (! cc && ! (button && noteOn))
        return false;   // keys play on (a note-off of a taken button was swallowed above)
    // a CC (or note) an earlier step took: a fader still moving, a button pressed again. A button
    // may share an earlier button's CC with a value of its own (value-encoded buttons).
    for (int s = 0; s < mapLearnSteps; ++s)
    {
        if (s == step)
            continue;
        const auto taken = getMapLearnCapture (s);
        if (taken.type == KeyBinding::None || taken.number != d1 || taken.type != (cc ? KeyBinding::CC : KeyBinding::Note))
            continue;
        const bool takenButton = layout.controls[(size_t) mapLearnControls[(size_t) s]].kind == KeyControlKind::Button;
        if (! (button && takenButton && cc && taken.value != d2))
            return true;
    }
    KeyControlConfig k;
    k.binding.type = cc ? KeyBinding::CC : KeyBinding::Note;
    k.binding.number = (uint8_t) d1;
    k.binding.value = (uint8_t) d2;
    auto expected = step;
    if (! mapLearnStep.compare_exchange_strong (expected, step + 1))
        return true;   // the UI moved the step meanwhile
    mapLearnCaptures[(size_t) step].store (pack (k));
    mapLearnLast.store (step);
    mapLearnRefused.store (-1);
    if (button)
        mapLearnRelease = { k.binding.type, (uint8_t) d1, (uint8_t) d2, (uint8_t) step };
    return true;
}

int KeyboardHub::finishMapLearn (const juce::String& name)
{
    const auto profile = mapLearnProfile.load();
    auto* p = get (profile);
    if (p == nullptr)
        return -1;
    mapLearnProfile.store (-1);
    const auto& layout = layoutOf (profile);
    const auto base = std::clamp (mapLearnBase, 0, p->numMaps.load() - 1);
    // the map starts as the one the keyboard was on; each step taken replaces its control's binding
    std::array<KeyControlConfig, kMaxKeyControls> map {};
    std::array<bool, kMaxKeyControls> learned {};
    for (int c = 0; c < kMaxKeyControls; ++c)
        map[(size_t) c] = unpack (p->maps[(size_t) base][(size_t) c].load());
    bool any = false;
    for (int s = 0; s < mapLearnSteps; ++s)
    {
        auto b = getMapLearnCapture (s);
        if (b.type == KeyBinding::None)
            continue;
        const auto c = mapLearnControls[(size_t) s];
        const bool button = layout.controls[(size_t) c].kind == KeyControlKind::Button;
        // a button keeps its value only when another button shares its CC (value-encoded); else it is
        // momentary (any value presses, 0 releases); faders and knobs take any value
        bool shared = false;
        for (int o = 0; o < mapLearnSteps && button && b.type == KeyBinding::CC; ++o)
        {
            const auto other = getMapLearnCapture (o);
            shared = shared || (o != s && other.type == KeyBinding::CC && other.number == b.number
                                && layout.controls[(size_t) mapLearnControls[(size_t) o]].kind == KeyControlKind::Button);
        }
        // ... or when its release repeated the press's value (a lone paired button: any-value would
        // read a value 0 press as a release)
        const bool paired = button && b.type == KeyBinding::CC && unpack (mapLearnCaptures[(size_t) s].load()).param != 0;
        if (! shared && ! paired)
            b.value = KeyBinding::kAnyValue;
        b.channel = 0;
        b.port = KeyBinding::MainPort;
        map[(size_t) c].binding = b;
        learned[(size_t) c] = true;
        any = true;
    }
    if (! any)
        return -1;
    // a control kept from the base map gives way where a learned one now sends the same
    const auto overlaps = [] (const KeyBinding& a, const KeyBinding& b)
    {
        return a.type != KeyBinding::None && a.type == b.type && a.number == b.number && a.port == b.port
            && (a.value == KeyBinding::kAnyValue || b.value == KeyBinding::kAnyValue || a.value == b.value);
    };
    for (int c = 0; c < layout.numControls; ++c)
        for (int o = 0; o < layout.numControls && ! learned[(size_t) c]; ++o)
            if (learned[(size_t) o] && overlaps (map[(size_t) c].binding, map[(size_t) o].binding))
                map[(size_t) c].binding = {};
    // the same preset learned again replaces its earlier learned map (two equal maps could never be
    // told apart)
    auto target = p->numMaps.load();
    for (int m = p->factoryMaps.load(); m < p->numMaps.load(); ++m)
    {
        bool same = true;
        for (int c = 0; c < layout.numControls && same; ++c)
            if (identifiesMap (layout, c))
                same = unpack (p->maps[(size_t) m][(size_t) c].load()).binding == map[(size_t) c].binding;
        if (same)
            target = m;
    }
    if (target >= kMaxKeyMaps)
        return -1;
    for (int c = 0; c < kMaxKeyControls; ++c)
        p->maps[(size_t) target][(size_t) c].store (pack (map[(size_t) c]));
    p->mapNames[(size_t) target] = name.isNotEmpty() ? name : "learned " + juce::Time::getCurrentTime().formatted ("%b %d").replace (" 0", " ");
    if (target == p->numMaps.load())
        p->numMaps.store (target + 1);
    if (p->mapChoice.load() >= 0)
        p->mapChoice.store (target);   // a fixed choice: the preset just learned is the one the keyboard is on
    setMapState (*p, target, false);
    p->awaitingRelease.fill (false);
    p->takeoverReset.store (true);
    configVersion.fetch_add (1);
    return target;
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
        cancelMapLearn();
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
        cancelMapLearn();
        p->padLearnWanted.store (0);
        p->learnControl.store (control);
    }
}

int KeyboardHub::getControlLearn (int profile) const noexcept { const auto* p = get (profile); return p != nullptr ? p->learnControl.load() : -1; }

void KeyboardHub::cancelLearn() noexcept
{
    cancelMapLearn();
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
    root->setProperty ("loopToggle", 1);
    const auto* p = get (profile);
    if (p == nullptr)
        return juce::var (root);
    root->setProperty ("controls", controlsToVar (layout, p->maps[0]));
    // the second factory map, the learned maps and which one the keyboard is on (older versions
    // ignore them)
    const auto factory = p->factoryMaps.load(), count = p->numMaps.load();
    if (factory > 1)
        root->setProperty ("altControls", controlsToVar (layout, p->maps[1]));
    if (count > factory)
    {
        juce::Array<juce::var> learned;
        for (int m = factory; m < count; ++m)
        {
            auto* o = new juce::DynamicObject();
            o->setProperty ("name", p->mapNames[(size_t) m]);
            o->setProperty ("controls", controlsToVar (layout, p->maps[(size_t) m]));
            learned.add (juce::var (o));
        }
        root->setProperty ("learnedMaps", learned);
    }
    if (const auto preset = p->presetIndex(); count > 1 && preset >= 0)
        root->setProperty ("preset", mapId (preset, factory));
    if (const auto choice = p->mapChoice.load(); count > 1 && choice >= 0)
        root->setProperty ("mapChoice", mapId (choice, factory));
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
    const bool migrateLoop = ! v.hasProperty ("loopToggle");
    controlsFromVar (layout, v.getProperty ("controls", {}), p->maps[0], stale ? 0 : -1, migrateLoop);
    const auto factory = p->factoryMaps.load();
    if (factory > 1)
        controlsFromVar (layout, v.getProperty ("altControls", {}), p->maps[1], stale ? 1 : -1, migrateLoop);
    // learned maps: what the hardware sends, kept even when the factory map is newer
    auto count = factory;
    if (const auto* learned = v.getProperty ("learnedMaps", {}).getArray())
        for (const auto& entry : *learned)
            if (count < kMaxKeyMaps && entry.isObject())
            {
                for (int c = 0; c < kMaxKeyControls; ++c)   // unsaved controls: the layout's targets, unbound
                {
                    auto k = c < layout.numControls ? layout.controls[(size_t) c].defaults : KeyControlConfig {};
                    k.binding = {};
                    p->maps[(size_t) count][(size_t) c].store (pack (k));
                }
                controlsFromVar (layout, entry.getProperty ("controls", {}), p->maps[(size_t) count], -1, migrateLoop);
                p->mapNames[(size_t) count] = entry.getProperty ("name", "").toString();
                ++count;
            }
    p->numMaps.store (count);
    // the map the keyboard was on, and the player's fixed choice (none: Auto). Nothing saved: found again
    // from what arrives
    const auto choice = count > 1 ? mapFromId (v.getProperty ("mapChoice", "").toString(), factory, count) : -1;
    const auto index = count > 1 ? mapFromId (v.getProperty ("preset", "").toString(), factory, count) : 0;
    p->mapChoice.store (choice);
    setMapState (*p, choice >= 0 ? choice : index, false);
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
                                   int staleMap, bool migrateLoop)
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
            if (staleMap >= 0)
                k.binding = factoryBinding (layout, staleMap, c);
            // Maps saved before the loop toggle: the Oxygen Loop button's old default becomes it.
            if (migrateLoop && juce::String (layout.id).compare ("oxygen49") == 0 && juce::String (layout.controls[(size_t) c].name).compare ("Loop") == 0
                && k.target == KeyTarget::PadBankNext && k.binding == layout.controls[(size_t) c].defaults.binding)
            {
                k.target = KeyTarget::Action;
                k.param = (int) Action::ToggleSongLoop;
            }
            map[(size_t) c].store (pack (k));
        }
}
} // namespace lm
