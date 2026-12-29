#include "PluginInstrument.h"

namespace lm
{
PluginIdentity PluginIdentity::from (const juce::PluginDescription& d)
{
    PluginIdentity id;
    id.format = d.pluginFormatName;
    id.uid = d.createIdentifierString();
    id.file = d.fileOrIdentifier;
    id.name = d.name;
    id.version = d.version;
    id.instrument = d.isInstrument;
    id.description = d;
    return id;
}

juce::var PluginIdentity::toVar() const
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("format", format);
    o->setProperty ("uid", uid);
    o->setProperty ("file", file);
    o->setProperty ("name", name);
    o->setProperty ("version", version);
    if (instrument)
        o->setProperty ("instrument", true);
    if (auto xml = description.createXml())
        o->setProperty ("description", xml->toString (juce::XmlElement::TextFormat().singleLine().withoutHeader()));
    return juce::var (o);
}

PluginIdentity PluginIdentity::fromVar (const juce::var& v)
{
    PluginIdentity id;
    id.format = v.getProperty ("format", "").toString();
    id.uid = v.getProperty ("uid", "").toString();
    id.file = v.getProperty ("file", "").toString();
    id.name = v.getProperty ("name", "").toString();
    id.version = v.getProperty ("version", "").toString();
    id.instrument = (bool) v.getProperty ("instrument", false);
    if (auto xml = juce::parseXML (v.getProperty ("description", "").toString()))
        id.description.loadFromXml (*xml);
    if (id.description.name.isEmpty())
    {
        id.description.name = id.name;
        id.description.pluginFormatName = id.format;
        id.description.fileOrIdentifier = id.file;
        id.description.version = id.version;
        id.description.isInstrument = id.instrument;
    }
    if (id.name.isEmpty())
        id.name = id.description.name;
    return id;
}

PluginInstrument::PluginInstrument (std::shared_ptr<HostedPlugin> hosted, PluginIdentity identity, juce::MemoryBlock state)
    : Instrument (InstrumentPresets::defaultIndex()),
      plugin (std::move (hosted)),
      id (std::move (identity)),
      missingState (std::move (state))
{
    label = (isMissing() ? "Missing: " + id.name : id.name).toStdString();
    if (auto* instance = plugin != nullptr ? plugin->instance() : nullptr)
    {
        const auto& params = instance->getParameters();
        for (int i = 0; i < kInstrumentMacros; ++i)
            if (i < params.size())
            {
                macroLabels[(size_t) i] = params[i]->getName (24).toStdString();
                sentMacros[(size_t) i] = params[i]->getValue();
                setMacro (i, sentMacros[(size_t) i]);
            }
    }
    pending.ensureSize (4096);
}

void PluginInstrument::prepare (double sampleRate, int maxBlock)
{
    if (plugin != nullptr)
        plugin->prepare (sampleRate, maxBlock);
}

void PluginInstrument::restart (double sampleRate, int maxBlock, bool offline)
{
    pending.clear();
    held.reset();
    heldCount.store (0, std::memory_order_relaxed);
    if (plugin == nullptr)
        return;
    plugin->restart (sampleRate, maxBlock, offline);
    if (auto* instance = plugin->instance())
    {
        const auto& params = instance->getParameters();
        for (int i = 0; i < kInstrumentMacros && i < params.size(); ++i)
        {
            if (std::abs (params[i]->getValue() - getMacro (i)) > 1.0e-6f)
                params[i]->setValueNotifyingHost (getMacro (i));
            sentMacros[(size_t) i] = getMacro (i);
        }
    }
}

int PluginInstrument::latencySamples() const noexcept
{
    return plugin != nullptr ? plugin->latencySamples() : 0;
}

void PluginInstrument::setHostTempo (double bpm) noexcept
{
    if (plugin != nullptr)
        plugin->setHostTempo (bpm);
}

const char* PluginInstrument::macroName (int index) const noexcept
{
    return index >= 0 && index < kInstrumentMacros ? macroLabels[(size_t) index].c_str() : "";
}

void PluginInstrument::handleMidi (const uint8_t* data, int size) noexcept
{
    if (data == nullptr || size < 1 || size > 3)
        return;
    const auto status = data[0] & 0xf0;
    if (size == 3 && (status == 0x90 || status == 0x80))
    {
        const auto note = (size_t) (data[1] & 0x7f);
        held.set (note, status == 0x90 && data[2] > 0);
        heldCount.store ((int) held.count(), std::memory_order_relaxed);
    }
    pending.addEvent (data, size, 0);   // within the preallocated size: no allocation
}

void PluginInstrument::panic() noexcept
{
    for (uint8_t channel = 0; channel < 16; ++channel)
    {
        const uint8_t allNotesOff[] { (uint8_t) (0xb0 | channel), 123, 0 };
        const uint8_t allSoundOff[] { (uint8_t) (0xb0 | channel), 120, 0 };
        pending.addEvent (allNotesOff, 3, 0);
        pending.addEvent (allSoundOff, 3, 0);
    }
    held.reset();
    heldCount.store (0, std::memory_order_relaxed);
}

void PluginInstrument::process (float* const* channels, int numChannels, int numSamples) noexcept
{
    for (int c = 0; c < numChannels; ++c)
        std::fill_n (channels[c], numSamples, 0.0f);
    if (! isMissing())
        plugin->process (channels, numChannels, numSamples, &pending);
    pending.clear();
}
} // namespace lm
