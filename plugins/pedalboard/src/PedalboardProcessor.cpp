#include "PedalboardProcessor.h"

#include "PedalboardEditor.h"
#include "PedalboardFbvPort.h"
#include "engine/AmpCab.h"
#include "engine/NamModel.h"

namespace lm
{
PedalboardProcessor::PedalboardProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      liveHandle (PedalboardLive::shared().add()),
      userFolder (FxPresets::defaultUserFolder())
{
    addParameter (inGain = new juce::AudioParameterFloat (juce::ParameterID { "inputGain", 1 }, "Input gain",
                                                          juce::NormalisableRange<float> (-24.0f, 24.0f, 0.1f), 0.0f));
    addParameter (outGain = new juce::AudioParameterFloat (juce::ParameterID { "outputGain", 1 }, "Output gain",
                                                           juce::NormalisableRange<float> (-24.0f, 12.0f, 0.1f), 0.0f));
    PedalboardState::hostName() = juce::PluginHostType::getHostPath() + " " + juce::PluginHostType().getHostDescription();
    // the sound a new instance starts from: the factory "Clean" preset on the app's default board
    reloadPresets();
    PedalboardState first;
    if (! presetList.empty())
    {
        first.applyPreset (presetList.front());
        currentPreset = 0;
    }
    NamLibrary::instance().scan();
    applyState (first);
    startTimerHz (30);
}

PedalboardProcessor::~PedalboardProcessor()
{
    stopTimer();
    PedalboardFbvPort::shared().listen (liveHandle->id, false);
    PedalboardLive::shared().remove (liveHandle);
}

int PedalboardProcessor::instanceNumber() const
{
    return liveHandle->id;
}

int PedalboardProcessor::instanceCount() const
{
    return PedalboardLive::shared().count();
}

//==============================================================================
void PedalboardProcessor::prepareToPlay (double rate, int block)
{
    sampleRate = rate > 0.0 ? rate : 48000.0;
    blockSize = std::max (1, block);
    lastIn = juce::Decibels::decibelsToGain (inGain->get());
    lastOut = juce::Decibels::decibelsToGain (outGain->get());
    core.prepare (sampleRate, blockSize);
    updateLatency();
}

bool PedalboardProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto in = layouts.getMainInputChannelSet();
    const auto out = layouts.getMainOutputChannelSet();
    if (out == juce::AudioChannelSet::stereo())
        return in == juce::AudioChannelSet::stereo() || in == juce::AudioChannelSet::mono();
    return out == juce::AudioChannelSet::mono() && in == juce::AudioChannelSet::mono();
}

void PedalboardProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer& midi)
{
    juce::ScopedNoDenormals noDenormals;
    const auto n = buffer.getNumSamples();
    const auto channels = std::min (getTotalNumOutputChannels(), buffer.getNumChannels());
    lastBlockMs.store (juce::Time::getMillisecondCounterHiRes(), std::memory_order_relaxed);

    // the board's control step is ours for this block, unless idleTick is in it right now (the instant a
    // stopped host starts playing): then this one block plays dry rather than wait
    int expected = kCoreFree;
    if (! coreOwner.compare_exchange_strong (expected, kCoreAudio, std::memory_order_acquire))
        return;
    struct Release { std::atomic<int>& owner; ~Release() { owner.store (kCoreFree, std::memory_order_release); } } release { coreOwner };

    // host MIDI: the app's mapping decides what is a board control; one that is makes this the live instance
    core.routeMidi (midi, PedalboardLive::shared(), *liveHandle);

    if (n <= 0 || channels <= 0)
        return;
    for (int c = channels; c < buffer.getNumChannels(); ++c)
        buffer.clear (c, 0, n);
    if (channels == 2 && getTotalNumInputChannels() == 1)
        buffer.copyFrom (1, 0, buffer, 0, 0, n);   // a mono guitar plays through both sides

    const auto in = juce::Decibels::decibelsToGain (inGain->get());
    buffer.applyGainRamp (0, n, lastIn, in);
    lastIn = in;
    core.process (buffer.getArrayOfWritePointers(), channels, n);
    const auto out = juce::Decibels::decibelsToGain (outGain->get());
    buffer.applyGainRamp (0, n, lastOut, out);
    lastOut = out;
}

//==============================================================================
PedalboardState PedalboardProcessor::snapshot() const
{
    auto result = state;
    result.chain = core.currentChain();
    result.table = core.assignments();
    result.midiMapping = state.midiMapping;
    result.inputGainDb = inGain->get();
    result.outputGainDb = outGain->get();
    return result;
}

void PedalboardProcessor::applyState (const PedalboardState& next)
{
    state = next;
    auto& names = NamLibrary::instance();
    if (const juce::File file (state.namFile); state.namFile.isNotEmpty() && file.existsAsFile())
        names.setFolder (file.getParentDirectory());
    names.scan();
    core.setAssignments (state.table);
    core.setMapping (state.midiMapping);
    core.install (state.chain);
    inGain->setValueNotifyingHost (inGain->convertTo0to1 (state.inputGainDb));
    outGain->setValueNotifyingHost (outGain->convertTo0to1 (state.outputGainDb));
    PedalboardFbvPort::shared().listen (liveHandle->id, state.listenDirect);
    updateLatency();
    rev.fetch_add (1);
}

void PedalboardProcessor::updateLatency()
{
    if (const auto latency = core.latencySamples(); latency != reportedLatency)
    {
        reportedLatency = latency;
        setLatencySamples (latency);
    }
}

void PedalboardProcessor::assign (BoardSlot slot, int stompCode)
{
    if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots)
        return;
    auto table = core.assignments();
    table[(size_t) BoardMode::Pedalboard][(size_t) slot] = stompCode;
    state.table = table;
    core.setAssignments (table);
    rev.fetch_add (1);
}

void PedalboardProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    const auto text = snapshot().toStateText();
    dest.replaceAll (text.toRawUTF8(), text.getNumBytesAsUTF8());
}

void PedalboardProcessor::setStateInformation (const void* data, int size)
{
    PedalboardState next;
    if (size > 0 && next.fromStateText (juce::String::fromUTF8 (static_cast<const char*> (data), size)))
    {
        currentPreset = -1;
        applyState (next);
    }
}

//==============================================================================
void PedalboardProcessor::reloadPresets()
{
    presetList = FxPresets::all (userFolder);
}

void PedalboardProcessor::setPresetFolder (const juce::File& folder)
{
    userFolder = folder;
    reloadPresets();
    rev.fetch_add (1);
}

void PedalboardProcessor::recallPreset (int index)
{
    recallAt (index);
}

void PedalboardProcessor::recallAt (int index)
{
    if (index < 0 || index >= (int) presetList.size())
        return;
    auto next = snapshot();
    next.applyPreset (presetList[(size_t) index]);
    currentPreset = index;
    applyState (next);
}

bool PedalboardProcessor::importPreset (const juce::File& file, juce::String& error)
{
    const auto preset = FxPresets::fromJson (juce::JSON::parse (file));
    if (! preset)
    {
        error = file.getFileName() + " is not a LoopMind preset.";
        return false;
    }
    auto next = snapshot();
    next.fromVar (juce::JSON::parse (file));   // a preset of the app, or one this plugin wrote
    currentPreset = -1;
    applyState (next);
    return true;
}

bool PedalboardProcessor::exportPreset (const juce::String& name, juce::String& error, juce::File* written)
{
    const auto now = snapshot();
    const auto ok = FxPresets::saveUser (userFolder, name, now.chain.stack, error, written, now.plugins,
                                         BoardStomps::toVar (now.table));
    if (ok)
    {
        reloadPresets();
        state.name = name.trim();
        rev.fetch_add (1);
    }
    return ok;
}

void PedalboardProcessor::useNamFile (const juce::File& file)
{
    auto next = snapshot();
    if (file.existsAsFile())
    {
        next.namFile = file.getFullPathName();
        const auto id = NamLibrary::idForName (file.getFileName());
        for (auto& slot : next.chain.stack)
            if (slot.type == FxType::Amp)
            {
                slot.values[AmpParam::Voicing] = (float) kNamVoicing;
                slot.values[AmpParam::Model] = (float) id;
                slot.bypassed = false;
            }
    }
    else
    {
        next.namFile = {};
    }
    applyState (next);
}

bool PedalboardProcessor::setListenDirect (bool on)
{
    state.listenDirect = on;
    PedalboardFbvPort::shared().listen (liveHandle->id, on);
    rev.fetch_add (1);
    return on;
}

bool PedalboardProcessor::importAppMapping (juce::String& error, const juce::File& settings)
{
    const auto file = settings != juce::File() ? settings : [&]
    {
        auto folder = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
       #if JUCE_MAC
        folder = folder.getChildFile ("Application Support");
       #endif
        return folder.getChildFile ("LoopMind").getChildFile ("settings.json");
    }();
    if (! file.existsAsFile())
    {
        error = "LoopMind's settings were not found (" + file.getFullPathName() + ").";
        return false;
    }
    const auto mapping = juce::JSON::parse (file).getProperty ("midiMappings", {});
    if (mapping.isVoid() || mapping.isUndefined())
    {
        error = "LoopMind has no learned FBV mapping: its built-in LoopMind profile is already in use.";
        return false;
    }
    state.midiMapping = mapping;
    core.setMapping (mapping);
    rev.fetch_add (1);
    return true;
}

void PedalboardProcessor::resetMapping()
{
    state.midiMapping = juce::var();
    core.setMapping ({});
    rev.fetch_add (1);
}

void PedalboardProcessor::idleTick()
{
    // Without blocks nothing would answer the FBV's direct port or the editor's clicks until playback:
    // while the host has sent none for a while, run the control step here instead.
    constexpr double kIdleAfterMs = 150.0;
    const auto now = juce::Time::getMillisecondCounterHiRes();
    if (now - lastBlockMs.load (std::memory_order_relaxed) < kIdleAfterMs)
    {
        lastIdleMs = 0.0;
        return;
    }
    int expected = kCoreFree;
    if (! coreOwner.compare_exchange_strong (expected, kCoreIdle, std::memory_order_acquire))
        return;
    const auto elapsedMs = lastIdleMs > 0.0 ? now - lastIdleMs : 0.0;
    core.idle (*liveHandle, (int64_t) std::llround (elapsedMs * sampleRate / 1000.0));
    coreOwner.store (kCoreFree, std::memory_order_release);
    lastIdleMs = now;
}

void PedalboardProcessor::timerCallback()
{
    idleTick();
    core.collectGarbage();
    updateLatency();
    const auto request = core.takePresetRequest();
    if (request.slot >= 0)
    {
        // a preset switch: preset N of the page (four a page) the current preset is on
        const auto page = std::max (0, currentPreset) / BoardStomps::kNumPresetSwitches;
        const auto index = page * BoardStomps::kNumPresetSwitches + request.slot;
        if (index < (int) presetList.size())
            recallAt (index);
    }
    if (request.step != 0 && ! presetList.empty())
    {
        const auto count = (int) presetList.size();
        recallAt (((std::max (0, currentPreset) + request.step) % count + count) % count);
    }
}

juce::AudioProcessorEditor* PedalboardProcessor::createEditor()
{
    return new PedalboardEditor (*this);
}
} // namespace lm

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new lm::PedalboardProcessor();
}
