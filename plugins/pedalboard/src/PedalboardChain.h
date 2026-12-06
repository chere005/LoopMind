#pragma once

#include "midi/BoardStomps.h"

#include <vector>

namespace lm
{
/** The effects the plugin runs, in order, each with its stable effect id: the BoardStomps chain
    code of the effect it was made as (Drive 2 stays Drive 2 wherever it sits). A footswitch
    assignment names that code, never a position, so moving, inserting or removing effects keeps
    every switch on the same effect. `standard()` is the app's track chain (fixed order, ids
    0..15); that is what presets carry and what the editor shows. */
struct PedalboardChain
{
    FxStackConfig stack;
    std::vector<int> codes;   // effect id of stack[i]; same size as stack

    static PedalboardChain standard();
    /** Any stack (a preset of an older layout included) mapped onto the track chain. */
    static PedalboardChain fromStack (const FxStackConfig&);

    int size() const noexcept { return (int) stack.size(); }
    /** The position of the effect with id `code` now, or -1 when it is not in the chain. */
    int indexOf (int code) const noexcept;
    bool hasCode (int code) const noexcept { return indexOf (code) >= 0; }

    /** Moves the effect at `from` to position `to`; its id goes with it. */
    bool move (int from, int to);
    bool remove (int index);
    /** Inserts `slot` at `index` with the first free id of its type (Drive: 1 then 2, EQ the same;
        any other type its one id). Returns the id, or -1 when the chain is full or the type has no free id. */
    int insert (int index, const FxSlotConfig& slot);
    bool isStandard() const;
};

/** Which chain code (BoardStomps::kNone for none) a stomp code means when it is an effect:
    a chain code is itself, a pedal target the effect it plays, anything else none. */
int effectCodeOf (int stompCode) noexcept;
} // namespace lm
