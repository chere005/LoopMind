// The instrument slot (an instrument is chosen like an effect, not as the input) and the
// main area's panes (LOOPER / KEYS / PEDALBOARD / SONG / EDIT in any combination).

#include "TestRig.h"
#include "instruments/Instrument.h"
#include "instruments/KeyboardHub.h"
#include "midi/MidiDevices.h"
#include "model/AppSettings.h"
#include "model/BoardController.h"
#include "model/InstrumentTracks.h"
#include "model/PaneLayout.h"

#include <juce_core/juce_core.h>

namespace
{
using namespace lmtest;
const juce::String kCategory = "Instruments";

int presetIndex (const char* id) { return InstrumentPresets::indexOf (id); }

bool ampOrCabOn (const FxStackConfig& stack)
{
    for (const auto& slot : stack)
        if ((slot.type == FxType::Amp || slot.type == FxType::Cab) && ! slot.bypassed)
            return true;
    return false;
}

/** Peak of the master output over `samples` (the rig's outputs 0 / 1). */
float outputPeak (Rig& r, int samples)
{
    float peak = 0.0f;
    for (int done = 0; done < samples; done += 256)
    {
        r.block (256);
        for (int c = 0; c < 2; ++c)
            for (int i = 0; i < 256; ++i)
                peak = std::max (peak, std::abs (r.out[(size_t) c][(size_t) i]));
    }
    return peak;
}

//==============================================================================
class InstrumentSlotTest : public juce::UnitTest
{
public:
    InstrumentSlotTest() : juce::UnitTest ("InstrumentSlot", kCategory) {}

    void runTest() override
    {
        beginTest ("the slot drives the track's source; None returns it to its audio input");
        {
            Rig r;
            ProjectInfo info;
            auto& params = r.engine->trackParams (1);
            params.inputChannel.store (3);
            params.stereoInput.store (true);
            // the looper's sound is the input chain's: a track's slot never touches it
            info.inputFx = defaultTrackChainForTest();
            info.inputFx[(size_t) TrackSlot::Amp].bypassed = false;   // the guitar's chain
            ProjectIO::installTrackChains (*r.engine, info);
            const auto guitarFx = info.inputFx;
            expect (r.engine->getTrackChain (1) == nullptr, "an audio track has no chain");

            expect (InstrumentTracks::chooseSlot (*r.engine, info, 1, presetIndex ("ep-tine")));
            expect (dynamic_cast<MixerFxStack*> (r.engine->getTrackChain (1)) != nullptr, "an instrument track has its own");
            auto* instrument = r.engine->getTrackInstrument (1);
            expect (instrument != nullptr && instrument->getPresetIndex() == presetIndex ("ep-tine"));
            expect (InstrumentTracks::isSlotOn (*r.engine, 1));
            expect (! ampOrCabOn (info.trackFx[1]), "a new instrument track: amp / cab off");
            expect (isTrackChain (info.trackFx[1]));

            // another preset: same slot, the FX the player set stay
            info.trackFx[1][(size_t) TrackSlot::Eq1].bypassed = true;
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 1, presetIndex ("organ-jazz")));
            expectEquals (r.engine->getTrackInstrument (1)->getPresetIndex(), presetIndex ("organ-jazz"));
            expect (info.trackFx[1][(size_t) TrackSlot::Eq1].bypassed, "changing the instrument keeps the track's FX");
            expect (! InstrumentTracks::chooseSlot (*r.engine, info, 1, presetIndex ("organ-jazz")), "the same preset: no change");

            // None: back to the audio input it had
            info.trackMidiInputs[1] = "Oxygen 49";
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 1, InstrumentTracks::kNoInstrument));
            expect (r.engine->getTrackInstrument (1) == nullptr);
            expectEquals (params.inputChannel.load(), 3);
            expect (params.stereoInput.load());
            expect (info.trackMidiInputs[1].isEmpty());
            expect (InstrumentTracks::describe (*r.engine, 1).isEmpty());
            expect (fxStackIsDry (info.trackFx[1]) && r.engine->getTrackChain (1) == nullptr,
                    "back to audio: the instrument's FX go with it, the track has none");
            expect (info.inputFx == guitarFx, "the input chain kept its sound throughout");
            const auto* live = dynamic_cast<const MixerFxStack*> (r.engine->getInputChain());
            expect (live != nullptr && live->currentConfig() == guitarFx);
            expect (! InstrumentTracks::chooseSlot (*r.engine, info, 1, InstrumentTracks::kNoInstrument), "already audio");
            expect (InstrumentTracks::toVar (*r.engine, info, 1).isVoid(), "an audio track saves no instrument");
        }

        beginTest ("the slot's On switch silences the instrument, keeps it, and saves");
        {
            Rig r;
            ProjectInfo info;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.post (Command::Type::Select, 0, 0);
            InstrumentTracks::chooseSlot (*r.engine, info, 0, presetIndex ("pad-analog"));
            r.block (64);
            const uint8_t on[3] { 0x90, 60, 110 };
            r.engine->pushKeyboardMidi (7, on, 3);
            expectGreaterThan (outputPeak (r, 9600), 1.0e-3f);
            InstrumentTracks::setSlotOn (*r.engine, 0, false);
            r.block (256);
            expectLessThan (outputPeak (r, 4800), 1.0e-6f);
            expect (r.engine->getTrackInstrument (0) != nullptr, "off is not None");

            const auto saved = InstrumentTracks::toVar (*r.engine, info, 0);
            expect (! (bool) saved.getProperty ("on", true));
            expect (! InstrumentTracks::isLegacyVar (saved));
            InstrumentTracks::fromVar (*r.engine, info, 2, saved);
            expect (! InstrumentTracks::isSlotOn (*r.engine, 2));
            // choosing a sound switches the slot back on
            InstrumentTracks::chooseSlot (*r.engine, info, 0, presetIndex ("pad-analog"));
            expect (InstrumentTracks::isSlotOn (*r.engine, 0));
        }

        beginTest ("old projects that stored the instrument as the input source load into the slot");
        {
            Rig r;
            ProjectInfo info;
            // what 1.1.0 wrote: the input selector held the instrument, no "slot" / "on"
            auto* legacy = new juce::DynamicObject();
            legacy->setProperty ("preset", "ladder-bass");
            legacy->setProperty ("macros", juce::Array<juce::var> { 0.1, 0.2, 0.3, 0.4, 0.5 });
            legacy->setProperty ("midiIn", "Oxygen 49");
            const juce::var old (legacy);
            expect (InstrumentTracks::isLegacyVar (old));

            r.engine->trackParams (2).inputChannel.store (-1);   // the old selector could leave no input
            InstrumentTracks::fromVar (*r.engine, info, 2, old);
            auto* instrument = r.engine->getTrackInstrument (2);
            expect (instrument != nullptr && instrument->getPresetIndex() == presetIndex ("ladder-bass"));
            expectWithinAbsoluteError (instrument->getMacro (3), 0.4f, 1.0e-6f);
            expect (InstrumentTracks::isSlotOn (*r.engine, 2), "a migrated instrument is on");
            expectEquals (r.engine->trackParams (2).inputChannel.load(), 0);
            expectEquals (info.trackMidiInputs[2], juce::String ("Oxygen 49"));

            // saved again it is a slot; None then records the input
            const auto now = InstrumentTracks::toVar (*r.engine, info, 2);
            expect (! InstrumentTracks::isLegacyVar (now));
            expectEquals ((int) now.getProperty ("slot", 0), 1);
            expect (InstrumentTracks::chooseSlot (*r.engine, info, 2, InstrumentTracks::kNoInstrument));
            expect (r.engine->getTrackInstrument (2) == nullptr);
            expectEquals (r.engine->trackParams (2).inputChannel.load(), 0);

            // a whole 1.1.0 project file
            const auto folder = juce::File::getSpecialLocation (juce::File::tempDirectory)
                                    .getNonexistentChildFile ("LoopMindLegacyInstrument", "");
            expect (folder.createDirectory().wasOk());
            auto* track = new juce::DynamicObject();
            track->setProperty ("name", "Keys");
            track->setProperty ("inputChannel", 1);
            track->setProperty ("instrument", old);
            auto* root = new juce::DynamicObject();
            root->setProperty ("format", "LoopMind");
            root->setProperty ("version", 1);
            root->setProperty ("numTracks", 2);
            root->setProperty ("tracks", juce::Array<juce::var> { juce::var (new juce::DynamicObject()), juce::var (track) });
            expect (folder.getChildFile (ProjectIO::kProjectFileName).replaceWithText (juce::JSON::toString (juce::var (root))));
            juce::String error;
            ProjectInfo loaded;
            expect (ProjectIO::load (*r.engine, loaded, folder, error), error);
            folder.deleteRecursively();
            auto* keys = r.engine->getTrackInstrument (1);
            expect (keys != nullptr && keys->getPresetIndex() == presetIndex ("ladder-bass"));
            expect (InstrumentTracks::isSlotOn (*r.engine, 1));
            expectEquals (r.engine->trackParams (1).inputChannel.load(), 1, "its audio input is kept for None");
            expect (r.engine->getTrackInstrument (0) == nullptr);
        }

        beginTest ("the picker groups every preset; the Keys picker sets the keys' track's slot");
        {
            int listed = 0;
            for (int c = 0; c < InstrumentTracks::kPickerCategories; ++c)
            {
                const auto group = (InstrumentTracks::PickerCategory) c;
                expect (juce::String (InstrumentTracks::pickerCategoryName (group)).isNotEmpty());
                juce::StringArray shortNames, narrowNames;   // the Keys view's buttons: told apart under their group's heading
                for (auto preset : InstrumentTracks::presetsIn (group))
                {
                    expect (InstrumentTracks::pickerCategory (preset) == group);
                    const juce::String shortName (InstrumentTracks::pickerShortName (preset));
                    expect (shortName.isNotEmpty() && shortName.length() <= 11 && ! shortNames.contains (shortName), shortName);
                    shortNames.add (shortName);
                    const juce::String narrow (InstrumentTracks::pickerShortName (preset, true));
                    expect (narrow.isNotEmpty() && narrow.length() <= 8 && ! narrowNames.contains (narrow), narrow);
                    narrowNames.add (narrow);
                    ++listed;
                }
            }
            expectEquals (listed, InstrumentPresets::count());
            expect (InstrumentTracks::presetsIn (InstrumentTracks::PickerCategory::Plugins).empty());
            expect (InstrumentTracks::pickerCategory (presetIndex ("grand")) == InstrumentTracks::PickerCategory::Pianos);
            expect (InstrumentTracks::pickerCategory (presetIndex ("organ-rock")) == InstrumentTracks::PickerCategory::Organs);
            expect (InstrumentTracks::pickerCategory (presetIndex ("ladder-lead")) == InstrumentTracks::PickerCategory::MoogStyle);
            expect (InstrumentTracks::pickerCategory (presetIndex ("bass-sub")) == InstrumentTracks::PickerCategory::Synths);
            expect (InstrumentTracks::pickerCategory (presetIndex ("pads-electro")) == InstrumentTracks::PickerCategory::PadsDrums);

            Rig r;
            ProjectInfo info;
            // no instrument anywhere: the picker plays on the selected track
            r.post (Command::Type::Select, 2, 0);
            r.block (64);
            expectEquals (InstrumentTracks::keysTrack (*r.engine), 2);
            const auto target = InstrumentTracks::keysTrack (*r.engine);
            expect (InstrumentTracks::chooseSlot (*r.engine, info, target, presetIndex ("ladder-brass")));
            expectEquals (r.engine->getTrackInstrument (2)->getPresetIndex(), presetIndex ("ladder-brass"));

            // an audio track selected: the picker keeps editing the keyboard's instrument track
            r.post (Command::Type::Select, 0, 0);
            r.block (64);
            expectEquals (InstrumentTracks::keysTrack (*r.engine), 2);
            InstrumentTracks::chooseSlot (*r.engine, info, InstrumentTracks::keysTrack (*r.engine), presetIndex ("strings"));
            expectEquals (r.engine->getTrackInstrument (2)->getPresetIndex(), presetIndex ("strings"));
            expect (r.engine->getTrackInstrument (0) == nullptr, "the selected audio track is untouched");

            // prev / next in picker order, wrapping
            const auto order = InstrumentTracks::pickerOrder();
            expectEquals ((int) order.size(), InstrumentPresets::count());
            InstrumentTracks::chooseSlot (*r.engine, info, 2, order.back());
            expectEquals (InstrumentTracks::stepPreset (*r.engine, info, 2, 1), order.front());
            expectEquals (InstrumentTracks::stepPreset (*r.engine, info, 2, -1), order.back());
            expectEquals (InstrumentTracks::stepPreset (*r.engine, info, 0, 1), -1, "an audio track has no preset to step");
        }

        beginTest ("next / previous instrument preset are learn targets (keyboard controls and MIDI learn)");
        {
            for (const auto a : { Action::NextInstrument, Action::PrevInstrument })
            {
                const juce::String id (actionId (a));
                expect (id.isNotEmpty() && juce::String (actionName (a)).isNotEmpty());
                int found = -1;
                for (int i = 0; i < kNumActions; ++i)
                    if (id == actionId ((Action) i))
                        found = i;
                expectEquals (found, (int) a, "ids are unique");
                expect (Target::action (a).isValid());
            }

            Rig r;
            ProjectInfo info;
            BoardController controller (*r.engine, info, juce::File());
            InstrumentTracks::chooseSlot (*r.engine, info, 1, presetIndex ("grand"));
            r.block (64);

            // a keyboard button learned to "Next instrument preset": saved by id, it steps the keys' track
            const auto device = midiDeviceId ("Oxygen 49");
            auto& hub = r.engine->keyboardHub();
            const auto profile = hub.attachDevice (device, KeyboardLayouts::forDeviceName ("Oxygen 49"));
            int button = -1;
            for (int c = 0; c < hub.layoutOf (profile).numControls && button < 0; ++c)
                if (hub.layoutOf (profile).controls[(size_t) c].kind == KeyControlKind::Button)
                    button = c;
            expect (button >= 0);
            KeyControlConfig k;
            k.target = KeyTarget::Action;
            k.param = (int) Action::NextInstrument;
            k.binding = { KeyBinding::CC, 0, 99 };
            hub.setControl (button, k, profile);
            const auto saved = hub.toVar (profile);
            hub.resetControls (profile);
            hub.fromVar (saved, profile);
            expect (hub.getControl (button, profile) == k, "the learned target survives a settings round trip");

            const auto order = InstrumentTracks::pickerOrder();
            const auto at = (int) (std::find (order.begin(), order.end(), presetIndex ("grand")) - order.begin());
            const uint8_t press[3] { 0xb0, 99, 127 }, release[3] { 0xb0, 99, 0 };
            r.engine->pushKeyboardMidi (device, press, 3);
            r.block (64);
            r.engine->pushKeyboardMidi (device, release, 3);
            r.block (64);
            controller.update();
            expectEquals (r.engine->getTrackInstrument (1)->getPresetIndex(), order[(size_t) (at + 1)]);

            // and from the FBV / MIDI learn (Engine::postAction): previous
            r.engine->postAction (Action::PrevInstrument);
            r.block (64);
            controller.update();
            expectEquals (r.engine->getTrackInstrument (1)->getPresetIndex(), presetIndex ("grand"));

            // a MIDI-learn mapping by id
            MidiMapping mapping;
            const auto entry = mapping.bind (Target::action (Action::PrevInstrument), MidiBinding { MidiBinding::Type::CC, 1, 21 });
            expect (entry >= 0);
            MidiMapping restored;
            restored.fromVar (mapping.toVar());
            expect (restored.findTargetEntry (Target::action (Action::PrevInstrument)) >= 0);
        }

        beginTest ("no allocation in the callback while instruments are switched in the slot");
        {
            Rig r;
            ProjectInfo info;
            r.sizes = { 32, 64, 128, 333, 512 };
            juce::Random rng (2026);
            const auto order = InstrumentTracks::pickerOrder();
            for (int step = 0; step < 240; ++step)
            {
                const auto t = rng.nextInt (4);
                switch (rng.nextInt (6))
                {
                    case 0: InstrumentTracks::chooseSlot (*r.engine, info, t, InstrumentTracks::kNoInstrument); break;
                    case 1: InstrumentTracks::chooseSlot (*r.engine, info, t, order[(size_t) rng.nextInt ((int) order.size())]); break;
                    case 2: InstrumentTracks::stepPreset (*r.engine, info, t, rng.nextBool() ? 1 : -1); break;
                    case 3: InstrumentTracks::setSlotOn (*r.engine, t, rng.nextBool()); break;
                    default:
                    {
                        const uint8_t on[3] { 0x90, (uint8_t) (36 + rng.nextInt (48)), 100 };
                        r.engine->pushKeyboardMidi (5, on, 3);
                        if (rng.nextBool())
                            r.engine->postAction (rng.nextBool() ? Action::NextInstrument : Action::PrevInstrument);
                        break;
                    }
                }
                r.run (512);
                Engine::UiRequest request;
                while (r.engine->popUiRequest (request)) {}
            }
            expectEquals (r.callbackAllocations, 0LL);
        }
    }

    static FxStackConfig defaultTrackChainForTest() { return trackChain(); }
};

//==============================================================================
class PaneLayoutTest : public juce::UnitTest
{
public:
    PaneLayoutTest() : juce::UnitTest ("PaneLayout", kCategory) {}

    void runTest() override
    {
        beginTest ("panes toggle in any combination, never down to none");
        {
            PaneLayout layout;
            expect (layout.isVisible (Pane::Looper) && ! layout.isVisible (Pane::Keys) && ! layout.isVisible (Pane::Pedalboard));
            expect (! layout.toggle (Pane::Looper), "the last pane stays");
            expect (layout.isVisible (Pane::Looper));
            expect (layout.toggle (Pane::Keys));
            expect (layout.toggle (Pane::Pedalboard));
            expectEquals (layout.visibleCount(), 3);
            expect (layout.toggle (Pane::Looper));
            expect (layout.toggle (Pane::Keys));
            expectEquals (layout.visibleCount(), 1);
            expect (! layout.toggle (Pane::Pedalboard));
            expect (layout.isVisible (Pane::Pedalboard));
            layout.showOnly (Pane::Keys);
            expectEquals (layout.visibleCount(), 1);
            expect (layout.isVisible (Pane::Keys));
            expect (! layout.setVisible (Pane::Keys, false));
            expect (! layout.toggle (Pane::Count));
        }

        beginTest ("the board mode is independent of the panes; a single board view follows it");
        {
            Rig r;
            PaneLayout layout;
            layout.setVisible (Pane::Keys, true);   // LOOPER + KEYS
            r.engine->setBoardMode (BoardMode::Loop);

            // hiding the active board mode's pane leaves the board alone
            expect (layout.toggle (Pane::Looper));
            expect (r.engine->fbv().mode() == BoardMode::Loop);
            r.engine->postAction (Action::Cycle);   // the board still records on LOOPER
            r.block (64);
            expect (r.state (0, 0) == ClipState::Recording);

            // Tab with only Keys up: no pane moves
            r.engine->setBoardMode (BoardMode::Pedalboard);
            layout.boardModeChanged (BoardMode::Pedalboard);
            expect (! layout.isVisible (Pane::Looper) && ! layout.isVisible (Pane::Pedalboard) && layout.isVisible (Pane::Keys));

            // the PEDALBOARD pane alone stays (it shows both modes' switches); Keys stay
            layout.setVisible (Pane::Pedalboard, true);
            layout.boardModeChanged (BoardMode::Loop);
            expect (! layout.isVisible (Pane::Looper) && layout.isVisible (Pane::Pedalboard) && layout.isVisible (Pane::Keys));
            // the LOOPER grid alone gives way to the PEDALBOARD pane in PEDALBOARD mode
            layout.setVisible (Pane::Pedalboard, false);
            layout.setVisible (Pane::Looper, true);
            layout.boardModeChanged (BoardMode::Pedalboard);
            expect (! layout.isVisible (Pane::Looper) && layout.isVisible (Pane::Pedalboard));
            layout.setVisible (Pane::Looper, false);

            // both up: Tab only switches the board
            layout.setVisible (Pane::Looper, true);
            const auto before = layout;
            layout.boardModeChanged (BoardMode::Loop);
            expect (layout == before);

            // and toggling panes never touches the board mode
            r.engine->setBoardMode (BoardMode::Pedalboard);
            for (int p = 0; p < kPaneCount; ++p)
            {
                layout.toggle ((Pane) p);
                expect (r.engine->fbv().mode() == BoardMode::Pedalboard);
            }
        }

        beginTest ("the layout persists in the app settings (panes, arrangement, dividers)");
        {
            AppSettings settings;
            settings.panes.visible = { true, true, true };
            settings.panes.arrangement = PaneArrangement::Stack;
            settings.panes.setSplits (0.31, 0.72);
            const auto file = juce::File::createTempFile (".json");
            expect (settings.save (file));
            AppSettings restored;
            expect (restored.load (file));
            expect (restored.panes == settings.panes);
            expect (restored.panes.arrangement == PaneArrangement::Stack);
            expectWithinAbsoluteError (restored.panes.mainSplit, 0.31, 1.0e-9);
            expectWithinAbsoluteError (restored.panes.stackSplit, 0.72, 1.0e-9);

            for (const auto arrangement : { PaneArrangement::Columns, PaneArrangement::Row })
            {
                PaneLayout layout;
                layout.visible = { false, true, true };
                layout.arrangement = arrangement;
                expect (PaneLayout::fromVar (layout.toVar()) == layout);
            }

            // settings from before panes: the saved board mode's view
            expect (PaneLayout::fromVar ({}, BoardMode::Pedalboard).isVisible (Pane::Pedalboard));
            expectEquals (PaneLayout::fromVar ({}, BoardMode::Pedalboard).visibleCount(), 1);
            expect (PaneLayout::fromVar ({}, BoardMode::Loop).isVisible (Pane::Looper));
            // nonsense: clamped, never empty
            auto* junk = new juce::DynamicObject();
            junk->setProperty ("visible", juce::Array<juce::var> { "nothing" });
            junk->setProperty ("mainSplit", 7.0);
            junk->setProperty ("stackSplit", "x");
            const auto fixed = PaneLayout::fromVar (juce::var (junk));
            expectEquals (fixed.visibleCount(), 1);
            expectWithinAbsoluteError (fixed.mainSplit, PaneLayout::kMaxSplit, 1.0e-9);
            expectWithinAbsoluteError (fixed.stackSplit, 0.5, 1.0e-9);
            juce::ignoreUnused (file.deleteFile());
        }

        beginTest ("dividers keep each pane at its minimum size when there is room");
        {
            expectEquals (paneSplitPixels (1000, 0.5, 300, 300), 500);
            expectEquals (paneSplitPixels (1000, 0.1, 300, 300), 300);
            expectEquals (paneSplitPixels (1000, 0.95, 300, 300), 700);
            expectEquals (paneSplitPixels (400, 0.5, 300, 100), 300);
            const auto squeezed = paneSplitPixels (300, 0.5, 300, 300);   // too small: shared
            expectEquals (squeezed, 150);
            expectEquals (paneSplitPixels (0, 0.5, 10, 10), 0);
        }

        beginTest ("Song and Edit: old settings leave them hidden, new ones round-trip with weights");
        {
            // settings written before Song / Edit: three names, splits, no weights
            auto* old = new juce::DynamicObject();
            old->setProperty ("visible", juce::Array<juce::var> { "looper", "keys" });
            old->setProperty ("arrangement", "row");
            old->setProperty ("mainSplit", 0.4);
            old->setProperty ("stackSplit", 0.75);
            const auto loaded = PaneLayout::fromVar (juce::var (old));
            expect (loaded.isVisible (Pane::Looper) && loaded.isVisible (Pane::Keys));
            expect (! loaded.isVisible (Pane::Song) && ! loaded.isVisible (Pane::Edit) && ! loaded.isVisible (Pane::Pedalboard));
            expect (loaded.arrangement == PaneArrangement::Row);
            expectWithinAbsoluteError (loaded.mainSplit, 0.4, 1.0e-9);
            expectWithinAbsoluteError (loaded.stackSplit, 0.75, 1.0e-9);
            expectWithinAbsoluteError (loaded.weights[(size_t) Pane::Pedalboard], 1.5, 1.0e-9);   // derived from stackSplit
            expectWithinAbsoluteError (loaded.weights[(size_t) Pane::Keys], 0.5, 1.0e-9);
            expectWithinAbsoluteError (loaded.weights[(size_t) Pane::Edit], 1.0, 1.0e-9);
            expectEquals (juce::String (paneName (Pane::Looper)), juce::String ("Loops"));
            expectEquals (juce::String (paneName (Pane::Song)), juce::String ("Multitrack"));
            expectEquals (juce::String (paneName (Pane::Edit)), juce::String ("Track"));
            expectEquals (juce::String (paneId (Pane::Looper)), juce::String ("looper"));
            expectEquals (juce::String (paneId (Pane::Song)), juce::String ("song"));
            expectEquals (juce::String (paneId (Pane::Edit)), juce::String ("edit"));

            PaneLayout layout;
            layout.visible = { true, false, true, true, true };
            layout.arrangement = PaneArrangement::Stack;
            layout.setSplits (0.3, 0.6);
            layout.setPairSplit (Pane::Keys, Pane::Edit, 0.7);
            layout.setPairSplit (Pane::Looper, Pane::Song, 0.35);
            const auto saved = layout.toVar();
            expectEquals (saved.getProperty ("visible", {}).size(), 4);
            const auto back = PaneLayout::fromVar (saved);
            expect (back == layout);
            expect (back.isVisible (Pane::Song) && back.isVisible (Pane::Edit));
            expectWithinAbsoluteError (back.weights[(size_t) Pane::Looper] / back.weights[(size_t) Pane::Song], 0.35 / 0.65, 1.0e-4);

            // equal shares again
            layout.resetPair (Pane::Looper, Pane::Song);
            expectWithinAbsoluteError (layout.weights[(size_t) Pane::Looper], layout.weights[(size_t) Pane::Song], 1.0e-9);
            layout.centreAll();
            expect (layout.weights == PaneLayout().weights);
        }

        beginTest ("hiding the last visible pane is refused, Song and Edit included");
        {
            PaneLayout layout;
            layout.showOnly (Pane::Song);
            expect (! layout.toggle (Pane::Song));
            expect (layout.isVisible (Pane::Song) && layout.visibleCount() == 1);
            expect (layout.toggle (Pane::Edit));
            expect (layout.toggle (Pane::Song));
            expect (! layout.toggle (Pane::Edit));
            expect (layout.isVisible (Pane::Edit));
        }

        beginTest ("the board mode follows Looper / Pedalboard only, never Song or Edit");
        {
            PaneLayout layout;
            layout.visible = { true, false, false, true, true };   // Looper + Song + Edit
            layout.boardModeChanged (BoardMode::Pedalboard);
            expect (layout.isVisible (Pane::Pedalboard) && ! layout.isVisible (Pane::Looper));
            expect (layout.isVisible (Pane::Song) && layout.isVisible (Pane::Edit));
            layout.boardModeChanged (BoardMode::Loop);   // the PEDALBOARD pane stays: it shows LOOPER's switches
            expect (layout.isVisible (Pane::Pedalboard) && ! layout.isVisible (Pane::Looper));
            layout.visible = { false, false, false, true, true };   // neither board pane: nothing moves
            layout.boardModeChanged (BoardMode::Pedalboard);
            expect (! layout.isVisible (Pane::Looper) && ! layout.isVisible (Pane::Pedalboard));
            expect (layout.isVisible (Pane::Song) && layout.isVisible (Pane::Edit));
        }

        beginTest ("a run of panes shares its length by weight and keeps minimums");
        {
            const auto equal = paneRunPixels (900, { 1.0, 1.0, 1.0 }, { 100, 100, 100 });
            expectEquals (equal[0] + equal[1] + equal[2], 900);
            expectEquals (equal[0], 300);
            const auto weighted = paneRunPixels (800, { 2.0, 1.0, 1.0 }, { 100, 100, 100 });
            expectEquals (weighted[0], 400);
            const auto held = paneRunPixels (1000, { 8.0, 1.0, 1.0 }, { 100, 300, 100 });   // the small ones are held at their minimum
            expectEquals (held[1], 300);
            expectEquals (held[0] + held[1] + held[2], 1000);
            const auto cramped = paneRunPixels (300, { 1.0, 1.0, 1.0 }, { 200, 200, 200 });   // no room: in proportion
            expectEquals (cramped[0] + cramped[1] + cramped[2], 300);
            expectEquals (cramped[0], 100);
            expectEquals (paneRunPixels (500, { 1.0, 1.0 }, { 100, 100 })[0], 250);
        }
    }
};

//==============================================================================
class FooterBoardTest : public juce::UnitTest
{
public:
    FooterBoardTest() : juce::UnitTest ("FooterBoard", kCategory) {}

    void runTest() override
    {
        beginTest ("Auto condenses the footer board while the Pedalboard pane is up");
        {
            PaneLayout layout;   // Looper only
            expect (! footerBoardHidden (FooterBoard::Auto, layout));
            layout.setVisible (Pane::Keys, true);
            expect (! footerBoardHidden (FooterBoard::Auto, layout));
            layout.setVisible (Pane::Pedalboard, true);
            expect (footerBoardHidden (FooterBoard::Auto, layout));
            layout.showOnly (Pane::Pedalboard);
            expect (footerBoardHidden (FooterBoard::Auto, layout));
            for (int p = 0; p < kPaneCount; ++p)
            {
                layout.showOnly ((Pane) p);
                expect (! footerBoardHidden (FooterBoard::Full, layout));
                expect (footerBoardHidden (FooterBoard::Hidden, layout));
            }
        }

        beginTest ("the footer choice persists; older settings are Auto; nonsense is Auto");
        {
            const auto file = juce::File::createTempFile (".json");
            for (const auto choice : { FooterBoard::Auto, FooterBoard::Full, FooterBoard::Hidden })
            {
                AppSettings settings;
                settings.footerBoard = choice;
                expect (settings.save (file));
                AppSettings restored;
                expect (restored.load (file));
                expect (restored.footerBoard == choice);
                expect (footerBoardFromId (footerBoardId (choice)) == choice);
            }

            // settings written before the choice existed: no "footerBoard" key
            AppSettings old;
            old.footerBoard = FooterBoard::Hidden;
            expect (old.save (file));
            auto json = juce::JSON::parse (file);
            expect (json.isObject());
            json.getDynamicObject()->removeProperty ("footerBoard");
            expect (file.replaceWithText (juce::JSON::toString (json)));
            AppSettings migrated;
            expect (migrated.load (file));
            expect (migrated.footerBoard == FooterBoard::Auto);

            expect (footerBoardFromId ("sideways") == FooterBoard::Auto);
            expect (footerBoardFromId ({}) == FooterBoard::Auto);
            for (int f = 0; f < (int) FooterBoard::Count; ++f)
                expect (juce::String (footerBoardName ((FooterBoard) f)).isNotEmpty());
            juce::ignoreUnused (file.deleteFile());
        }
    }
};

InstrumentSlotTest instrumentSlotTest;
PaneLayoutTest paneLayoutTest;
FooterBoardTest footerBoardTest;
} // namespace
