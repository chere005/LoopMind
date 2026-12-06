// An offline host for the built LoopMind Pedalboard plugins (AU / VST3): loads each one the way a
// DAW does, renders audio, presses switches with host MIDI, checks the state round trip and the
// live-instance handoff between two instances, and snapshots the editor to PNG (live and not
// live). Never shipped; prints PASS / FAIL lines and exits non-zero on a failure.
//
//   PedalboardHostCheck [<plugin path> ...] [--png-dir <dir>]
//
// A path ends in .vst3 or .component.

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

#include "PedalboardProcessor.h"

#include <cmath>
#include <iostream>

namespace
{
int failures = 0;

void check (bool ok, const juce::String& what)
{
    std::cout << (ok ? "PASS  " : "FAIL  ") << what << std::endl;
    if (! ok)
        ++failures;
}

void pump (int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil (ms);
}

std::unique_ptr<juce::AudioPluginInstance> load (juce::AudioPluginFormatManager& formats, const juce::File& path, juce::String& error)
{
    for (auto* format : formats.getFormats())
    {
        if (! format->fileMightContainThisPluginType (path.getFullPathName()))
            continue;
        juce::OwnedArray<juce::PluginDescription> found;
        format->findAllTypesForFile (found, path.getFullPathName());
        if (found.isEmpty())
        {
            error = "no plugin found in " + path.getFullPathName();
            return {};
        }
        return formats.createPluginInstance (*found[0], 48000.0, 256, error);
    }
    error = "no format reads " + path.getFullPathName();
    return {};
}

float renderBlock (juce::AudioPluginInstance& plugin, juce::MidiBuffer midi, double& phase, bool& finite)
{
    juce::AudioBuffer<float> buffer (2, 256);
    for (int i = 0; i < 256; ++i)
    {
        const auto v = 0.1f * (float) std::sin (phase);
        phase += 2.0 * 3.14159265358979 * 220.0 / 48000.0;
        buffer.setSample (0, i, v);
        buffer.setSample (1, i, v);
    }
    plugin.processBlock (buffer, midi);
    float peak = 0.0f;
    for (int c = 0; c < 2; ++c)
        for (int i = 0; i < 256; ++i)
        {
            const auto v = buffer.getSample (c, i);
            finite = finite && std::isfinite (v);
            peak = std::max (peak, std::abs (v));
        }
    return peak;
}

juce::MidiBuffer press (int cc)
{
    juce::MidiBuffer midi;
    midi.addEvent (juce::MidiMessage::controllerEvent (1, cc, 127), 0);
    midi.addEvent (juce::MidiMessage::controllerEvent (1, cc, 0), 1);
    return midi;
}

/** The editor of one of the plugin's own processors (compiled into this tool: a hosted plugin's
    editor is a native view and cannot be snapshotted) to PNG. */
void snapshot (lm::PedalboardProcessor& processor, const juce::File& png)
{
    std::unique_ptr<juce::AudioProcessorEditor> editor (processor.createEditorIfNeeded());
    check (editor != nullptr, "an editor opens (" + png.getFileName() + ")");
    if (editor == nullptr)
        return;
    editor->setVisible (true);   // off screen: only so it paints into the snapshot
    pump (400);
    const auto image = editor->createComponentSnapshot (editor->getLocalBounds(), true, 1.0f);
    png.deleteFile();
    juce::FileOutputStream out (png);
    juce::PNGImageFormat format;
    check (out.openedOk() && format.writeImageToStream (image, out), "snapshot written: " + png.getFullPathName());
}

/** Two instances of the plugin's own processor: the first live, the second not; a few switches on. */
void snapshots (const juce::File& dir)
{
    juce::String live = "pedalboard-live.png", standby = "pedalboard-standby.png";
    lm::PedalboardProcessor a, b;
    for (auto* p : { &a, &b })
    {
        p->setPlayConfigDetails (2, 2, 48000.0, 256);
        p->prepareToPlay (48000.0, 256);
    }
    double phase = 0.0;
    bool finite = true;
    // a: Drive 1 (TAP), Delay, Tremolo (STOMP), the pedal in its wah position; b: a long preset name
    // and a long NAM file name, a few other switches
    for (const auto cc : { 32, 26, 24, 34 })
    {
        juce::MidiBuffer midi = press (cc);
        if (cc == 34)
        {
            midi.clear();
            midi.addEvent (juce::MidiMessage::controllerEvent (1, 34, 90), 0);
        }
        juce::AudioBuffer<float> buffer (2, 256);
        buffer.clear();
        a.processBlock (buffer, midi);
    }
    check (a.isLive() && ! b.isLive(), "the first instance is live, the second is not");
    auto state = b.snapshot();
    state.name = "A very long preset name that has to fit in the header box";
    state.namFile = "/Users/someone/Documents/LoopMind/Models/Some Very Long Capture Name Of A Real Amp V2 DI.nam";
    b.applyState (state);
    for (const auto cc : { 28, 31, 25 })
    {
        juce::AudioBuffer<float> buffer (2, 256);
        buffer.clear();
        auto midi = press (cc);
        b.processBlock (buffer, midi);
    }
    // b's host MIDI made it live; take it back so the snapshot shows a standby instance
    a.makeLive();
    (void) phase;
    (void) finite;
    snapshot (a, dir.getChildFile (live));
    snapshot (b, dir.getChildFile (standby));
    check (a.isLive() && ! b.isLive(), "live moves back with the Live button");
    b.makeLive();
    check (b.isLive() && ! a.isLive(), "clicking Live moves it");
}
} // namespace

int main (int argc, char* argv[])
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::StringArray paths;
    juce::File pngDir;
    for (int i = 1; i < argc; ++i)
    {
        const juce::String arg (argv[i]);
        if (arg == "--png-dir" && i + 1 < argc)
            pngDir = juce::File (argv[++i]);
        else
            paths.add (arg);
    }
    if (paths.isEmpty() && pngDir == juce::File())
    {
        std::cerr << "usage: PedalboardHostCheck <plugin> [...] [--png-dir dir]" << std::endl;
        return 2;
    }
    if (pngDir != juce::File())
        pngDir.createDirectory();

    juce::AudioPluginFormatManager formats;
   #if JUCE_PLUGINHOST_VST3
    formats.addFormat (std::make_unique<juce::VST3PluginFormat>());
   #endif
   #if JUCE_PLUGINHOST_AU && JUCE_MAC
    formats.addFormat (std::make_unique<juce::AudioUnitPluginFormat>());
   #endif

    if (pngDir != juce::File())
        snapshots (pngDir);

    for (const auto& path : paths)
    {
        const auto file = juce::File (path);
        std::cout << "== " << path << std::endl;
        juce::String error;
        auto a = load (formats, file, error);
        check (a != nullptr, "loads (" + error + ")");
        if (a == nullptr)
            continue;
        auto b = load (formats, file, error);
        check (b != nullptr, "a second instance loads");
        if (b == nullptr)
            continue;

        check (a->getName() == "LoopMind Pedalboard", "named " + a->getName());
        check (a->acceptsMidi() && ! a->producesMidi(), "takes MIDI, makes none");
        for (auto* p : { a.get(), b.get() })
        {
            p->setPlayConfigDetails (2, 2, 48000.0, 256);
            p->prepareToPlay (48000.0, 256);
        }
        check (a->getTotalNumInputChannels() == 2 && a->getTotalNumOutputChannels() == 2, "stereo in / stereo out");

        double phase = 0.0;
        bool finite = true;
        for (int i = 0; i < 4; ++i)
            renderBlock (*a, {}, phase, finite);
        const auto dry = renderBlock (*a, {}, phase, finite);
        check (finite && dry > 0.0f, "renders audio (peak " + juce::String (dry, 3) + ")");

        // the LoopMind profile's DELAY (CC 26) and the pedal (CC 34) from the host
        renderBlock (*a, press (26), phase, finite);
        juce::MidiBuffer pedal;
        pedal.addEvent (juce::MidiMessage::controllerEvent (1, 35, 100), 0);
        renderBlock (*a, pedal, phase, finite);
        check (finite, "switches and the pedal from host MIDI render finite audio");

        // state round trip, and the live handoff between the two instances
        juce::MemoryBlock state;
        a->getStateInformation (state);
        check (state.getSize() > 100, "state saved (" + juce::String ((int) state.getSize()) + " bytes)");
        juce::MemoryBlock again;
        b->setStateInformation (state.getData(), (int) state.getSize());
        b->getStateInformation (again);
        check (again == state, "state restored into another instance is identical");

        renderBlock (*b, press (28), phase, finite);   // A switch from b's track: b is played
        pump (50);
        a.reset();
        b.reset();
    }
    std::cout << (failures == 0 ? "ALL PASS" : "FAILURES: " + juce::String (failures)) << std::endl;
    return failures == 0 ? 0 : 1;
}
