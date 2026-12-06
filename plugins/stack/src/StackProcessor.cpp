#include "StackProcessor.h"
#include "StackEditor.h"

namespace lm
{
namespace
{
constexpr auto kGroupId = "group";
constexpr auto kRoleId = "role";

uint32_t pack (int group, StackRole role, int slot) noexcept
{
    return 0x80000000u | (uint32_t) group | ((uint32_t) role << 8) | ((uint32_t) (slot + 1) << 16);
}

int slotOf (uint32_t b) noexcept { return (int) ((b >> 16) & 0x7fffu) - 1; }
} // namespace

juce::AudioProcessorValueTreeState::ParameterLayout StackProcessor::makeLayout()
{
    juce::StringArray groups, roles { "Loop", "Live", "Bus" };
    for (int i = 1; i <= kStackGroups; ++i)
        groups.add (juce::String (i));
    const auto fixed = juce::AudioParameterChoiceAttributes().withAutomatable (false);
    juce::AudioProcessorValueTreeState::ParameterLayout layout;
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { kGroupId, 1 }, "Group",
                                                              groups, 0, fixed));
    layout.add (std::make_unique<juce::AudioParameterChoice> (juce::ParameterID { kRoleId, 1 }, "Role",
                                                              roles, 0, fixed));
    return layout;
}

StackProcessor::StackProcessor()
    : AudioProcessor (BusesProperties()
                          .withInput ("Input", juce::AudioChannelSet::stereo(), true)
                          .withOutput ("Output", juce::AudioChannelSet::stereo(), true)),
      apvts (*this, nullptr, "STACK", makeLayout())
{
    rebind (0, StackRole::Loop);
    apvts.addParameterListener (kGroupId, this);
    apvts.addParameterListener (kRoleId, this);
}

StackProcessor::~StackProcessor()
{
    apvts.removeParameterListener (kGroupId, this);
    apvts.removeParameterListener (kRoleId, this);
    const auto b = binding.exchange (0);
    if (b != 0)
        StackGroups::get ((int) (b & 0xffu)).removeInstance (slotOf (b));
}

void StackProcessor::rebind (int newGroup, StackRole newRole)
{
    const juce::SpinLock::ScopedLockType lock (bindLock);
    const auto old = binding.load();
    const auto oldGroup = (int) (old & 0xffu);
    const auto oldSlot = slotOf (old);
    newGroup = juce::jlimit (0, kStackGroups - 1, newGroup);

    if (old != 0 && oldGroup == newGroup && oldSlot >= 0)
    {
        StackGroups::get (newGroup).setInstanceRole (oldSlot, newRole);
        binding.store (pack (newGroup, newRole, oldSlot));
        return;
    }
    if (old != 0)
        StackGroups::get (oldGroup).removeInstance (oldSlot);
    const auto slot = StackGroups::get (newGroup).addInstance (newRole);
    binding.store (pack (newGroup, newRole, slot));
}

void StackProcessor::setGroupAndRole (int newGroup, StackRole newRole)
{
    // Moving the host parameters calls parameterChanged, which rebinds.
    if (auto* g = apvts.getParameter (kGroupId))
        g->setValueNotifyingHost (g->convertTo0to1 ((float) juce::jlimit (0, kStackGroups - 1, newGroup)));
    if (auto* r = apvts.getParameter (kRoleId))
        r->setValueNotifyingHost (r->convertTo0to1 ((float) (int) newRole));
    rebind (newGroup, newRole);
}

void StackProcessor::parameterChanged (const juce::String&, float)
{
    const auto g = (int) std::lround (apvts.getRawParameterValue (kGroupId)->load());
    const auto r = (int) std::lround (apvts.getRawParameterValue (kRoleId)->load());
    rebind (g, (StackRole) juce::jlimit (0, kStackRoles - 1, r));
}

void StackProcessor::prepareToPlay (double rate, int)
{
    sampleRate = rate > 0.0 ? rate : 48000.0;
    dsp = {};
    heldPeak = heldReduction = 0.0f;
}

bool StackProcessor::isBusesLayoutSupported (const BusesLayout& layouts) const
{
    const auto out = layouts.getMainOutputChannelSet();
    return (out == juce::AudioChannelSet::mono() || out == juce::AudioChannelSet::stereo())
           && layouts.getMainInputChannelSet() == out;
}

void StackProcessor::processBlock (juce::AudioBuffer<float>& buffer, juce::MidiBuffer&)
{
    juce::ScopedNoDenormals noDenormals;
    const auto n = buffer.getNumSamples();
    const auto channels = juce::jmin (getTotalNumInputChannels(), getTotalNumOutputChannels(),
                                      buffer.getNumChannels());
    for (int c = channels; c < buffer.getNumChannels(); ++c)
        buffer.clear (c, 0, n);
    if (n <= 0 || channels <= 0)
        return;

    const auto b = binding.load();
    auto& g = StackGroups::get ((int) (b & 0xffu));
    const auto role = (StackRole) ((b >> 8) & 0xffu);
    const auto slot = slotOf (b);

    const auto result = stackProcess (buffer.getArrayOfWritePointers(), channels, n,
                                      stackDbToGain (g.trimDbFor (role)),
                                      role == StackRole::Bus && g.limiterOn(), g.ceilingDb(), dsp);

    // Meters hold for a moment and fall (about 0.3 s per halving).
    const auto fall = std::exp (-(float) n / (float) (sampleRate * 0.3));
    heldPeak = std::max (result.peak, heldPeak * fall);
    heldReduction = std::max (result.reductionDb, heldReduction * fall);
    g.publishPeak (slot, heldPeak);
    if (role == StackRole::Bus)
        g.publishReduction (slot, heldReduction);
}

juce::AudioProcessorEditor* StackProcessor::createEditor()
{
    return new StackEditor (*this);
}

void StackProcessor::getStateInformation (juce::MemoryBlock& dest)
{
    copyXmlToBinary (*stackSettingsToXml ({ groupIndex(), role(), group().values() }), dest);
}

void StackProcessor::setStateInformation (const void* data, int size)
{
    const auto xml = getXmlFromBinary (data, size);
    StackSettings settings;
    if (xml == nullptr || ! stackSettingsFromXml (*xml, settings))
        return;
    setGroupAndRole (settings.group, settings.role);
    StackGroups::get (settings.group).seed (settings.values);
}
} // namespace lm

juce::AudioProcessor* JUCE_CALLTYPE createPluginFilter()
{
    return new lm::StackProcessor();
}
