#include "PedalboardChain.h"

#include <algorithm>

namespace lm
{
PedalboardChain PedalboardChain::standard()
{
    PedalboardChain chain;
    chain.stack = trackChain();
    for (int i = 0; i < (int) chain.stack.size(); ++i)
        chain.codes.push_back (i);
    return chain;
}

PedalboardChain PedalboardChain::fromStack (const FxStackConfig& stack)
{
    PedalboardChain chain = standard();
    chain.stack = toTrackChain (stack).chain;
    return chain;
}

int PedalboardChain::indexOf (int code) const noexcept
{
    const auto it = std::find (codes.begin(), codes.end(), code);
    return it == codes.end() ? -1 : (int) (it - codes.begin());
}

bool PedalboardChain::move (int from, int to)
{
    if (from < 0 || to < 0 || from >= size() || to >= size())
        return false;
    if (from == to)
        return true;
    const auto slot = stack[(size_t) from];
    const auto code = codes[(size_t) from];
    stack.erase (stack.begin() + from);
    codes.erase (codes.begin() + from);
    stack.insert (stack.begin() + to, slot);
    codes.insert (codes.begin() + to, code);
    return true;
}

bool PedalboardChain::remove (int index)
{
    if (index < 0 || index >= size())
        return false;
    stack.erase (stack.begin() + index);
    codes.erase (codes.begin() + index);
    return true;
}

int PedalboardChain::insert (int index, const FxSlotConfig& slot)
{
    if (size() >= kMaxFxSlots)
        return -1;
    int code = BoardStomps::kNone;
    for (int candidate = 0; candidate < kTrackChainSize; ++candidate)
        if (BoardStomps::chainType (candidate) == slot.type && ! hasCode (candidate))
        {
            code = candidate;
            break;
        }
    if (code == BoardStomps::kNone)
        return -1;
    index = std::clamp (index, 0, size());
    stack.insert (stack.begin() + index, slot);
    codes.insert (codes.begin() + index, code);
    return code;
}

bool PedalboardChain::isStandard() const
{
    if (size() != kTrackChainSize)
        return false;
    for (int i = 0; i < size(); ++i)
        if (codes[(size_t) i] != i || stack[(size_t) i].type != BoardStomps::chainType (i))
            return false;
    return true;
}

int effectCodeOf (int stompCode) noexcept
{
    if (BoardStomps::isChain (stompCode))
        return stompCode;
    if (BoardStomps::isPedal (stompCode))
        return BoardStomps::pedalEffect (BoardStomps::pedalAim (stompCode));
    return BoardStomps::kNone;
}
} // namespace lm
