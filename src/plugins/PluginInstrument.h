#pragma once

#include "HostedPlugin.h"
#include "../instruments/Instrument.h"

#include <bitset>
#include <memory>
#include <string>

namespace lm
{
/** Who a plugin is, as projects and presets store it. `description` is the full JUCE
    description (enough to load the plugin again even when it is not in the scanned list). */
struct PluginIdentity
{
    juce::String format, uid, file, name, version;
    bool instrument = false;
    juce::PluginDescription description;

    static PluginIdentity from (const juce::PluginDescription&);
    juce::var toVar() const;
    static PluginIdentity fromVar (const juce::var&);
};

/** A hosted plugin instrument in a track's instrument slot: the same slot, keyboard
    routing (KeyboardHub: the track's MIDI device or all keyboards, never the FBV) and
    record path as the built-in instruments. MIDI from handleMidi() is queued (preallocated)
    and handed to the plugin with the next process(). The five instrument macros drive the
    plugin's first five parameters (PluginRack applies them on the message thread). A
    missing plugin is a silent placeholder that keeps the saved state. */
class PluginInstrument final : public Instrument
{
public:
    PluginInstrument (std::shared_ptr<HostedPlugin> plugin, PluginIdentity identity, juce::MemoryBlock missingState = {});

    void prepare (double sampleRate, int maxBlock) override;
    /** The plugin's restart; nothing is held or waiting, and its first parameters are at the macros. */
    void restart (double sampleRate, int maxBlock, bool offline) override;
    bool failed() const noexcept override { return plugin != nullptr && plugin->control().faulted.load (std::memory_order_relaxed); }
    void process (float* const* channels, int numChannels, int numSamples) noexcept override;
    int latencySamples() const noexcept override;
    void setHostTempo (double bpm) noexcept override;
    void handleMidi (const uint8_t* data, int size) noexcept override;

    bool isPlugin() const noexcept override { return true; }
    const char* displayName() const noexcept override { return label.c_str(); }
    const char* macroName (int index) const noexcept override;

    int activeVoices() const noexcept override { return heldCount.load (std::memory_order_relaxed); }
    void panic() noexcept override;

    bool isMissing() const noexcept override { return plugin == nullptr || plugin->instance() == nullptr; }
    const PluginIdentity& identity() const noexcept { return id; }
    const std::shared_ptr<HostedPlugin>& hosted() const noexcept { return plugin; }
    /** The state saved for a missing plugin (kept so saving the project does not lose it). */
    const juce::MemoryBlock& keptState() const noexcept { return missingState; }

    /** Message thread: the macro values last sent to the plugin's parameters. */
    std::array<float, kInstrumentMacros> sentMacros {};
    bool faultReported = false;

protected:
    void noteOn (int, float) noexcept override {}
    void noteOff (int) noexcept override {}
    void sustainChanged (bool) noexcept override {}
    void renderBlock (float*, float*, int) noexcept override {}

private:
    std::shared_ptr<HostedPlugin> plugin;
    PluginIdentity id;
    juce::MemoryBlock missingState;
    std::string label;
    std::array<std::string, kInstrumentMacros> macroLabels;

    juce::MidiBuffer pending;     // audio thread only
    std::bitset<128> held;
    std::atomic<int> heldCount { 0 };
};
} // namespace lm
