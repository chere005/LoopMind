#include "PedalboardCore.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
constexpr double kHoldSeconds = 0.6;      // Engine::kHoldSeconds: HOLD BANK steps the preset, HOLD STOMP-REVERB recalls one
constexpr double kToeHintSeconds = 0.3;   // Engine::kToeHintSeconds: the pedal's own CC decides the mode
constexpr size_t kPedalboard = (size_t) BoardMode::Pedalboard;

/** The switches with a 600 ms hold on a momentary board (defaultBoardHold, PEDALBOARD): BANK steps
    the preset, STOMP / MODULATION / DELAY / REVERB recall preset 1-4 of the current page (A-D: no hold). */
constexpr bool hasPresetHold (BoardSlot slot) noexcept
{
    return slot == BoardSlot::BankUp || slot == BoardSlot::BankDown || (slot >= BoardSlot::Stomp && slot <= BoardSlot::Reverb);
}
}

PedalboardCore::PedalboardCore()
{
    for (int s = 0; s < kNumBoardSlots; ++s)
        stomp[(size_t) s].store (table[kPedalboard][(size_t) s]);
    pressedAt.fill (-1);
}

PedalboardCore::~PedalboardCore()
{
    delete pending.exchange (nullptr);
    delete active.exchange (nullptr);
    collectGarbage();
}

//==============================================================================
// message thread

void PedalboardCore::prepare (double rate, int block)
{
    sampleRate = rate > 0.0 ? rate : 48000.0;
    maxBlock = std::max (1, block);
    install (installedChain);
}

void PedalboardCore::install (const PedalboardChain& chain)
{
    installedChain = chain;
    auto next = std::make_unique<Installed>();
    next->chain = chain;
    next->indexOfCode.fill (-1);
    for (int i = 0; i < chain.size(); ++i)
        if (const auto code = chain.codes[(size_t) i]; code >= 0 && code < kTrackChainSize)
            next->indexOfCode[(size_t) code] = i;
    next->stack = std::make_unique<MixerFxStack> (chain.stack);
    next->stack->prepare (sampleRate, maxBlock);
    next->latency = next->stack->latencySamples();
    latency.store (next->latency);
    // a chain the audio thread has not taken yet is replaced
    delete pending.exchange (next.release(), std::memory_order_acq_rel);
}

void PedalboardCore::setAssignments (const BoardStomps::Table& newTable)
{
    table = newTable;
    for (int s = 0; s < kNumBoardSlots; ++s)
        stomp[(size_t) s].store (table[kPedalboard][(size_t) s]);
}

void PedalboardCore::setMapping (const juce::var& v)
{
    if (v.isVoid() || v.isUndefined())
        mapping.clearAll();   // the built-in LoopMind profile only
    else
        mapping.fromVar (v);
}

PedalboardChain PedalboardCore::currentChain() const
{
    // the chain not yet taken by the audio thread is the newest
    const auto* chain = current();
    if (chain == nullptr || chain->stack == nullptr)
        return installedChain;
    auto result = chain->chain;
    result.stack = chain->stack->currentConfig();
    return result;
}

void PedalboardCore::collectGarbage()
{
    for (;;)
    {
        const auto scope = retiredFifo.read (1);
        if (scope.blockSize1 <= 0)
            break;
        delete retired[(size_t) scope.startIndex1];
        retired[(size_t) scope.startIndex1] = nullptr;
    }
}

std::optional<FxSlotConfig> PedalboardCore::readEffect (int code) const
{
    const auto* chain = current();
    if (chain == nullptr || code < 0 || code >= kTrackChainSize || chain->indexOfCode[(size_t) code] < 0)
        return std::nullopt;
    return chain->stack->readSlot (chain->indexOfCode[(size_t) code]);
}

bool PedalboardCore::setEffect (int code, const FxSlotConfig& slot)
{
    const auto* chain = current();
    if (chain == nullptr || code < 0 || code >= kTrackChainSize || chain->indexOfCode[(size_t) code] < 0)
        return false;
    return chain->stack->updateSlot (chain->indexOfCode[(size_t) code], slot);
}

int PedalboardCore::effectState (int code) const
{
    const auto* chain = current();
    if (chain == nullptr || code < 0 || code >= kTrackChainSize || chain->indexOfCode[(size_t) code] < 0)
        return -1;
    return stateOfIndex (*chain, chain->indexOfCode[(size_t) code]);
}

int PedalboardCore::stateOfIndex (const Installed& chain, int index) const noexcept
{
    const auto slot = chain.stack->readSlot (index);
    return slot ? (slot->bypassed ? 0 : 1) : -1;
}

int PedalboardCore::stompState (BoardSlot slot) const
{
    if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots)
        return -1;
    const auto code = stomp[(size_t) slot].load();
    if (BoardStomps::isPedal (code))
    {
        const auto target = BoardStomps::pedalAim (code);
        if (effectState (BoardStomps::pedalEffect (target)) < 0)
            return -1;
        return aim.load() == target ? 1 : 0;
    }
    if (BoardStomps::isChain (code))
    {
        if (BoardStomps::chainType (code) == FxType::Wah)
            return effectState (code) < 0 ? -1 : (latch.load() ? 1 : 0);
        return effectState (code);
    }
    return -1;
}

PedalboardCore::PresetRequest PedalboardCore::takePresetRequest()
{
    return { presetSlotRequest.exchange (-1), presetStepRequest.exchange (0) };
}

//==============================================================================
// commands

void PedalboardCore::pressSlot (BoardSlot slot)
{
    const std::lock_guard guard (commandLock);
    const auto scope = commandFifo.write (1);
    if (scope.blockSize1 > 0)
        commands[(size_t) scope.startIndex1] = { Command::Press, (int) slot, 0.0f, false };
}

void PedalboardCore::pressEffect (int effectCode)
{
    const std::lock_guard guard (commandLock);
    const auto scope = commandFifo.write (1);
    if (scope.blockSize1 > 0)
        commands[(size_t) scope.startIndex1] = { Command::Toggle, effectCode, 0.0f, false };
}

void PedalboardCore::movePedal (float position, bool wahPosition)
{
    const std::lock_guard guard (commandLock);
    const auto scope = commandFifo.write (1);
    if (scope.blockSize1 > 0)
        commands[(size_t) scope.startIndex1] = { Command::Pedal, 0, std::clamp (position, 0.0f, 1.0f), wahPosition };
}

void PedalboardCore::runCommands() noexcept
{
    for (;;)
    {
        const auto scope = commandFifo.read (1);
        if (scope.blockSize1 <= 0)
            break;
        const auto command = commands[(size_t) scope.startIndex1];
        if (command.kind == Command::Press)
        {
            if (command.slot >= 0 && command.slot < kNumBoardSlots)
            {
                pressCount[(size_t) command.slot].fetch_add (1);
                toggleStomp ((BoardSlot) command.slot);
            }
        }
        else if (command.kind == Command::Toggle)
        {
            toggleEffect (command.slot);
        }
        else
        {
            pedal.store (command.value);
            setPedalWah (command.wah);
            applyPedal (command.value);
        }
    }
}

//==============================================================================
// audio thread

void PedalboardCore::adoptPending() noexcept
{
    if (retiredFifo.getFreeSpace() < 1 || pending.load (std::memory_order_acquire) == nullptr)
        return;   // a full return queue keeps the new chain waiting one more block
    auto* next = pending.exchange (nullptr, std::memory_order_acq_rel);
    if (next == nullptr)
        return;
    auto* old = active.exchange (next, std::memory_order_acq_rel);
    if (old != nullptr)
    {
        const auto scope = retiredFifo.write (1);
        retired[(size_t) scope.startIndex1] = old;
    }
    wahEngaged = false;
}

void PedalboardCore::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    adoptPending();
    runCommands();
    clock += numSamples;
    fireHolds();
    const auto* chain = current();
    if (chain == nullptr || numChannels <= 0 || numSamples <= 0)
        return;

    // the pedal in its VOL position is a volume on the input, ramped across the block
    const auto target = volumeTarget.load (std::memory_order_relaxed);
    if (volumeNow != 1.0f || target != 1.0f)
    {
        const auto step = (target - volumeNow) / (float) numSamples;
        for (int c = 0; c < numChannels; ++c)
        {
            auto gain = volumeNow;
            for (int i = 0; i < numSamples; ++i)
            {
                gain += step;
                channels[c][i] *= gain;
            }
        }
        volumeNow = target;
    }
    chain->stack->process (channels, numChannels, numSamples);
}

void PedalboardCore::handleMidi (const uint8_t* data, int size) noexcept
{
    MidiMatch hits[16];
    const auto n = mapping.match (data, size, hits, 16, BoardMode::Pedalboard);
    for (int i = 0; i < n; ++i)
    {
        const auto& hit = hits[i];
        const auto slot = hit.mapping.boardSlot;
        if (hit.released)
        {
            release (slot);
            continue;
        }
        if (hit.target.isContinuous())
        {
            if (slot == BoardSlot::ExpressionPedal || slot == BoardSlot::ExpressionPedal2)
            {
                pedal.store (hit.value);
                // the board's toe switch is hard-wired: the pedal's own CC says which position it is in
                setPedalWah (slot == BoardSlot::ExpressionPedal);
                applyPedal (hit.value);
            }
            continue;
        }
        if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots)
            continue;
        // The standalone FX plugin has no recorder. Keep A as a stomp switch.
        const auto action = slot == BoardSlot::A && hit.target == Target::action (Action::Cycle)
                                ? Action::StompSwitch : hit.target.getAction();
        // HOLD BANK UP / DOWN steps the preset, HOLD STOMP-REVERB recalls preset 1-4 of the page: on a
        // momentary switch the hold fires at 600 ms (fireHolds) and the tap waits for the release,
        // so holding never switches the effect as well (Engine::handleMidi, tapWaitsForRelease)
        const bool holds = hit.mapping.supportsHold() && hasPresetHold (slot);
        if (hit.mapping.supportsHold())
        {
            if (down[(size_t) slot])
                continue;   // a repeated high CC before the switch was released
            down[(size_t) slot] = true;
            pressedAt[(size_t) slot] = clock;
            holdArmed[(size_t) slot] = holds;
            tapOnRelease[(size_t) slot] = holds && action == Action::StompSwitch;
        }
        pressCount[(size_t) slot].fetch_add (1);
        if (action == Action::StompSwitch)
        {
            if (! holds)
                toggleStomp (slot);
        }
        else if (action == Action::TogglePedalMode)
        {
            toeSwitch();
        }
    }
}

void PedalboardCore::routeMidi (const juce::MidiBuffer& host, PedalboardLive& live,
                                PedalboardLive::Handle& handle) noexcept
{
    bool fromBoard = false;
    for (const auto metadata : host)
        if (metadata.numBytes > 0 && metadata.numBytes <= 3)
        {
            if (isMapped (metadata.data, metadata.numBytes))
                fromBoard = true;
            handleMidi (metadata.data, metadata.numBytes);
        }
    if (fromBoard)
        live.hostMidiArrived (handle);
    RawMidi direct;
    while (handle.inbox.pop (direct))   // the FBV's own port (only the live instance is sent to)
        handleMidi (direct.data, direct.size);
}

void PedalboardCore::idle (PedalboardLive::Handle& handle, int64_t elapsedSamples) noexcept
{
    adoptPending();
    runCommands();
    clock += std::max<int64_t> (0, elapsedSamples);
    fireHolds();
    RawMidi direct;
    while (handle.inbox.pop (direct))
        handleMidi (direct.data, direct.size);
}

void PedalboardCore::release (BoardSlot slot) noexcept
{
    if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots || ! down[(size_t) slot])
        return;
    down[(size_t) slot] = false;
    const bool tap = tapOnRelease[(size_t) slot] && holdArmed[(size_t) slot];   // after a fired hold: nothing
    holdArmed[(size_t) slot] = false;
    tapOnRelease[(size_t) slot] = false;
    if (tap)
        toggleStomp (slot);
}

void PedalboardCore::fireHolds() noexcept
{
    // runs as the clock moves (process, idle): a switch held 600 ms fires its hold while still down
    const auto holdSamples = (int64_t) std::llround (kHoldSeconds * sampleRate);
    for (int s = 0; s < kNumBoardSlots; ++s)
    {
        if (! holdArmed[(size_t) s] || ! down[(size_t) s] || clock - pressedAt[(size_t) s] < holdSamples)
            continue;
        holdArmed[(size_t) s] = false;
        // the message thread recalls the preset (building a chain allocates)
        if (s == (int) BoardSlot::BankUp || s == (int) BoardSlot::BankDown)
            presetStepRequest.fetch_add (s == (int) BoardSlot::BankUp ? 1 : -1);
        else
            presetSlotRequest.store (s - (int) BoardSlot::Stomp);   // STOMP-REVERB: preset 1-4 of the current page
    }
}

bool PedalboardCore::flip (int code) noexcept
{
    const auto* chain = current();
    if (chain == nullptr || code < 0 || code >= kTrackChainSize || chain->indexOfCode[(size_t) code] < 0)
        return false;
    const auto index = chain->indexOfCode[(size_t) code];
    auto slot = chain->stack->readSlot (index);
    if (! slot)
        return false;
    slot->bypassed = ! slot->bypassed;
    chain->stack->updateSlot (index, *slot);
    return true;
}

bool PedalboardCore::setParameter (int code, int parameter, float value) noexcept
{
    const auto* chain = current();
    if (chain == nullptr || code < 0 || code >= kTrackChainSize || chain->indexOfCode[(size_t) code] < 0
         || parameter < 0 || parameter >= kMaxFxParameters)
        return false;
    const auto index = chain->indexOfCode[(size_t) code];
    auto slot = chain->stack->readSlot (index);
    if (! slot)
        return false;
    slot->values[(size_t) parameter] = value;
    chain->stack->updateSlot (index, *slot);
    return true;
}

void PedalboardCore::toggleStomp (BoardSlot slot) noexcept
{
    const auto code = stomp[(size_t) slot].load();
    if (BoardStomps::isPedal (code))
    {
        aimPedal (BoardStomps::pedalAim (code));   // GAIN / WHAMMY / DLY TIME / WAH
        return;
    }
    if (BoardStomps::isPreset (code))
    {
        presetSlotRequest.store (BoardStomps::presetSlot (code));   // building a chain allocates: the message thread does it
        return;
    }
    toggleEffect (code);   // nothing assigned (or a plugin insert, which has no meaning here): nothing happens
}

void PedalboardCore::toggleEffect (int code) noexcept
{
    if (! BoardStomps::isChain (code))
        return;
    const auto* chain = current();
    if (chain == nullptr || chain->indexOfCode[(size_t) code] < 0)
        return;
    if (BoardStomps::chainType (code) == FxType::Wah)
    {
        // the wah on a switch is the latched wah: the pedal drives it without the toe switch
        const auto on = ! latch.load();
        latch.store (on);
        if (on)
            engageWah (true);
        else if (! pedalWah.load())
            engageWah (false);
        return;
    }
    if (flip (code) && BoardStomps::chainType (code) == FxType::Whammy && effectState (code) == 1)
        setParameter (code, WhammyParam::Pedal, pedal.load());
}

void PedalboardCore::aimPedal (PedalAim target) noexcept
{
    // pressing the aimed target again releases it: the pedal is the wah again
    const auto next = target == aim.load() ? PedalAim::Wah : target;
    const auto* chain = current();
    if (chain != nullptr && (target == PedalAim::Whammy || target == PedalAim::Wah))
    {
        const bool whammyOn = next == PedalAim::Whammy;   // WHAMMY and WAH exclude each other
        chain->stack->setEffectBypassed (FxType::Whammy, ! whammyOn);
        if (whammyOn)
            chain->stack->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, pedal.load());
    }
    aim.store (next);
    engageWah (next == PedalAim::Wah && pedalWah.load());
}

void PedalboardCore::engageWah (bool on) noexcept
{
    if (! on && latch.load())
        return;   // the latched wah stays on until its switch releases it
    const auto* chain = current();
    if (chain == nullptr)
        return;
    if (! on)
    {
        chain->stack->setEffectBypassed (FxType::Wah, true);
        wahEngaged = false;
        return;
    }
    if (chain->stack->setEffectBypassed (FxType::Wah, false))
        chain->stack->setWahPosition (pedal.load());
    wahEngaged = true;
}

void PedalboardCore::setPedalWah (bool wah) noexcept
{
    pedalModeClock = clock;
    if (pedalWah.load() == wah)
        return;
    pedalWah.store (wah);
    // the input volume stays where it was; the wah only plays while the pedal is not aimed elsewhere
    engageWah (wah && aim.load() == PedalAim::Wah);
}

void PedalboardCore::toeSwitch() noexcept
{
    // The toe switch (CC33) is only a hint: the CC the pedal then sends (34 = wah, 35 = volume)
    // decides. If a pedal CC just switched the mode, this press caused it.
    if (pedalModeClock >= 0 && clock - pedalModeClock < (int64_t) std::llround (kToeHintSeconds * sampleRate))
        return;
    setPedalWah (! pedalWah.load());
}

void PedalboardCore::applyPedal (float v) noexcept
{
    // The pedal's target in its WAH position: GAIN = Drive 1's drive, DLY TIME = the delay time
    // (100-800 ms). A Whammy that is on owns the pedal in both positions, unless GAIN or DLY TIME
    // is aimed. Otherwise VOL: a volume on the input; WAH (or the latched wah): the wah.
    const auto* chain = current();
    if (chain == nullptr)
        return;
    const auto pedalAimNow = aim.load();
    const bool aimedAtParameter = pedalAimNow == PedalAim::Gain || pedalAimNow == PedalAim::DelayTime;
    if (! aimedAtParameter && chain->stack->effectState (FxType::Whammy) == 1)
    {
        chain->stack->setEffectParameter (FxType::Whammy, WhammyParam::Pedal, v);
        return;
    }
    if (aimedAtParameter && pedalWah.load())
    {
        if (pedalAimNow == PedalAim::Gain)
        {
            const auto& spec = fxTypeInfo (FxType::Drive).parameters[DriveParam::Drive];
            setParameter (TrackSlot::Drive1, DriveParam::Drive, spec.minimum + v * (spec.maximum - spec.minimum));
        }
        else
        {
            chain->stack->setEffectParameter (FxType::Delay, DelayParam::Time,
                                              kPedalDelayMinMs + v * (kPedalDelayMaxMs - kPedalDelayMinMs));
        }
        return;
    }
    if (! pedalWah.load() && ! latch.load())
    {
        volumeTarget.store (v * v, std::memory_order_relaxed);   // the app's pedal taper: gain = v^2
        return;
    }
    if (pedalAimNow == PedalAim::Whammy)
        return;   // WHAMMY aimed but its slot is off: the wah stays out
    if (! wahEngaged)
        engageWah (true);
    chain->stack->setWahPosition (v);
}
} // namespace lm
