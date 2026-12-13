#include "PedalboardState.h"

#include "model/FxStackJson.h"

#include <algorithm>

namespace lm
{
juce::String& PedalboardState::hostName() noexcept
{
    static juce::String name;
    return name;
}

bool PedalboardState::defaultListenDirect() noexcept
{
   #if JUCE_MAC
    constexpr bool mac = true;
   #else
    constexpr bool mac = false;
   #endif
    return defaultListenDirectFor (hostName(), mac);
}

juce::var PedalboardState::toPresetVar() const
{
    return FxPresets::toJson (name, chain.stack, plugins, boardVar());
}

juce::var PedalboardState::toStateVar() const
{
    auto json = toPresetVar();
    auto* mine = new juce::DynamicObject();
    mine->setProperty ("version", 1);
    if (namFile.isNotEmpty())
        mine->setProperty ("namFile", namFile);
    mine->setProperty ("listenFbv", listenDirect);
    mine->setProperty ("inputGainDb", inputGainDb);
    mine->setProperty ("outputGainDb", outputGainDb);
    if (! chain.isStandard())
    {
        juce::Array<juce::var> ids;
        for (const auto code : chain.codes)
            ids.add (BoardStomps::id (code));
        mine->setProperty ("effectIds", ids);   // the order of the stack's effects, by id
    }
    if (! midiMapping.isVoid())
        mine->setProperty ("midiMapping", midiMapping);
    json.getDynamicObject()->setProperty (kPedalboardStateKey, juce::var (mine));
    return json;
}

juce::String PedalboardState::toStateText() const
{
    return juce::JSON::toString (toStateVar(), false);
}

void PedalboardState::applyPreset (const FxPreset& preset)
{
    name = preset.name;
    chain = PedalboardChain::fromStack (preset.stack);
    if (preset.board.isObject())
    {
        table = BoardStomps::fromVar (preset.board);
        board = preset.board.clone();
    }
    plugins = preset.plugins;
}

bool PedalboardState::fromVar (const juce::var& json)
{
    const auto preset = FxPresets::fromJson (json);
    if (! preset)
        return false;
    PedalboardState next = *this;
    next.applyPreset (*preset);

    if (const auto mine = json.getProperty (kPedalboardStateKey, {}); mine.isObject())
    {
        next.namFile = mine.getProperty ("namFile", "").toString();
        next.listenDirect = (bool) mine.getProperty ("listenFbv", defaultListenDirect());
        next.inputGainDb = FxJson::clampedNumber (mine.getProperty ("inputGainDb", {}), 0.0f, -24.0f, 24.0f);
        next.outputGainDb = FxJson::clampedNumber (mine.getProperty ("outputGainDb", {}), 0.0f, -24.0f, 12.0f);
        next.midiMapping = mine.getProperty ("midiMapping", {});
        if (const auto* ids = mine.getProperty ("effectIds", {}).getArray(); ids != nullptr)
        {
            // saved in another order than the track chain's: the stack as written (the preset
            // reader would map it back onto the track chain) with the ids where they say
            auto raw = FxJson::stackFromVar (json.getProperty ("fx", {}));
            std::vector<int> codes;
            for (const auto& id : *ids)
                codes.push_back (BoardStomps::fromId (id.toString()));
            auto sorted = codes;
            std::sort (sorted.begin(), sorted.end());
            bool valid = codes.size() == raw.size() && ! codes.empty() && sorted.front() >= 0
                         && std::adjacent_find (sorted.begin(), sorted.end()) == sorted.end();
            for (size_t i = 0; valid && i < codes.size(); ++i)
                valid = BoardStomps::isChain (codes[i]) && BoardStomps::chainType (codes[i]) == raw[i].type;
            if (valid)
            {
                next.chain.stack = std::move (raw);
                next.chain.codes = std::move (codes);
            }
        }
    }
    *this = std::move (next);
    return true;
}

bool PedalboardState::fromStateText (const juce::String& text)
{
    return fromVar (juce::JSON::parse (text));
}

int resolveAssignment (const PedalboardChain& chain, const BoardStomps::Table& table, BoardSlot slot)
{
    if (slot == BoardSlot::None || (int) slot >= kNumBoardSlots)
        return -1;
    const auto code = effectCodeOf (table[(size_t) BoardMode::Pedalboard][(size_t) slot]);
    return code == BoardStomps::kNone ? -1 : chain.indexOf (code);
}
} // namespace lm
