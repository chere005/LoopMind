#include "HostedPlugin.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
/** +60 dBFS: nothing a working plugin produces, everything a blown-up filter does. */
constexpr float kInsaneLevel = 1000.0f;
constexpr double kFadeSeconds = 0.010;
constexpr int kLoadWindow = 256;          // samples per load measurement
constexpr double kOverloadRatio = 0.8;    // of the block's real-time length
} // namespace

juce::Optional<juce::AudioPlayHead::PositionInfo> HostedPlugin::PlayHead::getPosition() const
{
    PositionInfo info;
    info.setBpm (bpm.load (std::memory_order_relaxed));
    info.setTimeSignature (TimeSignature { 4, 4 });
    info.setIsPlaying (false);
    return info;
}

HostedPlugin::HostedPlugin (std::unique_ptr<juce::AudioPluginInstance> instance,
                            std::shared_ptr<PluginSlotControl> control, bool instrument)
    : plugin (std::move (instance)),
      shared (control != nullptr ? std::move (control) : std::make_shared<PluginSlotControl>()),
      isInstrument (instrument)
{
}

HostedPlugin::~HostedPlugin()
{
    if (plugin != nullptr && isPrepared())
        plugin->releaseResources();
}

void HostedPlugin::prepare (double sampleRate, int maxBlock)
{
    if (sampleRate <= 0.0 || maxBlock <= 0)
        return;
    if (isPrepared() && sampleRate == preparedRate && maxBlock == preparedBlock)
        return;   // the same instance in the next insert set: already running at this rate
    start (sampleRate, maxBlock);
}

void HostedPlugin::restart (double sampleRate, int maxBlock, bool offline)
{
    if (sampleRate <= 0.0 || maxBlock <= 0)
        return;
    nonRealtime = offline;
    if (plugin != nullptr)
    {
        if (isPrepared())
            plugin->releaseResources();
        preparedRate = 0.0;
        // What it played may have moved its own settings (a mod wheel on a knob, a program change).
        juce::MemoryBlock state;
        plugin->getStateInformation (state);
        if (! hasFirstState)
        {
            firstState = std::move (state);
            hasFirstState = true;
        }
        else if (state != firstState)
            plugin->setStateInformation (firstState.getData(), (int) firstState.getSize());
    }
    shared->faulted.store (false, std::memory_order_relaxed);
    start (sampleRate, maxBlock);
    if (plugin != nullptr)
        plugin->reset();
    emptyMidi.clear();
    lastPlace = -1;
}

void HostedPlugin::start (double sampleRate, int maxBlock)
{
    latency = 0;
    pluginChannels = pluginIns = pluginOuts = 0;
    error.clear();
    if (plugin != nullptr)
    {
        if (isPrepared())
            plugin->releaseResources();

        // stereo main buses where the plugin supports them; otherwise its own layout
        auto layout = plugin->getBusesLayout();
        if (layout.inputBuses.size() > 0)
            layout.inputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        if (layout.outputBuses.size() > 0)
            layout.outputBuses.getReference (0) = juce::AudioChannelSet::stereo();
        if (! plugin->setBusesLayout (layout))
            plugin->enableAllBuses();

        plugin->setPlayHead (&playHead);
        plugin->setNonRealtime (nonRealtime);
        plugin->setRateAndBufferSizeDetails (sampleRate, maxBlock);
        plugin->prepareToPlay (sampleRate, maxBlock);

        pluginIns = plugin->getTotalNumInputChannels();
        pluginOuts = plugin->getTotalNumOutputChannels();
        pluginChannels = std::max (pluginIns, pluginOuts);
        latency = std::max (0, plugin->getLatencySamples());
        if (pluginOuts <= 0)
            error = "has no audio output";
        else if (pluginChannels > kMaxChannels)
            error = "needs more than " + juce::String (kMaxChannels) + " channels";
        if (error.isNotEmpty())
            pluginChannels = 0;   // passes audio through
    }

    work.setSize (std::max (1, pluginChannels), maxBlock);
    work.clear();
    workPtrs.fill (nullptr);
    for (int c = 0; c < pluginChannels; ++c)
        workPtrs[(size_t) c] = work.getWritePointer (c);
    emptyMidi.ensureSize (4096);

    const auto lineSize = (size_t) (latency + maxBlock);
    dryLine.assign (2, std::vector<float> (lineSize, 0.0f));
    dryBlock.assign (2, std::vector<float> ((size_t) maxBlock, 0.0f));
    dryWrite = 0;

    mixStep = (float) (1.0 / std::max (1.0, kFadeSeconds * sampleRate));
    mix = shared->isOn() && pluginChannels > 0 ? 1.0f : 0.0f;
    send = mix;
    running = false;
    preroll = 0;
    ticksToSeconds = 1.0 / (double) juce::Time::getHighResolutionTicksPerSecond();
    pendingSeconds = 0.0;
    pendingSamples = 0;

    preparedRate = sampleRate;
    preparedBlock = maxBlock;
}

bool HostedPlugin::outputIsSane (int numChannels, int n) const noexcept
{
    for (int c = 0; c < numChannels; ++c)
    {
        const auto* data = workPtrs[(size_t) c];
        for (int i = 0; i < n; ++i)
            if (! std::isfinite (data[i]) || std::abs (data[i]) > kInsaneLevel)
                return false;
    }
    return true;
}

void HostedPlugin::processPlugin (float* const* channels, int numChannels, int n, juce::MidiBuffer* midi) noexcept
{
    // channels 0 / 1 into the plugin's main input; everything else (sidechains...) silent
    for (int c = 0; c < pluginChannels; ++c)
        std::fill_n (workPtrs[(size_t) c], n, 0.0f);
    if (! isInstrument && pluginIns > 0)
    {
        const float* left = channels[0];
        const float* right = numChannels > 1 ? channels[1] : channels[0];
        if (pluginIns == 1)
        {
            auto* in = workPtrs[0];
            for (int i = 0; i < n; ++i)
                in[i] = 0.5f * (left[i] + right[i]);
        }
        else
        {
            std::copy_n (left, n, workPtrs[0]);
            std::copy_n (right, n, workPtrs[1]);
        }
    }

    // refers to the preallocated channels (<= 32: AudioBuffer's own table, no allocation)
    juce::AudioBuffer<float> view (workPtrs.data(), pluginChannels, n);
    auto& events = midi != nullptr ? *midi : emptyMidi;
    const auto start = juce::Time::getHighResolutionTicks();
    plugin->processBlock (view, events);
    const auto elapsed = (double) (juce::Time::getHighResolutionTicks() - start) * ticksToSeconds;
    emptyMidi.clear();

    pendingSeconds += elapsed;
    pendingSamples += n;
    if (pendingSamples >= kLoadWindow)
    {
        const auto ratio = (float) (pendingSeconds / ((double) pendingSamples / preparedRate));
        if (ratio > peakLoad.load (std::memory_order_relaxed))
            peakLoad.store (ratio, std::memory_order_relaxed);
        if (ratio > kOverloadRatio)
            overloads.fetch_add (1, std::memory_order_relaxed);
        pendingSeconds = 0.0;
        pendingSamples = 0;
    }
}

void HostedPlugin::process (float* const* channels, int numChannels, int numSamples, juce::MidiBuffer* midi, int place) noexcept
{
    if (numChannels <= 0 || numSamples <= 0 || ! isPrepared())
        return;
    if (place != lastPlace)
    {
        // Moved to another place in its chain: the audio it still holds (its latency long, and
        // the dry signal delayed beside it) belongs to the old place. It starts again as if
        // switched on: silent dry line, the plugin run unheard for its latency, then faded in.
        if (lastPlace >= 0)
        {
            for (auto& line : dryLine)
                std::fill (line.begin(), line.end(), 0.0f);
            mix = send = 0.0f;
            running = false;
        }
        lastPlace = place;
    }

    // an odd host block larger than prepared: in pieces (MIDI arrives at the block start)
    for (int done = 0; done < numSamples;)
    {
        const auto n = std::min (preparedBlock, numSamples - done);
        float* part[2] { channels[0] + done, (numChannels > 1 ? channels[1] : channels[0]) + done };
        const auto partChannels = std::min (numChannels, 2);
        auto* events = done == 0 ? midi : nullptr;

        // the dry signal, delayed by the plugin's latency (silence for an instrument)
        const auto lineSize = (int) dryLine[0].size();
        for (int c = 0; c < 2; ++c)
        {
            auto* line = dryLine[(size_t) c].data();
            auto* out = dryBlock[(size_t) c].data();
            const float* in = part[std::min (c, partChannels - 1)];
            auto w = dryWrite;
            for (int i = 0; i < n; ++i)
            {
                line[w] = isInstrument ? 0.0f : in[i];
                auto r = w - latency;
                if (r < 0) r += lineSize;
                out[i] = line[r];
                if (++w == lineSize) w = 0;
            }
        }
        dryWrite = (dryWrite + n) % lineSize;

        const bool usable = plugin != nullptr && pluginChannels > 0 && ! plugin->isSuspended();
        const float target = usable && shared->isOn() ? 1.0f : 0.0f;
        bool wet = usable && (mix > 0.0f || send > 0.0f || target > 0.0f);
        if (wet)
        {
            // Switched on: what it still holds from before it was switched off (the audio inside
            // its latency) plays out unheard before the crossfade starts.
            if (! running && mix == 0.0f)
                preroll = latency;
            // Its input fades with the switch (the dry signal above is already kept), so what it
            // holds never starts or ends on a jump that it would play back later.
            if (! isInstrument && send != target)
                for (int i = 0; i < n; ++i)
                {
                    send = target > send ? std::min (target, send + mixStep) : std::max (target, send - mixStep);
                    part[0][i] *= send;
                    if (partChannels > 1)
                        part[1][i] *= send;
                }
            processPlugin (part, partChannels, n, events);
            if (! outputIsSane (std::min (pluginOuts, pluginChannels), n))
            {
                // the guard: this block plays dry and the slot switches itself off
                shared->faulted.store (true, std::memory_order_relaxed);
                mix = 0.0f;
                send = 0.0f;
                wet = false;
            }
        }
        running = wet;
        if (events != nullptr && ! wet)
            events->clear();

        // Switched off again before the crossfade got under way (or after it ran back down) while
        // its input still fades out: it runs on unheard, the path carries the delayed dry signal.
        if (! wet || (mix == 0.0f && target == 0.0f))
        {
            for (int c = 0; c < partChannels; ++c)
                std::copy_n (dryBlock[(size_t) c].data(), n, part[c]);
        }
        else
        {
            const float* wetL = workPtrs[0];
            const float* wetR = pluginOuts > 1 ? workPtrs[1] : workPtrs[0];
            if (mix == target)
            {
                std::copy_n (wetL, n, part[0]);
                if (partChannels > 1)
                    std::copy_n (wetR, n, part[1]);
            }
            else
            {
                const auto* dryL = dryBlock[0].data();
                const auto* dryR = dryBlock[1].data();
                for (int i = 0; i < n; ++i)
                {
                    if (target > mix && preroll > 0)
                        --preroll;
                    else
                        mix = target > mix ? std::min (target, mix + mixStep) : std::max (target, mix - mixStep);
                    part[0][i] = dryL[i] + mix * (wetL[i] - dryL[i]);
                    if (partChannels > 1)
                        part[1][i] = dryR[i] + mix * (wetR[i] - dryR[i]);
                }
            }
        }
        done += n;
    }
}
} // namespace lm
