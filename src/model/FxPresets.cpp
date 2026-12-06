#include "FxPresets.h"
#include "../engine/AmpCab.h"
#include "../engine/CabIrLibrary.h"
#include "../engine/NamModel.h"

#include <algorithm>
#include <string_view>

namespace lm
{
namespace
{
constexpr const char* kFormat = "loopmind-fx-preset";
constexpr int kVersion = 1;

// Voicings: 0 Clean, 1 Crunch, 2 Lead, 3 Modern high gain, 4 Bass, 5 NAM model.
FxSlotConfig amp (int voicing, float gain, float bass, float mid, float treble, float masterDb = 0.0f, uint32_t model = 0)
{
    auto slot = defaultFxSlot (FxType::Amp);
    slot.values = { (float) voicing, gain, bass, mid, treble, masterDb, (float) model, kAmpGateDefault };
    return slot;
}

// The maintainer's own NAM capture and cabinet IR, referenced by file name (never bundled: both are
// TONE3000-licensed for personal use). When Documents/LoopMind/Models or .../IRs lacks them,
// the amp plays its native Clean voicing and the cab the AK UK 4x12 Vintage.
const juce::String kTwinModelFile = "73 Twin Reverb V 555 DI 2.nam";
const juce::String kMesaIrFile = "TF MESA ST 4X12A V30 57 3 - Enhanced.wav";

// Cabinets: 0 1x12 open, 1 2x12 open, 2 4x12 modern, 3 4x12 vintage, 4 1x10, 5 4x10 bass
// (designed), 6 User IR, then the AK-SPKRS measured cabinets (kCabinetNames order).
constexpr int kAkUsVintageOpen = kFirstAkCabinet, kAkUsModern = kFirstAkCabinet + 2,
              kAkUkVintage = kFirstAkCabinet + 4, kAkUk80s = kFirstAkCabinet + 5, kAkUkModern = kFirstAkCabinet + 6;
static_assert (std::string_view (kCabinetNames[kAkUsVintageOpen]) == "AK US 2x12 Vintage open"
               && std::string_view (kCabinetNames[kAkUsModern]) == "AK US 4x12 Modern"
               && std::string_view (kCabinetNames[kAkUkVintage]) == "AK UK 4x12 Vintage"
               && std::string_view (kCabinetNames[kAkUk80s]) == "AK UK 4x12 80s"
               && std::string_view (kCabinetNames[kAkUkModern]) == "AK UK 4x12 Modern");

/** A cabinet; `right` and `stereo` put a second cabinet (or mic) on the right side. */
FxSlotConfig cab (int cabinet, float lowCut = 60.0f, float highCut = 12000.0f, int right = -1, float stereo = 0.0f,
                  uint32_t userIr = 0)
{
    auto slot = defaultFxSlot (FxType::Cab);
    slot.values = { (float) cabinet, lowCut, highCut, (float) userIr, (float) std::max (0, right), right >= 0 ? stereo : 0.0f };
    return slot;
}

FxSlotConfig effect (FxType type, std::initializer_list<float> values, float mix)
{
    auto slot = defaultFxSlot (type);
    std::copy (values.begin(), values.end(), slot.values.begin());
    slot.mix = mix;
    return slot;
}

FxSlotConfig drive (float db, float toneHz, float levelDb) { return effect (FxType::Drive, { db, toneHz, levelDb }, 0.5f); }
FxSlotConfig chorus (float hz, float depthMs, float feedback, float mix) { return effect (FxType::Chorus, { hz, depthMs, feedback }, mix); }
FxSlotConfig delay (float ms, float feedback, float dampingHz, float mix) { return effect (FxType::Delay, { ms, feedback, dampingHz }, mix); }
FxSlotConfig reverb (float size, float damping, float mix) { return effect (FxType::Reverb, { size, damping, 1.0f }, mix); }
FxSlotConfig comp (float thresholdDb, float ratio, float attackMs, float releaseMs, float makeupDb, float mix = 0.5f)
{
    return effect (FxType::Compressor, { thresholdDb, ratio, attackMs, releaseMs, makeupDb }, mix);
}
FxSlotConfig eq (float lowDb, float midHz, float midDb, float highDb, float lowCutHz = 20.0f, float highCutHz = 20000.0f)
{
    return effect (FxType::Eq, { lowDb, midHz, midDb, highDb, lowCutHz, highCutHz }, 0.5f);
}
FxSlotConfig room (float size, float width, float toneHz, float mix) { return effect (FxType::Room, { size, width, toneHz }, mix); }

std::vector<FxPreset> makeFactory()
{
    // Bank 1 (the only factory bank) matches the FBV labels: A Clean, B Crunch, C Lead,
    // D Ambient. Every preset is matched to about -14 LUFS short-term (S90) on a perceived
    // scale that charges spiky tones for their crest factor (tonerig::perceivedLoudness), true
    // peak below -1 dBTP, for a DI guitar peaking anywhere from -6 to -18 dBFS; see
    // tools/LoopMindRender --levels and the PresetTone tests. The cleans level the guitar with
    // the chain's compressor in front of the amp (instant attack, then the amp's input
    // leveller); the Amp's Master sets the preset level. Every cab runs a second cabinet on the
    // right (Stereo) and every preset ends in a short stereo Room for width; the mono sum stays
    // within ~1 dB.
    const auto twin = NamLibrary::idForName (kTwinModelFile);
    const auto mesa = CabIrLibrary::idForName (kMesaIrFile);
    constexpr int kAkUs80s = kFirstAkCabinet + 1, kAkUsModernWarm = kFirstAkCabinet + 3;
    // Each preset lists the effects it switches on, in chain order; toTrackChain() places them
    // on the track chain with every other slot off at its default settings.
    std::vector<FxPreset> presets {
        // Clean: the maintainer's NAM '73 Twin Reverb through a Mesa 4x12 V30 IR, the AK US 4x12 80s as
        // the stereo second cab. Without those files: the native Clean voicing and AK cabinets.
        { "Clean", { comp (-36.0f, 8.0f, 0.1f, 150.0f, 16.0f, 1.0f), amp (kNamVoicing, 6.0f, 3.0f, 6.0f, 7.0f, -2.3f, twin),
                     cab (kUserIrCabinet, 90.0f, 10000.0f, kAkUs80s, 0.5f, mesa),
                     eq (0.0f, 200.0f, -4.0f, 1.0f), eq (0.0f, 2800.0f, 4.5f, 0.0f),
                     room (0.35f, 0.9f, 6500.0f, 0.25f), reverb (0.5f, 0.45f, 0.18f) } },
        { "Crunch", { amp (1, 5.5f, 3.0f, 6.0f, 6.5f, 2.3f), cab (kAkUk80s, 80.0f, 10000.0f, kAkUkVintage, 0.5f),
                      eq (0.0f, 190.0f, -5.0f, 1.0f), eq (0.0f, 1700.0f, 6.0f, 0.0f),
                      room (0.3f, 0.9f, 5500.0f, 0.22f), reverb (0.4f, 0.5f, 0.12f) } },
        { "Lead", { drive (0.0f, 5000.0f, 0.0f), amp (2, 6.0f, 4.0f, 6.5f, 5.5f, 0.4f), cab (kAkUkModern, 100.0f, 9500.0f, kAkUsModernWarm, 0.5f),
                    eq (2.0f, 190.0f, 0.0f, 1.0f), eq (0.0f, 1700.0f, 2.0f, 0.0f), delay (380.0f, 0.32f, 3500.0f, 0.22f),
                    room (0.35f, 0.9f, 5000.0f, 0.22f), reverb (0.55f, 0.5f, 0.18f) } },
        { "Ambient", { comp (-30.0f, 4.0f, 0.1f, 200.0f, 0.0f, 1.0f), amp (0, 4.0f, 4.0f, 5.5f, 6.5f, 3.8f), cab (0, 80.0f, 11000.0f, 1, 0.5f),
                       chorus (0.35f, 4.0f, 0.1f, 0.35f), delay (520.0f, 0.5f, 3000.0f, 0.3f),
                       room (0.6f, 1.0f, 5000.0f, 0.28f), reverb (0.85f, 0.4f, 0.4f) } },
    };
    for (auto& preset : presets)
        preset.stack = toTrackChain (preset.stack).chain;
    return presets;
}} // namespace

namespace FxPresets
{
const std::vector<FxPreset>& factory()
{
    static const auto presets = makeFactory();
    return presets;
}

juce::File defaultUserFolder()
{
    auto base = juce::File::getSpecialLocation (juce::File::userApplicationDataDirectory);
   #if JUCE_MAC
    base = base.getChildFile ("Application Support");
   #endif
    return base.getChildFile ("LoopMind").getChildFile ("presets");
}

juce::var toJson (const juce::String& name, const FxStackConfig& stack, const juce::var& plugins, const juce::var& board)
{
    auto* object = new juce::DynamicObject();
    object->setProperty ("format", kFormat);
    object->setProperty ("version", kVersion);
    object->setProperty ("name", name);
    object->setProperty ("fx", ProjectIO::fxStackToJson (stack));
    if (plugins.isArray())
        object->setProperty ("plugins", plugins);
    if (board.isObject())
        object->setProperty ("board", board);
    return juce::var (object);
}

std::optional<FxPreset> fromJson (const juce::var& json)
{
    if (json.getProperty ("format", {}).toString() != kFormat || ! json.getProperty ("fx", {}).isArray())
        return {};
    FxPreset preset;
    preset.name = json.getProperty ("name", {}).toString().trim();
    if (preset.name.isEmpty())
        return {};
    // a preset saved before the fixed chain: its effects are mapped onto the chain
    auto mapped = toTrackChain (ProjectIO::fxStackFromJson (json.getProperty ("fx", {})));
    preset.stack = std::move (mapped.chain);
    for (const auto& name : mapped.dropped)
        preset.notes.add (juce::String (name) + " left out (no free slot in the track chain)");
    preset.factory = false;
    if (const auto plugins = json.getProperty ("plugins", {}); plugins.isArray())
        preset.plugins = plugins;
    if (const auto board = json.getProperty ("board", {}); board.isObject())
        preset.board = board;
    return preset;
}

std::vector<FxPreset> loadUser (const juce::File& folder)
{
    std::vector<FxPreset> presets;
    if (! folder.isDirectory())
        return presets;
    for (const auto& file : folder.findChildFiles (juce::File::findFiles, false, "*.json"))
        if (auto preset = fromJson (juce::JSON::parse (file)))
        {
            preset->file = file;
            presets.push_back (std::move (*preset));
        }
    std::sort (presets.begin(), presets.end(), [] (const FxPreset& a, const FxPreset& b)
               { return a.name.compareNatural (b.name) < 0; });
    return presets;
}

std::vector<FxPreset> all (const juce::File& userFolder)
{
    auto presets = factory();
    for (auto& preset : loadUser (userFolder))
        presets.push_back (std::move (preset));
    return presets;
}

juce::File userFile (const juce::File& folder, const juce::String& name)
{
    return folder.getChildFile (juce::File::createLegalFileName (name.trim()) + ".json");
}

bool saveUser (const juce::File& folder, const juce::String& name, const FxStackConfig& stack,
               juce::String& error, juce::File* written, const juce::var& plugins, const juce::var& board)
{
    const auto trimmed = name.trim();
    const auto fileName = juce::File::createLegalFileName (trimmed);
    if (trimmed.isEmpty() || fileName.isEmpty())
    {
        error = "Give the preset a name.";
        return false;
    }
    if (! folder.createDirectory())
    {
        error = "Could not create " + folder.getFullPathName();
        return false;
    }
    const auto file = folder.getChildFile (fileName + ".json");
    if (! file.replaceWithText (juce::JSON::toString (toJson (trimmed, stack, plugins, board))))
    {
        error = "Could not write " + file.getFullPathName();
        return false;
    }
    if (written != nullptr)
        *written = file;
    return true;
}

juce::File defaultFile (const juce::File& userFolder)
{
    if (userFolder == juce::File())
        return {};
    return userFolder.getParentDirectory().getChildFile ("default.json");
}

std::optional<FxPreset> loadDefault (const juce::File& userFolder)
{
    const auto file = defaultFile (userFolder);
    if (file == juce::File() || ! file.existsAsFile())
        return {};
    auto preset = fromJson (juce::JSON::parse (file));
    if (preset)
        preset->file = file;
    return preset;
}

bool saveDefault (const juce::File& userFolder, const FxStackConfig& stack, juce::String& error,
                  const juce::var& plugins, const juce::var& board)
{
    const auto file = defaultFile (userFolder);
    if (file == juce::File() || ! file.getParentDirectory().createDirectory())
    {
        error = "Could not create the folder for the default sound";
        return false;
    }
    if (! file.replaceWithText (juce::JSON::toString (toJson ("Default", stack, plugins, board))))
    {
        error = "Could not write " + file.getFullPathName();
        return false;
    }
    return true;
}

bool removeDefault (const juce::File& userFolder, juce::String& error)
{
    const auto file = defaultFile (userFolder);
    if (file == juce::File() || ! file.existsAsFile())
        return true;
    if (! file.deleteFile())
    {
        error = "Could not delete " + file.getFullPathName();
        return false;
    }
    return true;
}

bool removeUser (const FxPreset& preset, juce::String& error)
{
    if (preset.factory || ! preset.file.existsAsFile())
    {
        error = "Only saved user presets can be deleted.";
        return false;
    }
    if (! preset.file.moveToTrash() && ! preset.file.deleteFile())
    {
        error = "Could not delete " + preset.file.getFullPathName();
        return false;
    }
    return true;
}

int bankCount (int presetCount) noexcept
{
    return std::max (1, (presetCount + kBankSize - 1) / kBankSize);
}

void applyToTrack (Engine& engine, ProjectInfo& info, int track, int scene, const FxStackConfig& stack)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    // the whole track chain is replaced in place: same slots, same order, new on/off and settings
    auto limited = toTrackChain (stack).chain;
    if (scene >= 0 && scene < kMaxScenes)
        if (auto& custom = info.sceneTrackFx[(size_t) track][(size_t) scene])
        {
            *custom = std::move (limited);
            info.applyFxStack (engine, MixerStripKind::Track, track, scene);
            return;
        }
    info.trackFx[(size_t) track] = std::move (limited);
    info.applyFxStack (engine, MixerStripKind::Track, track);
}

PluginHooks& pluginHooks()
{
    static PluginHooks hooks;
    return hooks;
}

void applyPreset (Engine& engine, ProjectInfo& info, int track, int scene, const FxPreset& preset)
{
    applyToTrack (engine, info, track, scene, preset.stack);
    if (preset.plugins.isArray() && pluginHooks().apply)
        pluginHooks().apply (track, preset.plugins);
}
} // namespace FxPresets
} // namespace lm
