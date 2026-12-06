#pragma once

#include "PluginCatalog.h"
#include "PluginInsertSet.h"
#include "PluginInstrument.h"
#include "../model/Project.h"

#include <array>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** Message-thread owner of every user plugin: up to kMaxSlots effect plugins per track,
    bus and output pair, and the plugin instruments in tracks' instrument slots.

    A track slot has two instances of its plugin (the live monitor path and loop playback,
    which run separately in the engine; see Engine::setTrackInserts) sharing one
    PluginSlotControl. The editor edits the live instance; its parameters follow to the
    replay instance on poll() and its whole state when the editor closes. Every change
    builds new PluginInsertSets and swaps them into the engine (never touching the audio
    thread's sets). A plugin that is not installed becomes a "Missing: <name>" slot that
    passes audio through and keeps its saved state for the next save.

    JSON of a slot: { format, uid, file, name, version, description, state (base64),
    point ("preAmp" | "postCab" | "end"), bypassed, switch }. */
class PluginRack
{
public:
    static constexpr int kMaxSlots = 4;
    static constexpr int kBlockSize = 512;   // the engine's processing chunk

    PluginRack (Engine&, juce::AudioPluginFormatManager&, PluginCatalog&);
    ~PluginRack();

    /** Installs the project / preset / instrument-track hooks (ProjectIO::pluginHooks...). */
    void installHooks();

    struct SlotView
    {
        juce::String name, format, status;
        InsertPoint point = InsertPoint::End;
        bool bypassed = false, faulted = false, missing = false;
        int boardSwitch = -1;
        int latency = 0;
        float load = 0.0f;
    };

    int slotCount (MixerStripKind, int index) const;
    SlotView slot (MixerStripKind, int index, int slot) const;

    bool addPlugin (MixerStripKind, int index, const juce::PluginDescription&, InsertPoint, juce::String& error);
    void removePlugin (MixerStripKind, int index, int slot);
    void setBypassed (MixerStripKind, int index, int slot, bool bypassed);
    void setInsertPoint (MixerStripKind, int index, int slot, InsertPoint);
    /** Tracks: an FBV effects-bank switch (PluginInsertSet::switchCode) or -1. A switch
        belongs to one slot of the track at a time. */
    void setBoardSwitch (int track, int slot, int switchCode);

    /** The instance the editor shows (the live one), or null for a missing plugin. */
    std::shared_ptr<HostedPlugin> editorPlugin (MixerStripKind, int index, int slot) const;
    /** The editor closed: the replay instance takes the live instance's whole state. */
    void syncReplay (MixerStripKind, int index, int slot);

    juce::var toVar (MixerStripKind, int index) const;
    void fromVar (MixerStripKind, int index, const juce::var&);
    void copyTrack (int source, int target);

    std::unique_ptr<Instrument> createInstrument (const juce::PluginDescription&, juce::String& error);
    std::unique_ptr<Instrument> instrumentFromVar (const juce::var&);
    juce::var instrumentToVar (const Instrument&) const;
    /** Puts the plugin instrument `description` on `track` (InstrumentTracks hook target). */
    bool choosePluginInstrument (int track, const juce::PluginDescription&, juce::String& error);

    /** Message-thread housekeeping (a UI timer, ~10 Hz): replay parameter sync, instrument
        macros, and one notice per new fault / overload ("Foo on Track 2 ..."). */
    juce::StringArray poll();

    /** Something about the slots changed (the mixer refreshes, editors of removed slots close). */
    std::function<void()> onChanged;

    static const char* pointId (InsertPoint) noexcept;
    static InsertPoint pointFromId (const juce::String&) noexcept;
    static juce::String pointName (InsertPoint);

private:
    struct Slot
    {
        PluginIdentity id;
        std::shared_ptr<PluginSlotControl> control;
        std::shared_ptr<HostedPlugin> live, replay;   // replay: tracks only
        juce::MemoryBlock keptState;                   // a missing plugin's saved state
        InsertPoint point = InsertPoint::End;
        bool reportedFault = false;
        uint32_t reportedOverloads = 0;
        float load = 0.0f;
        std::vector<float> paramCache;
    };
    using Strip = std::vector<Slot>;

    Strip* strip (MixerStripKind, int index);
    const Strip* strip (MixerStripKind, int index) const;
    std::unique_ptr<juce::AudioPluginInstance> instantiate (const PluginIdentity&, juce::String& error);
    bool makeSlot (MixerStripKind, const PluginIdentity&, const juce::MemoryBlock* state, Slot& out, juce::String& error,
                   bool allowMissing);
    void install (MixerStripKind, int index);
    juce::var slotToVar (const Slot&) const;
    juce::String stripLabel (MixerStripKind, int index) const;
    double sampleRate() const;
    void changed();

    Engine& engine;
    juce::AudioPluginFormatManager& formats;
    PluginCatalog& catalog;
    std::array<Strip, kMaxTracks> tracks;
    std::array<Strip, kMixerBusCount> buses;
    std::array<Strip, kMixerOutputCount> outputs;
    bool hooksInstalled = false;
};
} // namespace lm
