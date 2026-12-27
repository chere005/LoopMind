// Built-in instruments, keyboard routing (pads, faders, notes vs the FBV), instrument tracks.

#include "TestRig.h"
#include "AllocGuard.h"
#include "instruments/Instrument.h"
#include "instruments/ConcertGrand.h"
#include "instruments/KeyboardHub.h"
#include "midi/MidiDevices.h"
#include "model/InstrumentTracks.h"

#include <juce_core/juce_core.h>
#include <chrono>
#include <cmath>
#include <iostream>

namespace
{
using namespace lmtest;
const juce::String kCategory = "Instruments";
constexpr double kRate = 48000.0;

struct Player
{
    explicit Player (int preset, int block = 512) : instrument (createInstrument (preset)), blockSize (block)
    {
        instrument->prepare (kRate, 512);
        left.assign (8192, 0.0f);
        right.assign (8192, 0.0f);
    }
    void midi (uint8_t a, uint8_t b, uint8_t c) { const uint8_t m[3] { a, b, c }; instrument->handleMidi (m, 3); }
    void on (int note, int vel = 100) { midi (0x90, (uint8_t) note, (uint8_t) vel); }
    void off (int note) { midi (0x80, (uint8_t) note, 0); }
    void pedal (bool down) { midi (0xb0, 64, down ? 127 : 0); }
    /** Renders `samples`; returns the RMS of the last `tail` samples (stereo), checks finite / bounded. */
    float render (int samples, int tail = 0)
    {
        double sum = 0.0;
        int counted = 0;
        for (int done = 0; done < samples;)
        {
            const auto n = std::min (blockSize, samples - done);
            float* ch[] { left.data(), right.data() };
            instrument->process (ch, 2, n);
            for (int i = 0; i < n; ++i)
            {
                finite = finite && std::isfinite (left[(size_t) i]) && std::isfinite (right[(size_t) i]);
                peak = std::max ({ peak, std::abs (left[(size_t) i]), std::abs (right[(size_t) i]) });
                if (done + i >= samples - (tail > 0 ? tail : samples))
                {
                    sum += (double) left[(size_t) i] * left[(size_t) i] + (double) right[(size_t) i] * right[(size_t) i];
                    counted += 2;
                }
            }
            done += n;
        }
        return counted > 0 ? (float) std::sqrt (sum / counted) : 0.0f;
    }

    std::unique_ptr<Instrument> instrument;
    int blockSize;
    std::vector<float> left, right;
    bool finite = true;
    float peak = 0.0f;
};

int presetIndex (const char* id) { return InstrumentPresets::indexOf (id); }

//==============================================================================
class InstrumentSoundsTest : public juce::UnitTest
{
public:
    InstrumentSoundsTest() : juce::UnitTest ("InstrumentSounds", kCategory) {}

    void runTest() override
    {
        beginTest ("every preset: non-silent, finite and bounded over all notes and velocities");
        for (int p = 0; p < InstrumentPresets::count(); ++p)
        {
            const auto& info = InstrumentPresets::get (p);
            Player player (p);
            bool allAudible = true, allFinite = true;
            float worstPeak = 0.0f;
            juce::String quiet;
            for (int note = 0; note < 128; ++note)
                for (int vel : { 1, 100, 127 })
                {
                    player.instrument->panic();
                    player.on (note, vel);
                    auto rms = player.render (1024);
                    if (rms < 1.0e-4f)
                        rms = player.render (12000, 2400);   // slow attacks (pads, strings)
                    player.off (note);
                    player.render (512);
                    const bool playable = note >= 21 && note <= 108 && vel >= 100;
                    if (playable && rms < 1.0e-4f)
                    {
                        allAudible = false;
                        quiet << note << "/" << vel << " ";
                    }
                    allFinite = allFinite && player.finite;
                    worstPeak = std::max (worstPeak, player.peak);
                }
            expect (allAudible, juce::String (info.name) + " silent at " + quiet);
            expect (allFinite, juce::String (info.name) + " produced NaN / Inf");
            expect (worstPeak <= 0.941f, juce::String (info.name) + " peak " + juce::String (worstPeak));
        }

        beginTest ("Concert Grand has a sustained body, responds to touch and leaves peak headroom");
        {
            const auto grand = InstrumentPresets::defaultIndex();
            expectEquals (grand, presetIndex ("grand"));
            for (int key : { 36, 60, 84 })
            {
                Player soft (grand), loud (grand);
                soft.on (key, 48);
                loud.on (key, 100);
                const auto attack = loud.render (4800);
                const auto quiet = soft.render (4800);
                expect (attack > quiet * 1.6f && quiet > 0.005f);
                const auto after = loud.render (19200, 4800);  // 400 to 500 ms
                expect (after > attack * 0.08f && after < attack);
            }
        }

        beginTest ("the packaged stereo grand sustains through the first second and closes its dampers");
        {
            expect (ConcertGrand::create() != nullptr, "missing or invalid ConcertGrand.zip");
            for (const double rate : { 44100.0, 48000.0, 96000.0 })
            {
                Player piano (presetIndex ("grand"), 127);
                piano.instrument->prepare (rate, 512);
                piano.instrument->setMacro (4, 0.0f);
                piano.instrument->setMacro (2, 0.0f);
                piano.on (48, 100);
                piano.pedal (true);
                piano.off (48);
                expect (ConcertGrand::waitForTails());
                const auto before = piano.render ((int) rate, 1200);
                const auto after = piano.render ((int) (rate / 2), 2400);
                expect (before > 0.001f && after > 0.001f && piano.finite);
                expect (piano.left != piano.right);
                piano.pedal (false);
                expectLessThan (piano.render ((int) (rate * 2), 2400), 0.0001f);
                expectEquals (piano.instrument->activeVoices(), 0);
            }
        }

        beginTest ("a pedalled run keeps its bass and plays without callback allocation");
        {
            Player piano (presetIndex ("grand"));
            const auto before = allocguard::count();
            {
                allocguard::Scope guard;
                piano.pedal (true);
                for (int note = 40; note < 64; ++note)
                {
                    piano.on (note, 80);
                    piano.render (128);
                    piano.off (note);
                }
            }
            expectEquals (allocguard::count() - before, 0LL);
            expectEquals (piano.instrument->activeVoices(), 24);
            expect (ConcertGrand::waitForTails());
            expect (piano.render (72000, 4800) > 0.001f);
            piano.pedal (false);
            piano.render (144000);
            expectEquals (piano.instrument->activeVoices(), 0);
        }

        beginTest ("pitched pads hold their own alongside the kits");
        {
            for (const auto* id : { "pads-bass", "pads-stabs" })
            {
                Player pad (presetIndex (id));
                pad.on (36, 85);
                expectGreaterThan (pad.render (9600), 0.045f, juce::String (id));
            }
        }

        beginTest ("abuse: chords, extreme bend / mod / macros stay finite and bounded");
        for (int p = 0; p < InstrumentPresets::count(); ++p)
        {
            Player player (p, 37);
            for (int m = 0; m < kInstrumentMacros; ++m)
                player.instrument->setMacro (m, m % 2 == 0 ? 1.0f : 0.0f);
            player.midi (0xe0, 0, 127);
            player.midi (0xb0, 1, 127);
            for (int note = 20; note < 110; note += 3)
                player.on (note, 127);
            player.render (4800);
            player.midi (0xe0, 0, 0);
            player.render (4800);
            for (int m = 0; m < kInstrumentMacros; ++m)
                player.instrument->setMacro (m, m % 2 == 0 ? 0.0f : 1.0f);
            player.render (4800);
            expect (player.finite, InstrumentPresets::get (p).name);
            expect (player.peak <= 1.0001f, InstrumentPresets::get (p).name);
        }
    }
};

//==============================================================================
class InstrumentVoicesTest : public juce::UnitTest
{
public:
    InstrumentVoicesTest() : juce::UnitTest ("InstrumentVoices", kCategory) {}

    void runTest() override
    {
        beginTest ("sustain pedal holds released notes; pedal up lets them go");
        for (int p = 0; p < InstrumentPresets::count(); ++p)
        {
            const auto& info = InstrumentPresets::get (p);
            if (info.engine == InstrumentEngine::Pads)
                continue;   // one-shot drums
            Player held (p), free (p);
            for (auto* pl : { &held, &free })
            {
                pl->on (60);
                pl->render (2400);
            }
            held.pedal (true);
            held.off (60);
            free.off (60);
            const auto heldRms = held.render (24000, 2400);
            const auto freeRms = free.render (24000, 2400);
            // (plucked / struck sounds decay on their own; the pedal still keeps them longer)
            expectGreaterThan (heldRms, freeRms * 1.15f + 1.0e-6f, juce::String (info.name) + " pedal");
            expect (held.instrument->activeVoices() == 1, juce::String (info.name) + " voice held");
            held.pedal (false);
            held.render (192000);
            expectEquals (held.instrument->activeVoices(), 0, juce::String (info.name) + " released after pedal up");
        }

        beginTest ("voice stealing at the limit");
        {
            Player piano (presetIndex ("grand"));
            for (int note = 40; note < 60; ++note)
            {
                piano.on (note);
                piano.render (64);
            }
            expectEquals (piano.instrument->activeVoices(), kInstrumentVoiceLimit);
            piano.render (4800);
            expectEquals (piano.instrument->activeVoices(), kInstrumentVoiceLimit);
            expect (piano.finite && piano.peak <= 1.0001f);
        }

        beginTest ("mono ladder synth: last-note priority, legato");
        {
            Player lead (presetIndex ("ladder-lead"));
            lead.on (60);
            lead.render (2400);
            lead.on (67);
            lead.render (2400);
            expectEquals (lead.instrument->activeVoices(), 1);
            lead.off (67);   // back to the held 60
            const auto stillPlaying = lead.render (4800, 2400);
            expectGreaterThan (stillPlaying, 1.0e-3f);
            lead.off (60);
            lead.render (48000);
            expectEquals (lead.instrument->activeVoices(), 0);
        }

        beginTest ("ladder self-oscillates at full resonance and stays bounded");
        {
            Player lead (presetIndex ("ladder-lead"));
            lead.instrument->setMacro (1, 1.0f);
            lead.instrument->setMacro (4, 1.0f);
            lead.on (48, 127);
            lead.render (48000);
            expect (lead.finite && lead.peak <= 1.0001f);
        }

        beginTest ("pads: bank switch keeps the instrument, closed hat chokes the open hat");
        {
            Player pads (presetIndex ("pads-analog"));
            expect (pads.instrument->isPads());
            expect (pads.instrument->selectVariant (presetIndex ("pads-electro")));
            expectEquals (pads.instrument->getPresetIndex(), presetIndex ("pads-electro"));
            expect (! pads.instrument->selectVariant (presetIndex ("grand")));
            pads.on (kPadNoteBase + 3);   // open hat
            pads.render (480);
            pads.on (kPadNoteBase + 2);   // closed hat
            pads.render (14400);
            expectEquals (pads.instrument->activeVoices(), 0, "both hats short: open choked, closed done");
            expect (juce::String (padSoundName (presetIndex ("pads-analog"), 0)) == "Kick");
        }

        beginTest ("Drums + Heavy Bass: bank A drums, bank B a mono pentatonic bass from E1, no allocation");
        {
            const auto id = presetIndex ("pads-drums-bass");
            expect (id >= 0);
            expectEquals (InstrumentPresets::defaultPadsIndex(), id);
            expect (InstrumentPresets::get (id).engine == InstrumentEngine::Pads);
            expect (juce::String (InstrumentPresets::get (id).macroNames[1]) == "Bass cutoff");
            expect (juce::String (padSoundName (id, 0)) == "Kick" && juce::String (padSoundName (id, 1)) == "Snare");
            expect (juce::String (padBankName (id, 0)) == "Drums" && juce::String (padBankName (id, 1)) == "Bass");
            expect (juce::String (padBankName (presetIndex ("pads-analog"), 1)).isEmpty());

            static constexpr const char* names[8] { "E1", "G1", "A1", "B1", "D2", "E2", "G2", "A2" };
            static constexpr double hz[8] { 41.203, 49.0, 55.0, 61.735, 73.416, 82.407, 98.0, 110.0 };
            for (int pad = 0; pad < 16; ++pad)
            {
                Player p (id, 8192);
                {
                    allocguard::Scope guard;
                    p.on (kPadNoteBase + pad, 110);
                }
                const auto rms = p.render (24000, pad < 8 ? 0 : 12000);   // drums: the whole hit, they are short
                expectGreaterThan (rms, 1.0e-3f, "pad " + juce::String (pad + 1) + " is silent");
                expect (p.finite && p.peak <= 1.0001f, "pad " + juce::String (pad + 1));
                if (pad >= 8)
                {
                    expect (juce::String (padSoundName (id, pad)) == names[pad - 8]);
                    // the played pitch: the shortest autocorrelation peak of the held bass
                    const auto& x = p.left;
                    const int from = 500, len = 3000;
                    double best = 0.0;
                    std::vector<double> ac (1300, 0.0);
                    for (int lag = 300; lag < 1300; ++lag)
                    {
                        double sum = 0.0;
                        for (int i = 0; i < len; ++i)
                            sum += (double) x[(size_t) (from + i)] * x[(size_t) (from + i + lag)];
                        ac[(size_t) lag] = sum;
                        best = std::max (best, sum);
                    }
                    int found = 0;
                    for (int lag = 301; lag < 1299 && found == 0; ++lag)
                        if (ac[(size_t) lag] >= 0.9 * best && ac[(size_t) lag] >= ac[(size_t) lag - 1] && ac[(size_t) lag] >= ac[(size_t) lag + 1])
                            found = lag;
                    // (the player's last block is 8192 samples: render() keeps its final block in left)
                    expectGreaterThan (found, 0);
                    const auto estimated = found > 0 ? kRate / found : 0.0;
                    expectWithinAbsoluteError (estimated, hz[pad - 8], hz[pad - 8] * 0.05, "bass pad " + juce::String (pad - 8));
                }
            }
            // velocity sensitive, both banks
            for (int pad : { 0, 9 })
            {
                Player soft (id), loud (id);
                soft.on (kPadNoteBase + pad, 25);
                loud.on (kPadNoteBase + pad, 127);
                expectGreaterThan (loud.render (6000, 4000), soft.render (6000, 4000) * 1.3f, "velocity pad " + juce::String (pad + 1));
            }
            // mono: a second bass pad takes over the same voice (glide), a drum plays alongside
            Player mono (id);
            mono.on (kPadNoteBase + 8);
            mono.render (2400);
            mono.on (kPadNoteBase + 10);
            mono.on (kPadNoteBase + 1);
            mono.render (600);
            expectEquals (mono.instrument->activeVoices(), 2, "one bass voice + one drum");
            mono.off (kPadNoteBase + 8);   // the first bass pad's release: the bass keeps playing
            expectGreaterThan (mono.render (4800, 2400), 1.0e-3f);
            // the render path allocates nothing
            Player rt (id);
            const auto before = allocguard::count();
            {
                allocguard::Scope guard;
                for (int pad = 0; pad < 16; ++pad)
                    rt.on (kPadNoteBase + pad, 100);
                for (int i = 0; i < 40; ++i)
                {
                    float* ch[] { rt.left.data(), rt.right.data() };
                    rt.instrument->process (ch, 2, 512);
                }
            }
            expectEquals (allocguard::count() - before, 0LL, "drums + bass render allocates");
        }
    }
};

//==============================================================================
struct FakeHost final : KeyboardHost
{
    int numTracks() const noexcept override { return tracks; }
    int selectedTrack() const noexcept override { return selected; }
    Instrument* instrument (int t) const noexcept override { return instruments[(size_t) t].get(); }
    uint32_t trackMidiInput (int t) const noexcept override { return midiIn[(size_t) t]; }
    float getValue (KeyTarget, int param) const noexcept override { return values[(size_t) param]; }
    void setValue (KeyTarget, int param, float v) noexcept override { values[(size_t) param] = v; ++writes; }
    void action (Action a) noexcept override { actions.push_back (a); }
    bool requestPadsTrack() noexcept override
    {
        ++padsRequests;
        return tracks < kMaxTracks;
    }
    void boardMidi (const uint8_t*, int) noexcept override { ++boardMessages; }

    int tracks = 3, selected = 0;
    std::array<std::unique_ptr<Instrument>, kMaxTracks> instruments;
    std::array<uint32_t, kMaxTracks> midiIn {};
    std::array<float, kMaxTracks> values {};
    std::vector<Action> actions;
    int writes = 0, boardMessages = 0, padsRequests = 0;
};

class KeyboardRoutingTest : public juce::UnitTest
{
public:
    KeyboardRoutingTest() : juce::UnitTest ("KeyboardRouting", kCategory) {}

    static void send (KeyboardHub& hub, KeyboardHost& host, uint32_t device, uint8_t a, uint8_t b, uint8_t c)
    {
        const uint8_t m[3] { a, b, c };
        hub.handle (host, device, m, 3);
    }

    void runTest() override
    {
        beginTest ("controller notes keep their arrival times instead of bunching at the start of a buffer");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("ep-tine"));
            host.instruments[0]->prepare (kRate, 512);
            const uint8_t first[] { 0x90, 60, 100 }, second[] { 0x90, 64, 100 };
            hub.push (5, first, 3, 1, 10000 - 2 * (256 - 17));
            hub.push (5, second, 3, 1, 10000 - 2 * (256 - 201));
            hub.beginBlock (host, 10000, 0.5, 256, 256);
            expectEquals (hub.dispatchThrough (host, 0), 17);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            expectEquals (hub.dispatchThrough (host, 17), 201);
            expectEquals (host.instruments[0]->activeVoices(), 1);
            expectEquals (hub.dispatchThrough (host, 201), 256);
            expectEquals (host.instruments[0]->activeVoices(), 2);
        }

        beginTest ("notes a driver delivers together keep the spacing of their own time stamps; no or a bad stamp: the arrival; never out of order");
        {
            const auto tickRate = (double) juce::Time::getHighResolutionTicksPerSecond();
            const double nowMs = 5.0e6;       // Time::getMillisecondCounterHiRes() at the callback
            const int64_t nowTicks = 7'000'000'000;
            const auto framesPerTick = kRate / tickRate;
            constexpr int buffer = 1024;      // a 1024-frame device buffer: 21.3 ms
            // where in the next block each queued note plays (its frame), dispatching as the engine does
            const auto positions = [&] (KeyboardHub& hub, FakeHost& host)
            {
                std::vector<int> at;
                hub.beginBlock (host, nowTicks, framesPerTick, buffer, buffer);
                int offset = 0, voices = 0;
                while (offset < buffer)
                {
                    const auto next = hub.dispatchThrough (host, offset);
                    for (int v = host.instruments[0]->activeVoices(); voices < v; ++voices)
                        at.push_back (offset);
                    offset = next;
                }
                for (int v = host.instruments[0]->activeVoices(); voices < v; ++voices)
                    at.push_back (offset);
                return at;
            };
            const auto makeHost = [] (FakeHost& host)
            {
                host.instruments[0] = createInstrument (presetIndex ("ep-tine"));
                host.instruments[0]->prepare (kRate, 2048);
            };
            const uint8_t c[] { 0x90, 60, 100 }, e[] { 0x90, 64, 100 }, g[] { 0x90, 67, 100 };

            // three notes played 10 ms, 6 ms and 1 ms ago, delivered in one callback (one arrival time)
            {
                KeyboardHub hub;
                FakeHost host;
                makeHost (host);
                hub.pushStamped (5, c, 3, 1, (nowMs - 10.0) * 0.001, nowMs, nowTicks);
                hub.pushStamped (5, e, 3, 1, (nowMs - 6.0) * 0.001, nowMs, nowTicks);
                hub.pushStamped (5, g, 3, 1, (nowMs - 1.0) * 0.001, nowMs, nowTicks);
                const auto at = positions (hub, host);
                expectEquals ((int) at.size(), 3);
                if (at.size() == 3)
                {
                    expectWithinAbsoluteError (at[0], buffer - 480, 1);   // 10 ms at 48 kHz before the block's end
                    expectWithinAbsoluteError (at[1] - at[0], 192, 1);    // 4 ms apart, as played
                    expectWithinAbsoluteError (at[2] - at[1], 240, 1);    // 5 ms
                }
            }
            // no stamp, a stamp from another clock (5 s old, 50 ms ahead): the arrival (the block's end)
            for (const auto stampMs : { 0.0, nowMs - 5000.0, nowMs + 50.0 })
            {
                KeyboardHub hub;
                FakeHost host;
                makeHost (host);
                hub.pushStamped (5, c, 3, 1, stampMs * 0.001, nowMs, nowTicks);
                const auto at = positions (hub, host);
                expectEquals ((int) at.size(), 1);
                if (! at.empty())
                    expectEquals (at[0], buffer - 1, juce::String (stampMs));
            }
            // a note stamped before the one queued ahead of it is not placed before it
            {
                KeyboardHub hub;
                FakeHost host;
                makeHost (host);
                hub.pushStamped (5, c, 3, 1, (nowMs - 3.0) * 0.001, nowMs, nowTicks);
                hub.pushStamped (5, e, 3, 1, (nowMs - 8.0) * 0.001, nowMs, nowTicks);
                const auto at = positions (hub, host);
                expectEquals ((int) at.size(), 2);
                if (at.size() == 2)
                {
                    expectWithinAbsoluteError (at[0], buffer - 144, 1);
                    expectEquals (at[1], at[0]);
                }
            }
            // the router hands the hub the message's own stamp
            const auto router = juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("src/midi/MidiInputRouter.cpp").loadFileAsString();
            expect (router.contains ("m.getTimeStamp());"));
        }

        beginTest ("notes follow the focus track; note-off reaches the note-on's track");
        {
            KeyboardHub hub;
            FakeHost host;
            host.actions.reserve (16);
            for (int t = 0; t < 2; ++t)
            {
                host.instruments[(size_t) t] = createInstrument (presetIndex ("grand"));
                host.instruments[(size_t) t]->prepare (kRate, 512);
            }
            hub.process (host);
            send (hub, host, 5, 0x90, 60, 100);
            expectEquals (host.instruments[0]->activeVoices(), 1);
            host.selected = 1;   // switch tracks with the key held
            hub.process (host);
            send (hub, host, 5, 0x90, 64, 100);
            expectEquals (host.instruments[1]->activeVoices(), 1);
            send (hub, host, 5, 0x80, 60, 0);
            float l[64], r[64];
            float* ch[] { l, r };
            for (int i = 0; i < 2000; ++i)
                host.instruments[0]->process (ch, 2, 64);
            expectEquals (host.instruments[0]->activeVoices(), 0, "the old track got its note-off");
            host.selected = 2;   // an audio track: the keyboard keeps playing track 1
            hub.process (host);
            expectEquals (hub.getFocusTrack(), 1);
        }

        beginTest ("a track set to a device always gets that device; other keyboards follow focus");
        {
            KeyboardHub hub;
            FakeHost host;
            for (int t = 0; t < 2; ++t)
            {
                host.instruments[(size_t) t] = createInstrument (presetIndex ("ep-tine"));
                host.instruments[(size_t) t]->prepare (kRate, 512);
            }
            host.midiIn[1] = 77;
            hub.process (host);
            send (hub, host, 77, 0x90, 60, 100);
            expectEquals (host.instruments[1]->activeVoices(), 1);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            send (hub, host, 12, 0x90, 62, 100);
            expectEquals (host.instruments[0]->activeVoices(), 1);
        }

        beginTest ("pads play the pads track; bank switching from a button and program change");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[1] = createInstrument (presetIndex ("pads-analog"));
            for (int t = 0; t < 2; ++t)
                host.instruments[(size_t) t]->prepare (kRate, 512);
            hub.attachDevice (5, KeyboardLayouts::kMiniLab37);   // pads on channel 10
            hub.process (host);
            send (hub, host, 5, 0x99, 36, 120);   // pad 1 on channel 10
            expectEquals (host.instruments[1]->activeVoices(), 1);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            expectEquals ((int) hub.getPadHits (0), 1);
            send (hub, host, 5, 0x90, 36, 120);   // the same note on channel 1 is a key
            expectEquals (host.instruments[0]->activeVoices(), 1);

            send (hub, host, 5, 0xb0, 112, 65);   // Shift + main encoder: next pad bank
            expectEquals (host.instruments[1]->getPresetIndex(), presetIndex ("pads-acoustic"));
            const uint8_t pc[2] { 0xc9, 3 };
            hub.handle (host, 5, pc, 2);
            expectEquals (host.instruments[1]->getPresetIndex(), presetIndex ("pads-bass"));
            expectEquals (host.boardMessages, 0);
        }

        beginTest ("a pad hit with no pads track asks for one and never plays the keys' instrument");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (5, KeyboardLayouts::kMiniLab37);
            hub.process (host);
            send (hub, host, 5, 0x99, 36, 120);
            send (hub, host, 5, 0x89, 36, 0);
            expectEquals (host.padsRequests, 1);
            expectEquals (host.instruments[0]->activeVoices(), 0, "the keys' instrument stays silent");
            expectEquals ((int) hub.getPadHits (0), 1);
            send (hub, host, 5, 0x99, 44, 120);   // before the track exists: swallowed, no second request
            expectEquals (host.padsRequests, 1);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            // the message thread made the track: the next hit plays it (the first hit is not replayed)
            host.instruments[1] = createInstrument (InstrumentPresets::defaultPadsIndex());
            host.instruments[1]->prepare (kRate, 512);
            hub.process (host);
            expect (! hub.isPadsTrackRequestPending());
            send (hub, host, 5, 0x99, 44, 120);
            expectEquals (host.instruments[1]->activeVoices(), 1);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            expectEquals (host.padsRequests, 1);
            expectEquals (hub.getFocusTrack(), 0, "the pads track is never the keys' focus");
            // a refused request (the app could not make the track) allows asking again
            host.instruments[1].reset();
            hub.process (host);
            send (hub, host, 5, 0x99, 37, 120);
            expectEquals (host.padsRequests, 2);
            hub.padsTrackRequestDone();
            send (hub, host, 5, 0x99, 38, 120);
            expectEquals (host.padsRequests, 3);
        }

        beginTest ("every track in use: the pads fall back to the keys' instrument");
        {
            KeyboardHub hub;
            FakeHost host;
            host.tracks = kMaxTracks;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (5, KeyboardLayouts::kMiniLab37);
            hub.process (host);
            send (hub, host, 5, 0x99, 36, 120);
            expectEquals (host.padsRequests, 1);
            expectEquals (host.instruments[0]->activeVoices(), 1);
        }

        beginTest ("old projects: pads presets keep their ids and sounds; the new one is found by id");
        {
            for (const char* id : { "pads-analog", "pads-acoustic", "pads-electro", "pads-bass", "pads-stabs", "pads-drums-bass" })
                expect (presetIndex (id) >= 0, id);
            expectEquals (InstrumentPresets::get (presetIndex ("pads-bass")).variant, 3);
            expect (juce::String (padSoundName (presetIndex ("pads-bass"), 0)) == "C");
        }

        beginTest ("pad learn takes the next distinct notes in order");
        {
            KeyboardHub hub;
            FakeHost host;
            hub.beginPadLearn (4);
            for (int n : { 60, 60, 62, 64, 65 })
                send (hub, host, 5, 0x92, (uint8_t) n, 100);
            expect (! hub.isPadLearning());
            expectEquals (hub.getPadChannel(), 3);
            expectEquals (hub.padForNote (3, 62), 1);
            expectEquals (hub.padForNote (3, 65), 3);
            expectEquals (hub.padForNote (10, 36), -1);
        }

        beginTest ("faders: soft takeover never jumps the value");
        {
            KeyboardHub hub;
            FakeHost host;
            host.values[0] = 0.5f;               // track 1 at unity (fader middle)
            send (hub, host, 5, 0xb0, 20, 127);   // F1 far above: ignored
            expectEquals (host.writes, 0);
            send (hub, host, 5, 0xb0, 20, 72);
            expectEquals (host.writes, 0);
            send (hub, host, 5, 0xb0, 20, 60);    // crossed the current value: picked up
            expectEquals (host.writes, 1);
            send (hub, host, 5, 0xb0, 20, 100);
            expectWithinAbsoluteError (host.values[0], 100.0f / 127.0f, 1.0e-6f);
            host.values[0] = 0.1f;               // moved with the mouse: pickup lost
            send (hub, host, 5, 0xb0, 20, 110);
            expectWithinAbsoluteError (host.values[0], 0.1f, 1.0e-6f);
        }

        beginTest ("control learn rebinds; transport buttons fire actions; unknown CCs go to learned board mappings only");
        {
            KeyboardHub hub;
            FakeHost host;
            hub.beginControlLearn (KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find ("Play"));   // Play
            send (hub, host, 5, 0xb0, 41, 127);
            expectEquals (hub.getControlLearn(), -1);
            send (hub, host, 5, 0xb0, 41, 127);
            expect (host.actions.size() == 1 && host.actions[0] == Action::PlayStopAll);
            send (hub, host, 5, 0xb0, 102, 127);  // a CC no Oxygen control uses
            expectEquals (host.boardMessages, 1); // offered to learned mappings only (the engine checks)
            const auto saved = hub.toVar();
            KeyboardHub restored;
            restored.fromVar (saved);
            expect (restored.getControl (KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find ("Play")).binding.number == 41);
        }

        beginTest ("layouts: chosen from the MIDI port name");
        {
            using namespace KeyboardLayouts;
            expectEquals (forDeviceName ("Oxygen 49"), kOxygen49);
            expectEquals (forDeviceName ("Oxygen 49 MKIV"), kOxygen49);
            expectEquals (forDeviceName ("Minilab37 MIDI"), kMiniLab37);
            expectEquals (forDeviceName ("MIDIIN2 (Minilab37 MIDI)"), kMiniLab37);
            expectEquals (forDeviceName ("Arturia MiniLab 37"), kMiniLab37);
            expectEquals (forDeviceName ("Some USB Keyboard"), kGeneric);
            for (int i = 0; i < count(); ++i)
            {
                const auto& l = get (i);
                expect (l.numControls > 0 && l.numControls <= kMaxKeyControls);
                for (int c = 0; c < l.numControls; ++c)
                    for (int d = c + 1; d < l.numControls; ++d)
                    {
                        const auto& a = l.controls[(size_t) c].defaults.binding;
                        expect (a.type == KeyBinding::None || ! (a == l.controls[(size_t) d].defaults.binding),
                                juce::String (l.name) + ": two controls share a default binding");
                    }
            }
        }

        beginTest ("MiniLab 37 defaults: knobs play the macros, faders the track volumes, pads A/B, main encoder");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("ladder-bass"));
            host.instruments[1] = createInstrument (presetIndex ("pads-analog"));
            for (int t = 0; t < 2; ++t)
                host.instruments[(size_t) t]->prepare (kRate, 512);
            constexpr uint32_t minilab = 21;
            const auto p = hub.attachDevice (minilab, KeyboardLayouts::kMiniLab37);
            expectEquals (p, 0);
            expectEquals (hub.getLayout (p), KeyboardLayouts::kMiniLab37);
            hub.process (host);

            // K1 (CC74) is the instrument's first macro (Cutoff): soft takeover from its value
            auto* bass = host.instruments[0].get();
            const auto before = bass->getMacro (0);
            send (hub, host, minilab, 0xb0, 74, (uint8_t) std::lround (before * 127.0f));
            send (hub, host, minilab, 0xb0, 74, 127);
            expectWithinAbsoluteError (bass->getMacro (0), 1.0f, 1.0e-6f);
            // F1 (CC82) = track 1 volume
            host.values[0] = 0.5f;
            send (hub, host, minilab, 0xb0, 82, 64);
            send (hub, host, minilab, 0xb0, 82, 90);
            expectWithinAbsoluteError (host.values[0], 90.0f / 127.0f, 1.0e-6f);
            // pads: bank A note 36 = pad 1, bank B note 44 = pad 9, both on channel 10
            send (hub, host, minilab, 0x99, 36, 100);
            send (hub, host, minilab, 0x99, 44, 100);
            expectEquals ((int) hub.getPadHits (0, p), 1);
            expectEquals ((int) hub.getPadHits (8, p), 1);
            expectEquals (host.instruments[1]->activeVoices(), 2);
            expectEquals (bass->activeVoices(), 0);
            // main encoder (CC114, relative around 64): select track; Shift + turn: pad sounds
            send (hub, host, minilab, 0xb0, 114, 65);
            send (hub, host, minilab, 0xb0, 114, 63);
            expect (host.actions.size() == 2 && host.actions[0] == Action::NextTrack && host.actions[1] == Action::PrevTrack);
            send (hub, host, minilab, 0xb0, 112, 65);
            expectEquals (host.instruments[1]->getPresetIndex(), presetIndex ("pads-acoustic"));
            send (hub, host, minilab, 0xb0, 112, 62);
            expectEquals (host.instruments[1]->getPresetIndex(), presetIndex ("pads-analog"));
            // Shift + pad transport: Mackie notes on the DAW port (the old CC 107 guess is gone)
            const uint8_t play[3] { 0x90, 94, 127 };
            hub.handle (host, minilab, play, 3, 2, 0);
            expect (host.actions.size() == 3 && host.actions[2] == Action::PlayStopAll);
            expectEquals (host.boardMessages, 0);
        }

        beginTest ("two keyboards at once: each its own layout and learned map");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            constexpr uint32_t oxygen = 31, minilab = 32, stranger = 33;
            const auto po = hub.attachDevice (oxygen, KeyboardLayouts::kOxygen49);
            const auto pm = hub.attachDevice (minilab, KeyboardLayouts::kMiniLab37);
            expect (po != pm && po >= 0 && pm >= 0);
            expectEquals (hub.attachDevice (oxygen, KeyboardLayouts::kGeneric), po, "attaching again keeps the profile");
            expectEquals (hub.getLayout (po), KeyboardLayouts::kOxygen49);
            hub.process (host);
            // CC20 is the Oxygen's F1 but nothing on the MiniLab
            send (hub, host, minilab, 0xb0, 20, 127);
            expectEquals (host.boardMessages, 1);
            expect (host.actions.empty());
            // learn on the MiniLab does not touch the Oxygen
            const auto play = KeyboardLayouts::get (KeyboardLayouts::kMiniLab37).find ("Play");
            hub.beginControlLearn (play, pm);
            send (hub, host, oxygen, 0xb0, 50, 127);   // the other keyboard: not learned
            expectEquals (hub.getControlLearn (pm), play);
            send (hub, host, minilab, 0xb0, 50, 127);
            expectEquals (hub.getControlLearn (pm), -1);
            expectEquals ((int) hub.getControl (play, pm).binding.number, 50);
            expectEquals ((int) hub.getControl (KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find ("Play"), po).binding.number, 94);
            // a keyboard with no profile still plays notes, but its CCs are no controls
            hub.attachDevice (34, KeyboardLayouts::kGeneric);
            hub.attachDevice (35, KeyboardLayouts::kGeneric);
            send (hub, host, stranger, 0x90, 60, 100);
            expectEquals (host.instruments[0]->activeVoices(), 1);
            // a profile round-trips with its layout
            const auto saved = hub.toVar (pm);
            KeyboardHub other;
            other.fromVar (saved, 2);
            expectEquals (other.getLayout (2), KeyboardLayouts::kMiniLab37);
            expectEquals ((int) other.getControl (play, 2).binding.number, 50);
            other.setLayout (2, KeyboardLayouts::kOxygen49);
            expectEquals ((int) other.getControl (KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find ("F9"), 2).binding.number, 30);
        }

        beginTest ("engine: keyboard traffic never fires the board; the board never plays notes");
        {
            Rig r;
            r.engine->setTrackInstrument (1, createInstrument (presetIndex ("grand")));
            r.post (Command::Type::Select, 1, 0);
            r.block (64);
            // the FBV's A switch (CC28 ch1 = record track 1) sent from a keyboard does nothing
            uint8_t press[3] { 0xb0, 28, 127 }, release[3] { 0xb0, 28, 0 };
            r.engine->pushKeyboardMidi (9, press, 3);
            r.engine->pushKeyboardMidi (9, release, 3);
            r.run (4800);
            expect (r.state (0, 0) == ClipState::Empty);
            expect (! r.engine->transport().running.load());
            // notes on the board port never reach the instrument
            uint8_t note[3] { 0x90, 60, 100 };
            r.engine->pushMidi (note, 3);
            r.run (640);
            expectEquals (r.engine->getTrackInstrument (1)->activeVoices(), 0);
            // the same CC from the board records
            r.engine->pushMidi (press, 3);
            r.engine->pushMidi (release, 3);
            r.run (4800);
            expect (r.state (0, 0) != ClipState::Empty);
            // and a keyboard note plays
            r.engine->pushKeyboardMidi (9, note, 3);
            r.run (64);
            expectEquals (r.engine->getTrackInstrument (1)->activeVoices(), 1);
        }
    }
};

//==============================================================================
/** The measured M-Audio Oxygen 49 MKV map (Preset mode): faders / knobs by CC, fader
    buttons by (CC, value) sent twice per press, the Mackie transport on the DAW port
    (MIDIIN2) that never plays, channel 1 pads that start as keys, realtime messages dropped,
    and an old saved (MK IV guess) map giving way to the new defaults. */
class OxygenMkvMapTest : public juce::UnitTest
{
public:
    OxygenMkvMapTest() : juce::UnitTest ("OxygenMkvMap", kCategory) {}

    static constexpr uint32_t kOxygen = 49;

    static void send (KeyboardHub& hub, KeyboardHost& host, uint8_t a, uint8_t b, uint8_t c, int port = 1, uint32_t timeMs = 0)
    {
        const uint8_t m[3] { a, b, c };
        hub.handle (host, kOxygen, m, 3, port, timeMs);
    }
    static int control (const char* name) { return KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find (name); }

    void runTest() override
    {
        beginTest ("faders 1-9 and knobs 1-8 by CC");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("ladder-bass"));
            host.instruments[0]->prepare (kRate, 512);
            expectEquals (hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49), 0);
            hub.process (host);
            static constexpr int faderCC[9] { 20, 21, 22, 23, 25, 26, 27, 28, 30 };
            static constexpr int knobCC[8] { 31, 33, 34, 56, 41, 42, 43, 45 };
            static const char* faders[9] { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9" };
            static const char* knobs[8] { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" };
            for (int f = 0; f < 9; ++f)
            {
                send (hub, host, 0xb0, (uint8_t) faderCC[f], 0);
                expectEquals ((int) hub.getControlHits (control (faders[f])), 1, faders[f]);
            }
            for (int k = 0; k < 8; ++k)
            {
                send (hub, host, 0xb0, (uint8_t) knobCC[k], 0);
                expectEquals ((int) hub.getControlHits (control (knobs[k])), 1, knobs[k]);
            }
            // F3 = track 3 volume (soft takeover: picked up at 0, then follows)
            send (hub, host, 0xb0, 22, 90);
            expectWithinAbsoluteError (host.values[2], 90.0f / 127.0f, 1.0e-6f);
            expect (hub.getControl (control ("F9")).target == KeyTarget::MasterVolume);
            // K4 (CC56) = the instrument's 4th knob
            auto* bass = host.instruments[0].get();
            send (hub, host, 0xb0, 56, (uint8_t) std::lround (bass->getMacro (3) * 127.0f));
            send (hub, host, 0xb0, 56, 127);
            expectWithinAbsoluteError (bass->getMacro (3), 1.0f, 1.0e-6f);
            // pitch bend and mod wheel still play
            send (hub, host, 0xe0, 0, 100);
            expectEquals (hub.getPitchBend(), 100 << 7);
            send (hub, host, 0xb0, 1, 77);
            expectEquals (hub.getModWheel(), 77);
            expectEquals (host.boardMessages, 0);
            expect (host.actions.empty());
        }

        beginTest ("fader buttons: (CC, value), the doubled press / release message is one press");
        {
            KeyboardHub hub;
            FakeHost host;
            host.actions.reserve (32);
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            static constexpr int cc[9] { 15, 15, 15, 15, 15, 15, 15, 24, 24 };
            static constexpr int value[9] { 0, 14, 32, 39, 49, 62, 127, 0, 14 };
            uint32_t t = 1000;
            for (int b = 0; b < 9; ++b, t += 500)
            {
                send (hub, host, 0xb0, (uint8_t) cc[b], (uint8_t) value[b], 1, t);
                send (hub, host, 0xb0, (uint8_t) cc[b], (uint8_t) value[b], 1, t + 8);
            }
            expectEquals ((int) host.actions.size(), 9);
            for (int b = 0; b < 8; ++b)
                expect (host.actions[(size_t) b] == (Action) ((int) Action::CycleTrack1 + b), "button " + juce::String (b + 1));
            expect (host.actions[8] == Action::PlayStopAll);
            // a quick double tap is two presses (four messages)
            host.actions.clear();
            for (uint32_t m : { 0u, 6u, 120u, 126u })
                send (hub, host, 0xb0, 15, 32, 1, 20000 + m);
            expectEquals ((int) host.actions.size(), 2);
            // A slow tap is still one press, even outside the old 400 ms window.
            host.actions.clear();
            send (hub, host, 0xb0, 15, 39, 1, 30000);
            send (hub, host, 0xb0, 15, 39, 1, 30000 + KeyboardHub::kButtonPairMs + 100);
            expectEquals ((int) host.actions.size(), 1);
            // a CC 15 value no button sends is no button
            host.actions.clear();
            send (hub, host, 0xb0, 15, 5, 1, 40000);
            expect (host.actions.empty());
            expectEquals (host.boardMessages, 1);

            // learnable: the value is learned too, and the learning press does not fire
            hub.beginControlLearn (control ("B3"));
            send (hub, host, 0xb0, 16, 99, 1, 50000);
            send (hub, host, 0xb0, 16, 99, 1, 50005);
            expect (host.actions.empty());
            const auto learned = hub.getControl (control ("B3")).binding;
            expect (learned.type == KeyBinding::CC && learned.number == 16 && learned.value == 99);
            send (hub, host, 0xb0, 16, 99, 1, 51000);
            send (hub, host, 0xb0, 16, 99, 1, 51005);
            expect (host.actions.size() == 1 && host.actions[0] == Action::CycleTrack3);
            KeyboardHub restored;
            restored.fromVar (hub.toVar());
            expect (restored.getControl (control ("B3")).binding == learned);
            expect (restored.getControl (control ("Play")).binding == hub.getControl (control ("Play")).binding);
        }

        beginTest ("overlapping B8 and B1 holds undo independently at 600 ms and ignore their identical releases");
        for (auto mode : { PressMode::Mute, PressMode::Overdub })
        {
            Rig rig (1000, 4, 0, 8);
            rig.engine->setPressMode (PressMode::Overdub);
            rig.engine->keyboardHub().attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            rig.sizes = { 64, 13, 101 };
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            const uint8_t b8[] { 0xb0, 24, 0 };
            const uint8_t b1[] { 0xb0, 15, 0 };
            const auto edge = [&] { rig.engine->pushKeyboardMidi (kOxygen, b8, 3); };
            const auto other = [&] { rig.engine->pushKeyboardMidi (kOxygen, b1, 3); };
            const auto tap = [&] { edge(); edge(); other(); other(); rig.block (1); };
            // the loops are audio (a keyboard's own first press would record an instrument)
            const auto cycleBoth = [&] { rig.post (Command::Type::Cycle, 7, 0); rig.post (Command::Type::Cycle, 0, 0); rig.block (1); };
            cycleBoth();
            expect (rig.state (7, 0) == ClipState::Recording);
            rig.run (399);
            cycleBoth();
            rig.run (40);
            const auto first = rig.copyClip (7, 0);
            const auto firstB1 = rig.copyClip (0, 0);
            tap();
            rig.run (500);
            tap();
            rig.run (20);
            expectEquals (rig.slot (7, 0).layerCount.load(), 2);
            expectEquals (rig.slot (0, 0).layerCount.load(), 2);
            rig.engine->setPressMode (mode);
            edge();
            rig.run (100);
            other();
            rig.block (1);
            rig.post (Command::Type::Select, 1, 1);
            rig.run (498);
            expect (rig.copyClip (7, 0) != first);
            rig.block (1);
            expectEquals (rig.slot (7, 0).layerCount.load(), 1);
            expect (rig.copyClip (7, 0) == first);
            expect (! rig.engine->trackParams (7).mute.load());
            edge();
            rig.run (99);
            expect (rig.copyClip (0, 0) != firstB1);
            rig.block (1);
            expectEquals (rig.slot (0, 0).layerCount.load(), 1);
            expect (rig.copyClip (0, 0) == firstB1);
            expect (! rig.engine->trackParams (0).mute.load());
            other();
            rig.run (650);
            expect (rig.state (0, 0) == ClipState::Playing);
            expect (rig.state (7, 0) == ClipState::Playing && rig.state (7, 1) == ClipState::Empty);
            rig.post (Command::Type::Select, 7, 0);
            edge();
            rig.run (601);
            edge();
            rig.run (32);
            expect (rig.state (7, 0) == ClipState::Empty);
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("fader buttons through the engine, as the router feeds them: device-stamped press / release pairs record an audio track and a piano track");
        {
            // the app's setup: MUTE press mode, the default quantize, a 512-frame device buffer,
            // the Oxygen attached under its port's device id, track 8 a piano (instrument) track
            Rig rig (48000.0, 20.0, 0, 8);
            rig.sizes = { 512 };
            rig.engine->setPressMode (PressMode::Mute);
            ProjectInfo info;
            expect (InstrumentTracks::chooseSlot (*rig.engine, info, 7, presetIndex ("grand")));
            const auto id = midiDeviceId (MidiDevices::groupKey ("Oxygen 49 MKV"));
            rig.engine->keyboardHub().attachDevice (id, KeyboardLayouts::kOxygen49);
            rig.post (Command::Type::SetDeviceLatency, 0, 0, 512, 512.0, 512);
            rig.block (512);
            // one message as the Oxygen sends it (measured: B0 0F vv / B0 18 vv on the main port,
            // once on press and once on release ~80-160 ms later), stamped 2 ms before it arrives
            const auto send = [&] (uint8_t cc, uint8_t value)
            {
                const uint8_t m[] { 0xb0, cc, value };
                rig.engine->pushKeyboardMidi (id, m, 3, KeyboardLayouts::portNumber ("Oxygen 49 MKV"),
                                              juce::Time::getMillisecondCounterHiRes() * 0.001 - 0.002);
            };
            const auto tap = [&] (uint8_t cc, uint8_t value) { send (cc, value); rig.run (4608); send (cc, value); rig.run (4608); };

            tap (15, 0);                                       // B1: track 1 (audio) records
            expect (rig.state (0, 0) == ClipState::Recording);
            expectEquals (rig.engine->transport().selectedTrack.load(), 0);
            rig.run (96000);                                   // past the hold: still recording
            expect (rig.state (0, 0) == ClipState::Recording);
            tap (15, 0);                                       // B1 again: the loop closes and plays
            rig.run (48000);
            expect (rig.state (0, 0) == ClipState::Playing);
            expect (rig.length (0, 0) > 0);

            tap (24, 0);                                       // B8: track 8 (the piano) records
            rig.run (192000);                                  // armed to the loop's end, then recording
            expect (rig.state (7, 0) == ClipState::Recording);
            expectEquals (rig.engine->transport().selectedTrack.load(), 7);
            tap (24, 0);
            rig.run (192000);
            expect (rig.state (7, 0) == ClipState::Playing);
            expect (rig.state (0, 0) == ClipState::Playing);   // B8 never touched track 1
            expectEquals (rig.callbackAllocations, 0LL);
        }

        beginTest ("DAW port: Mackie transport notes, never an instrument; the editor port is ignored");
        {
            using namespace KeyboardLayouts;
            expectEquals (portNumber ("Oxygen 49 MKV"), 1);
            expectEquals (portNumber ("MIDIIN2 (Oxygen 49 MKV)"), 2);
            expectEquals (portNumber ("MIDIIN3 (Oxygen 49 MKV)"), 3);
            expectEquals (portNumber ("Minilab37 MIDI"), 1);
            expectEquals (portNumber ("MiniLab37 MIDI"), 1);
            expectEquals (portNumber ("MiniLab37 DAW"), 2);
            expectEquals (portNumber ("Minilab3 MCU/HUI"), 2);
            expectEquals (portNumber ("Minilab3 ALV"), 3);
            expectEquals (portNumber ("Minilab3 DIN THRU"), 3);
            expectEquals (forDeviceName ("MiniLab37 DAW"), kMiniLab37);
            expectEquals (forDeviceName ("Minilab3 MCU/HUI"), kMiniLab37);
            expect (midiDeviceId (MidiDevices::groupKey ("MiniLab37 DAW")) == midiDeviceId (MidiDevices::groupKey ("MiniLab37 MIDI"))
                    && midiDeviceId (MidiDevices::groupKey ("MIDIIN2 (MiniLab37 MIDI)")) == midiDeviceId (MidiDevices::groupKey ("MiniLab37 MIDI")),
                    "every MiniLab port is one keyboard");
            expectEquals (portNumber ("FBV Shortboard Mk II Port 3"), 3);
            expectEquals (forDeviceName ("Oxygen 49 MKV"), kOxygen49);
            expectEquals (forDeviceName ("MIDIIN2 (Oxygen 49 MKV)"), kOxygen49);
            expect (midiDeviceId (MidiDevices::groupKey ("MIDIIN2 (Oxygen 49 MKV)")) == midiDeviceId (MidiDevices::groupKey ("Oxygen 49 MKV")),
                    "the DAW port is the same keyboard, not a second one");

            KeyboardHub hub;
            FakeHost host;
            host.actions.reserve (16);
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kOxygen, kOxygen49);
            hub.process (host);
            const std::pair<int, Action> transport[] { { 93, Action::StopAll }, { 94, Action::PlayStopAll }, { 95, Action::Cycle } };
            for (const auto& [note, action] : transport)
            {
                send (hub, host, 0x90, (uint8_t) note, 127, 2);
                send (hub, host, 0x90, (uint8_t) note, 0, 2);   // release
                expect (! host.actions.empty() && host.actions.back() == action, "note " + juce::String (note));
            }
            expectEquals ((int) host.actions.size(), 3);
            send (hub, host, 0x90, 86, 127, 2);   // Loop: toggle Multitrack looping
            send (hub, host, 0x90, 86, 0, 2);
            expectEquals ((int) hub.getControlHits (control ("Loop")), 2);
            expectEquals ((int) host.actions.size(), 4);
            expect (host.actions.back() == Action::ToggleSongLoop);
            send (hub, host, 0x90, 60, 100, 2);   // any other note on the DAW port
            send (hub, host, 0xb0, 64, 127, 2);
            expectEquals (host.instruments[0]->activeVoices(), 0, "the DAW port never plays");
            expectEquals (host.boardMessages, 0);
            expectEquals ((int) hub.getNoteHits(), 0);
            // the editor port (MIDIIN3): ignored, even a fader CC or a note
            send (hub, host, 0xb0, 20, 64, 3);
            send (hub, host, 0x90, 62, 100, 3);
            expectEquals ((int) hub.getControlHits (control ("F1")), 0);
            expectEquals (host.instruments[0]->activeVoices(), 0);
            // the same note numbers on the main port are keys
            send (hub, host, 0x90, 94, 100, 1);
            expectEquals (host.instruments[0]->activeVoices(), 1);
            expectEquals ((int) host.actions.size(), 4);
            // a DAW-port control is learnable on that port
            hub.beginControlLearn (control ("Stop"));
            send (hub, host, 0x90, 91, 127, 2);
            const auto b = hub.getControl (control ("Stop")).binding;
            expect (b.type == KeyBinding::Note && b.number == 91 && b.port == KeyBinding::DawPort);
        }

        beginTest ("the Oxygen Loop button: an old assignment migrates once, a later choice is kept");
        {
            const auto& layout = KeyboardLayouts::get (KeyboardLayouts::kOxygen49);
            const auto loop = layout.find ("Loop");
            KeyboardHub hub;
            hub.attachDevice (1, KeyboardLayouts::kOxygen49);
            auto config = hub.getControl (loop);
            config.target = KeyTarget::PadBankNext;
            config.param = 0;
            hub.setControl (loop, config);

            // chosen in this version: it survives a reload
            KeyboardHub restored;
            restored.fromVar (hub.toVar());
            expect (restored.getControl (loop).target == KeyTarget::PadBankNext);

            // saved by 5.3.0 (no migration marker): becomes the loop toggle
            auto old = hub.toVar();
            old.getDynamicObject()->removeProperty ("loopToggle");
            KeyboardHub upgraded;
            upgraded.fromVar (old);
            expect (upgraded.getControl (loop).target == KeyTarget::Action
                    && upgraded.getControl (loop).param == (int) Action::ToggleSongLoop);
        }

        beginTest ("MiniLab 37: Mackie transport on the DAW port, keys and knobs on the main port");
        {
            using namespace KeyboardLayouts;
            constexpr uint32_t kMini = 37;
            const auto& l = get (kMiniLab37);
            expectEquals (l.dawPort, 2);
            expect (l.padsTopRowFirst);
            expectEquals (l.mapVersion, 2);
            KeyboardHub hub;
            FakeHost host;
            host.actions.reserve (16);
            host.instruments[0] = createInstrument (presetIndex ("ladder-bass"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kMini, kMiniLab37);
            hub.process (host);
            const auto sendMini = [&] (uint8_t a, uint8_t b, uint8_t c, int port)
            {
                const uint8_t m[3] { a, b, c };
                hub.handle (host, kMini, m, 3, port, 0);
            };
            sendMini (0x90, 94, 127, 2);   // Play on the DAW port
            sendMini (0x90, 94, 0, 2);
            expect (! host.actions.empty() && host.actions.back() == Action::PlayStopAll);
            expectEquals ((int) hub.getNoteHits (), 0);
            expectEquals (host.instruments[0]->activeVoices(), 0, "a DAW-port note plays nothing");
            sendMini (0x90, 94, 100, 1);   // the same note on the main port is a key
            expectEquals (host.instruments[0]->activeVoices(), 1);
            expectEquals ((int) host.actions.size(), 1);
            // Knob 1 (CC 74) moves the focused instrument's macro 0
            auto* inst = host.instruments[0].get();
            sendMini (0xb0, 74, (uint8_t) std::lround (inst->getMacro (0) * 127.0f), 1);
            sendMini (0xb0, 74, 127, 1);
            expectWithinAbsoluteError (inst->getMacro (0), 1.0f, 1.0e-6f);
            // the Analog Lab screen port is ignored
            sendMini (0xb0, 74, 0, 3);
            expectWithinAbsoluteError (inst->getMacro (0), 1.0f, 1.0e-6f);
        }

        beginTest ("realtime clock / start / stop / system reset do nothing");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            send (hub, host, 0x90, 60, 100);
            for (uint8_t rt : { (uint8_t) 0xf8, (uint8_t) 0xfa, (uint8_t) 0xfb, (uint8_t) 0xfc, (uint8_t) 0xff })
            {
                hub.handle (host, kOxygen, &rt, 1, 1, 0);
                hub.push (kOxygen, &rt, 1, 1);
            }
            hub.process (host);
            expect (host.actions.empty());
            expectEquals (host.boardMessages, 0);
            expectEquals (host.instruments[0]->activeVoices(), 1, "no reset");

            Rig r;
            r.engine->setTrackInstrument (0, createInstrument (presetIndex ("grand")));
            r.block (64);
            const uint8_t note[3] { 0x90, 60, 100 };
            r.engine->pushKeyboardMidi (kOxygen, note, 3);
            r.run (64);
            for (uint8_t rt : { (uint8_t) 0xfa, (uint8_t) 0xf8, (uint8_t) 0xf8, (uint8_t) 0xfc, (uint8_t) 0xff })
                r.engine->pushKeyboardMidi (kOxygen, &rt, 1);
            r.run (4800);
            expect (! r.engine->transport().running.load());
            expectEquals (r.engine->getTrackInstrument (0)->activeVoices(), 1);
        }

        beginTest ("pads share channel 1 with the keys: keys until pad mode is on");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[1] = createInstrument (presetIndex ("pads-analog"));
            for (int t = 0; t < 2; ++t)
                host.instruments[(size_t) t]->prepare (kRate, 512);
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            expect (! hub.arePadsActive());
            expectEquals (hub.getPadChannel(), 1);
            send (hub, host, 0x90, 36, 100);   // pad 5 / the lowest C: a key
            expectEquals (host.instruments[0]->activeVoices(), 1);
            expectEquals (host.instruments[1]->activeVoices(), 0);
            send (hub, host, 0x80, 36, 0);
            hub.setPadsActive (true);
            send (hub, host, 0x90, 40, 100);   // pad 1 (top left)
            send (hub, host, 0x90, 44, 100);   // bank 2, pad 5 (bottom left)
            expectEquals ((int) hub.getPadHits (0), 1);
            expectEquals ((int) hub.getPadHits (12), 1);
            expectEquals (host.instruments[1]->activeVoices(), 2);
            expectEquals (host.instruments[0]->activeVoices(), 1, "only the released key's tail");
            send (hub, host, 0x90, 60, 100);   // above the pads: still a key
            expectEquals ((int) hub.getNoteHits(), 2);
            KeyboardHub restored;
            restored.fromVar (hub.toVar());
            expect (restored.arePadsActive());
        }

        beginTest ("an old saved Oxygen map (MK IV guess) keeps its targets, takes the new bindings");
        {
            auto* f1 = new juce::DynamicObject();
            f1->setProperty ("control", "F1");
            f1->setProperty ("target", "trackVolume");
            f1->setProperty ("param", 3);
            f1->setProperty ("type", "cc");
            f1->setProperty ("channel", 0);
            f1->setProperty ("number", 12);
            auto* play = new juce::DynamicObject();
            play->setProperty ("control", "Play");
            play->setProperty ("target", "action");
            play->setProperty ("action", actionId (Action::PlayStopAll));
            play->setProperty ("type", "cc");
            play->setProperty ("channel", 0);
            play->setProperty ("number", 117);
            juce::Array<juce::var> controls { juce::var (f1), juce::var (play) };
            auto* pads = new juce::DynamicObject();
            pads->setProperty ("channel", 10);
            pads->setProperty ("notes", juce::Array<juce::var> { 36, 37, 38, 39, 40, 41, 42, 43 });
            auto* root = new juce::DynamicObject();
            root->setProperty ("layout", "oxygen49");
            root->setProperty ("controls", controls);
            root->setProperty ("pads", juce::var (pads));

            KeyboardHub hub;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.fromVar (juce::var (root));
            const auto k = hub.getControl (control ("F1"));
            expect (k.target == KeyTarget::TrackVolume && k.param == 3, "the saved target stays");
            expectEquals ((int) k.binding.number, 20);
            const auto p = hub.getControl (control ("Play")).binding;
            expect (p.type == KeyBinding::Note && p.number == 94 && p.port == KeyBinding::DawPort);
            expectEquals (hub.getPadChannel(), 1);
            expectEquals (hub.getPadNote (0), 40);
            expect (! hub.arePadsActive());
            expectEquals ((int) hub.toVar().getProperty ("mapVersion", 0), KeyboardLayouts::get (KeyboardLayouts::kOxygen49).mapVersion);
        }
    }
};

//==============================================================================
/** The Oxygen 49 MKV's Preset-mode presets: the keyboard's < > buttons change the preset and send
    nothing, so LoopMind works out the map from what arrives. Replays the real captures
    (tests/data/oxygen-mkv): map 0 measured 2026-12-05, map 1 (F1 / F2 = CC 33 / 34, B1 / B2 =
    CC 49 / 50 momentary) measured 2026-12-14 on Sean's keyboard, where the buttons did nothing. */
class OxygenPresetMapsTest : public juce::UnitTest
{
public:
    OxygenPresetMapsTest() : juce::UnitTest ("OxygenPresetMaps", kCategory) {}

    static constexpr uint32_t kOxygen = 49;

    struct Captured
    {
        int ms = 0, port = 1, size = 3;
        uint8_t bytes[3] {};
        bool cc (int number) const noexcept { return (bytes[0] & 0xf0) == 0xb0 && bytes[1] == number; }
    };

    /** One message per line: ms, port name, status (hex, channel included), channel, data 1, data 2. */
    static std::vector<Captured> capture (const char* name)
    {
        std::vector<Captured> out;
        juce::StringArray lines;
        lines.addLines (juce::File (LOOPMIND_SOURCE_DIR).getChildFile ("tests/data/oxygen-mkv").getChildFile (name).loadFileAsString());
        for (const auto& line : lines)
        {
            const auto f = juce::StringArray::fromTokens (line, "\t", "");
            if (line.startsWith ("#") || f.size() < 6 || f[0] == "ms")
                continue;
            Captured c;
            c.ms = f[0].getIntValue();
            c.port = KeyboardLayouts::portNumber (f[1]);
            const auto status = f[2].getHexValue32();
            c.bytes[0] = (uint8_t) status;
            c.bytes[1] = (uint8_t) f[4].getIntValue();
            c.bytes[2] = (uint8_t) f[5].getIntValue();
            c.size = status >= 0xf0 ? 1 : ((status & 0xf0) == 0xc0 || (status & 0xf0) == 0xd0 ? 2 : 3);
            out.push_back (c);
        }
        return out;
    }

    /** Records what the hub drives, per target. */
    struct LogHost final : KeyboardHost
    {
        LogHost() { for (auto& t : values) t.fill (0.5f); }
        int numTracks() const noexcept override { return 8; }
        int selectedTrack() const noexcept override { return 0; }
        Instrument* instrument (int) const noexcept override { return nullptr; }
        uint32_t trackMidiInput (int) const noexcept override { return 0; }
        float getValue (KeyTarget t, int p) const noexcept override { return values[(size_t) t][(size_t) p]; }
        void setValue (KeyTarget t, int p, float v) noexcept override
        {
            values[(size_t) t][(size_t) p] = v;
            writes.push_back ({ t, p });
        }
        void action (Action a) noexcept override { actions.push_back (a); }
        void trackButton (int track, bool down) noexcept override { buttons.push_back (down ? track + 1 : -(track + 1)); }
        bool requestPadsTrack() noexcept override { return false; }
        void boardMidi (const uint8_t*, int) noexcept override { ++board; }
        int writesTo (KeyTarget t, int p) const
        {
            return (int) std::count (writes.begin(), writes.end(), std::pair<KeyTarget, int> { t, p });
        }

        std::array<std::array<float, 16>, (size_t) KeyTarget::Count> values {};
        std::vector<std::pair<KeyTarget, int>> writes;
        std::vector<Action> actions;
        std::vector<int> buttons;   // +track for a press, -track for a release (1-based)
        int board = 0;
    };

    static void play (KeyboardHub& hub, KeyboardHost& host, const Captured& c)
    {
        hub.handle (host, kOxygen, c.bytes, c.size, c.port, (uint32_t) c.ms);
    }

    static void send (KeyboardHub& hub, KeyboardHost& host, uint8_t cc, uint8_t value, uint32_t ms = 0)
    {
        const uint8_t m[3] { 0xb0, cc, value };
        hub.handle (host, kOxygen, m, 3, 1, ms);
    }

    static int control (const char* name) { return KeyboardLayouts::get (KeyboardLayouts::kOxygen49).find (name); }

    static void sweep (KeyboardHub& hub, KeyboardHost& host, uint8_t cc)
    {
        for (int v = 0; v <= 127; v += 7)
            send (hub, host, cc, (uint8_t) v);
    }

    /** What the status says. B1 settles either known preset: Dec 5 CC 15 value 0, Dec 14 CC 49. */
    static constexpr const char* kSettle = "press the button under fader 1 or pick the map in Keys > Pads & mapping";
    static inline const juce::String kDec5Found = juce::String ("Oxygen 49: full map (Dec 5 preset), found automatically - if that is wrong, ") + kSettle;
    static inline const juce::String kDec14Found = juce::String ("Oxygen 49: Dec 14 preset (F1-F2, B1-B2 known), found automatically - if that is wrong, ") + kSettle;
    static inline const juce::String kDec5Stray = juce::String ("Oxygen 49: full map (Dec 5 preset) in use, but that control is not on it - "
                                                                "if the keyboard is on another preset, ") + kSettle + "; if not, Learn this keyboard";
    static inline const juce::String kUnknown = juce::String ("Oxygen 49: preset not recognised - ") + kSettle
                                              + " (on another preset: press < or > on the keyboard first, or Learn this keyboard)";
    static inline const juce::String kShared = juce::String ("Oxygen 49: preset not recognised - that control is on more than one preset's map: ") + kSettle;

    void runTest() override
    {
        beginTest ("map 1 (2026-12-14 capture): faders wait for the map, B1 / B2 cycle tracks 1 / 2, the 1.5 s hold is one press");
        {
            const auto log = capture ("preset-map1-2026-12-14.tsv");
            expectEquals ((int) log.size(), 429);
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            expectEquals (hub.getPreset(), -1, "a keyboard first seen: its map is not known");
            for (const auto& c : log)
            {
                play (hub, host, c);
                if (hub.getPreset() < 0)
                {
                    // CC 33 / 34 are map 0's K2 / K3 and map 1's F1 / F2: nothing until the map is known
                    expect (host.writes.empty() && host.buttons.empty() && host.board == 0, "CC " + juce::String (c.bytes[1]) + " misread");
                }
            }
            expectEquals (hub.getPreset(), 1);
            expect (host.buttons == std::vector<int> { 1, -1, 2, -2, 1, -1 }, "B1 tap, B2 tap, B1 hold");
            expect (host.actions.empty());
            expectEquals (host.board, 0);

            // now the map is known: the same fader sweeps are the track 1 / 2 volumes
            int lastF1 = -1, lastF2 = -1;
            for (const auto& c : log)
                if (c.cc (33) || c.cc (34))
                {
                    play (hub, host, c);
                    (c.cc (33) ? lastF1 : lastF2) = c.bytes[2];
                }
            expect (host.writesTo (KeyTarget::TrackVolume, 0) > 50 && host.writesTo (KeyTarget::TrackVolume, 1) > 50);
            expectWithinAbsoluteError (host.values[(size_t) KeyTarget::TrackVolume][0], (float) lastF1 / 127.0f, 1.0e-6f);
            expectWithinAbsoluteError (host.values[(size_t) KeyTarget::TrackVolume][1], (float) lastF2 / 127.0f, 1.0e-6f);
            expectEquals ((int) host.writes.size(), host.writesTo (KeyTarget::TrackVolume, 0) + host.writesTo (KeyTarget::TrackVolume, 1));
            expect (hub.getControl (control ("B1")).binding.number == 49, "the Keys view shows the active map");
        }

        beginTest ("map 0 (2026-12-05 capture): faders, value-encoded buttons, knobs and transport as before");
        {
            const auto log = capture ("preset-map0-2026-12-05.tsv");
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            for (const auto& c : log)
            {
                const auto before = host.writes.size();
                play (hub, host, c);
                if (c.cc (33) || c.cc (34))   // K2 / K3 here: the instrument's knobs, never a track volume
                    for (auto i = before; i < host.writes.size(); ++i)
                        expect (host.writes[i].first != KeyTarget::TrackVolume, "CC 33 / 34 misread as a fader");
            }
            expectEquals (hub.getPreset(), 0);
            expect (host.buttons == std::vector<int> { 1, -1, 2, -2, 3, -3, 4, -4, 5, -5, 6, -6, 7, -7, 8, -8 }, "B1-B8");
            expectEquals ((int) std::count (host.actions.begin(), host.actions.end(), Action::PlayStopAll), 2);   // B9, Play
            expectEquals ((int) std::count (host.actions.begin(), host.actions.end(), Action::StopAll), 1);
            expectEquals ((int) std::count (host.actions.begin(), host.actions.end(), Action::Cycle), 1);
            for (int t = 0; t < 8; ++t)
                expect (host.writesTo (KeyTarget::TrackVolume, t) > 0, "F" + juce::String (t + 1));
            expect (host.writesTo (KeyTarget::MasterVolume, 0) > 0, "F9");
            for (const auto* knob : { "K1", "K2", "K3", "K4", "K5", "K6", "K7", "K8" })
                expect (hub.getControlHits (control (knob)) > 0, knob);
            expectEquals (host.board, 0);
        }

        beginTest ("overlap: CC 33 before the map is known does nothing; the first unique message decides; the other map's own messages switch back");
        {
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            for (int v = 0; v <= 127; v += 7)
                send (hub, host, 33, (uint8_t) v);
            expect (host.writes.empty() && host.board == 0);
            expectEquals (hub.getPreset(), -1);
            send (hub, host, 49, 127);                 // map 1's B1
            expectEquals (hub.getPreset(), 1);
            send (hub, host, 49, 0);
            expect (host.buttons == std::vector<int> { 1, -1 });
            for (int v = 0; v <= 127; v += 7)
                send (hub, host, 33, (uint8_t) v);
            expect (host.writesTo (KeyTarget::TrackVolume, 0) > 0, "F1 in map 1");
            // map 0's B1 (CC 15, value 0, sent on press and release): back to map 0, and it presses
            host.buttons.clear();
            send (hub, host, 15, 0, 1000);
            expectEquals (hub.getPreset(), 0);
            send (hub, host, 15, 0, 1100);
            expect (host.buttons == std::vector<int> { 1, -1 });
            const auto volumeWrites = host.writesTo (KeyTarget::TrackVolume, 0);
            send (hub, host, 33, 10);                  // K2 now (no instrument: nothing)
            expectEquals (host.writesTo (KeyTarget::TrackVolume, 0), volumeWrites);
            // a map 0 fader first also decides
            KeyboardHub other;
            LogHost h2;
            other.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            other.process (h2);
            send (other, h2, 34, 64);
            expectEquals (other.getPreset(), -1);
            send (other, h2, 20, 64);
            expectEquals (other.getPreset(), 0);
            // a knob only one map binds settles that map too, and acts (map 0's K7: input monitor)
            KeyboardHub third;
            LogHost h3;
            third.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            third.process (h3);
            for (int v = 0; v <= 127; v += 7)
                send (third, h3, 43, (uint8_t) v);
            expect (h3.writesTo (KeyTarget::InputMonitor, 0) > 0);
            expectEquals (third.getPreset(), 0);
        }

        beginTest ("the Dec 5 map remembered, the keyboard now on the Dec 14 preset: bank select, CC 7 / 10 / 91 and unmeasured faders keep the map; a Dec 14 fader button switches");
        {
            KeyboardHub first;
            LogHost h0;
            first.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            first.process (h0);
            send (first, h0, 20, 64);
            const auto saved = first.toVar();
            expectEquals (saved.getProperty ("preset", "").toString(), juce::String ("a"));

            KeyboardHub hub;   // the next launch
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.fromVar (saved);
            hub.process (host);
            expectEquals (hub.getPreset(), 0, "remembered");
            expectEquals (hub.mapStatus(), kDec5Found);
            for (int cc : { 0, 32 })   // bank select: not a control at all
            {
                sweep (hub, host, (uint8_t) cc);
                expectEquals (hub.getPreset(), 0, "CC " + juce::String (cc));
            }
            expectEquals (hub.mapStatus(), kDec5Found, "bank select says nothing about the map");
            // what the keyboard may send that no map binds: volume, pan, reverb, the Dec 14 preset's unmeasured faders
            for (int cc : { 7, 10, 91, 35, 36, 99 })
            {
                sweep (hub, host, (uint8_t) cc);
                expectEquals (hub.getPreset(), 0, "CC " + juce::String (cc) + " keeps the map");
            }
            expectEquals (hub.toVar().getProperty ("preset", "").toString(), juce::String ("a"), "still remembered");
            expectEquals (hub.mapStatus(), kDec5Stray, "says what settles it");
            // F1 on the Dec 14 preset sends what the Dec 5 map's K2 sends: nothing tells them apart, K2 it stays
            sweep (hub, host, 33);
            expectEquals (hub.getPreset(), 0);
            expect (hub.getControlHits (control ("K2")) > 0);
            expectEquals (host.writesTo (KeyTarget::TrackVolume, 0), 0);
            expectEquals (hub.mapStatus(), kDec5Stray);
            // what the status asks for: the button under fader 1 (here the Dec 14 preset's B1, CC 49)
            send (hub, host, 49, 127, 5000);
            send (hub, host, 49, 0, 5100);
            expectEquals (hub.getPreset(), 1);
            expect (host.buttons == std::vector<int> { 1, -1 }, "B1 switches and presses");
            expect (hub.isMapRecognised());
            expectEquals (hub.mapStatus(), kDec14Found);
            expectEquals (hub.toVar().getProperty ("preset", "").toString(), juce::String ("b"));
            sweep (hub, host, 33);
            expect (host.writesTo (KeyTarget::TrackVolume, 0) > 0, "fader 1 is track 1's volume now");
            sweep (hub, host, 34);
            expect (host.writesTo (KeyTarget::TrackVolume, 1) > 0, "fader 2 is track 2's volume");
            for (int cc : { 0, 32, 7, 10, 91, 35 })
            {
                sweep (hub, host, (uint8_t) cc);
                expectEquals (hub.getPreset(), 1, "CC " + juce::String (cc) + " keeps the Dec 14 map");
            }

            // found earlier in the session, then the keyboard's preset changed: B2 (CC 50) switches as well
            KeyboardHub live;
            LogHost h1;
            live.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            live.process (h1);
            send (live, h1, 15, 0, 0);
            send (live, h1, 15, 0, 100);
            expectEquals (live.getPreset(), 0);
            send (live, h1, 99, 64);
            expectEquals (live.getPreset(), 0, "an unknown control keeps it");
            send (live, h1, 50, 127, 1000);
            send (live, h1, 50, 0, 1100);
            expectEquals (live.getPreset(), 1);
            expect (h1.buttons == std::vector<int> { 1, -1, 2, -2 });

            // the Dec 5 map remembered and the keyboard still on that preset: its whole capture keeps it, and
            // K2 / K3 (the CCs the Dec 14 preset's faders use) stay knobs
            KeyboardHub same;
            LogHost h2;
            same.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            same.fromVar (saved);
            same.process (h2);
            for (const auto& c : capture ("preset-map0-2026-12-05.tsv"))
            {
                const auto writes = h2.writes.size();
                play (same, h2, c);
                expectEquals (same.getPreset(), 0, "CC " + juce::String (c.bytes[1]));
                if (c.cc (33) || c.cc (34))
                    for (auto i = writes; i < h2.writes.size(); ++i)
                        expect (h2.writes[i].first != KeyTarget::TrackVolume, "CC 33 / 34 misread as a fader");
            }
            expect (same.isMapRecognised());
            expect (same.getControlHits (control ("K2")) > 0 && same.getControlHits (control ("K3")) > 0);
        }

        beginTest ("the Dec 14 map remembered, the keyboard back on the Dec 5 preset: any control only the Dec 5 map has switches back");
        {
            KeyboardHub first;
            LogHost h0;
            first.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            first.process (h0);
            send (first, h0, 49, 127, 0);
            send (first, h0, 49, 0, 100);
            const auto saved = first.toVar();
            expectEquals (saved.getProperty ("preset", "").toString(), juce::String ("b"));
            struct Dec5 { int cc, value; const char* control; };
            static constexpr Dec5 dec5[] { { 20, 64, "F1" }, { 21, 64, "F2" }, { 22, 64, "F3" }, { 23, 64, "F4" }, { 25, 64, "F5" },
                                           { 26, 64, "F6" }, { 27, 64, "F7" }, { 28, 64, "F8" }, { 30, 64, "F9" },
                                           { 31, 64, "K1" }, { 56, 64, "K4" }, { 41, 64, "K5" }, { 42, 64, "K6" }, { 43, 64, "K7" }, { 45, 64, "K8" },
                                           { 15, 0, "B1" }, { 15, 14, "B2" }, { 15, 127, "B7" }, { 24, 0, "B8" }, { 24, 14, "B9" } };
            for (const auto& m : dec5)
            {
                KeyboardHub hub;   // the next launch
                LogHost host;
                hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
                hub.fromVar (saved);
                hub.process (host);
                expectEquals (hub.getPreset(), 1, "remembered");
                for (int cc : { 0, 32, 7, 10, 91, 33, 34 })   // unknown, or what both maps bind: no change
                    send (hub, host, (uint8_t) cc, 64);
                expectEquals (hub.getPreset(), 1, m.control);
                const auto volumeWrites = host.writesTo (KeyTarget::TrackVolume, 0);
                send (hub, host, (uint8_t) m.cc, (uint8_t) m.value, 1000);
                expectEquals (hub.getPreset(), 0, juce::String (m.control) + " of the Dec 5 preset switches back");
                expect (hub.isMapRecognised(), m.control);
                expectEquals (hub.toVar().getProperty ("preset", "").toString(), juce::String ("a"), m.control);
                if (juce::String (m.control) == "K7")
                    expect (host.writesTo (KeyTarget::InputMonitor, 0) > 0, "and it acts: K7 is input monitor");
                if (juce::String (m.control) == "F1")
                    expect (host.writesTo (KeyTarget::TrackVolume, 0) > volumeWrites, "and it acts: F1 is track 1's volume");
            }
        }

        beginTest ("the map found is saved with the keyboard; a map saved before (no preset) is read, and older versions read ours");
        {
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            const auto before = hub.getConfigVersion();
            send (hub, host, 50, 127);
            expect (hub.getConfigVersion() != before, "a found map is saved");
            const auto saved = hub.toVar();
            expectEquals (saved.getProperty ("preset", "").toString(), juce::String ("b"));
            expectEquals ((int) saved.getProperty ("mapVersion", 0), 2);
            // "controls" stays map 0, as 4.0.2 wrote and reads it
            bool b1Map0 = false;
            for (const auto& entry : *saved.getProperty ("controls", {}).getArray())
                if (entry.getProperty ("control", "").toString() == "B1")
                    b1Map0 = (int) entry.getProperty ("number", -1) == 15 && (int) entry.getProperty ("value", -1) == 0;
            expect (b1Map0);
            KeyboardHub restored;
            restored.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            restored.fromVar (saved);
            expectEquals (restored.getPreset(), 1);
            expectEquals ((int) restored.getControl (control ("F2")).binding.number, 34);
            // Sean's 4.0.2 settings entry: no preset, no altControls
            auto old = saved.clone();
            old.getDynamicObject()->removeProperty ("preset");
            old.getDynamicObject()->removeProperty ("altControls");
            KeyboardHub fresh;
            fresh.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            fresh.fromVar (old);
            expectEquals (fresh.getPreset(), -1);
            fresh.setPreset (1);
            expectEquals ((int) fresh.getControl (control ("B2")).binding.number, 50);
            fresh.setPreset (0);
            expectEquals ((int) fresh.getControl (control ("B2")).binding.number, 15);
        }

        beginTest ("a map picked for good (Pads & mapping > Keyboard preset): nothing switches it, it is saved with the keyboard and the next launch uses it; Auto detects again");
        {
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            expectEquals (hub.getMapChoice(), -1, "Auto unless picked");
            const auto before = hub.getConfigVersion();
            hub.setMapChoice (1);
            expect (hub.getConfigVersion() != before, "saved");
            expectEquals (hub.getMapChoice(), 1);
            expectEquals (hub.getPreset(), 1);
            expect (hub.isMapRecognised());
            const auto picked14 = juce::String ("Oxygen 49: Dec 14 preset (F1-F2, B1-B2 known), picked in Keys > Pads & mapping");
            expectEquals (hub.mapStatus(), picked14);
            sweep (hub, host, 33);
            expect (host.writesTo (KeyTarget::TrackVolume, 0) > 0, "F1 at once, no fader button first");
            for (int cc : { 20, 31, 43, 0, 7, 99 })   // the Dec 5 map's own messages and unknown ones: no detection
            {
                sweep (hub, host, (uint8_t) cc);
                expectEquals (hub.getPreset(), 1, "CC " + juce::String (cc));
            }
            send (hub, host, 15, 0, 1000);
            send (hub, host, 15, 0, 1100);
            expectEquals (hub.getPreset(), 1);
            expect (host.buttons.empty(), "the Dec 5 preset's B1 is not on the picked map");
            expect (hub.isMapRecognised());
            expectEquals (hub.mapStatus(), picked14);
            const auto json = juce::JSON::toString (hub.toVar());
            const auto saved = juce::JSON::parse (json);
            expectEquals (saved.getProperty ("mapChoice", "").toString(), juce::String ("b"));

            KeyboardHub next;   // the next launch, from the saved settings
            LogHost h2;
            next.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            next.fromVar (saved);
            next.process (h2);
            expectEquals (next.getMapChoice(), 1);
            expectEquals (next.getPreset(), 1);
            expectEquals (next.mapStatus(), picked14);
            sweep (next, h2, 33);
            expect (h2.writesTo (KeyTarget::TrackVolume, 0) > 0, "fader 1 works straight away");
            sweep (next, h2, 20);
            expectEquals (next.getPreset(), 1);
            expectEquals (juce::JSON::toString (next.toVar()), json, "saved again the same");
            next.resetControls();   // Default mapping: the choice stays
            expectEquals (next.getMapChoice(), 1);
            expectEquals (next.getPreset(), 1);
            // the Dec 5 map picked: the Dec 14 fader buttons do not switch it
            next.setMapChoice (0);
            expectEquals (next.getPreset(), 0);
            h2.buttons.clear();
            send (next, h2, 49, 127, 2000);
            send (next, h2, 49, 0, 2100);
            expectEquals (next.getPreset(), 0);
            expect (h2.buttons.empty());
            sweep (next, h2, 33);
            expect (next.getControlHits (control ("K2")) > 0, "CC 33 is K2 on the picked Dec 5 map");
            expectEquals (next.toVar().getProperty ("mapChoice", "").toString(), juce::String ("a"));
            // back to Auto: it starts from the map in use and detects again
            next.setMapChoice (-1);
            expectEquals (next.getMapChoice(), -1);
            expectEquals (next.getPreset(), 0);
            expect (! next.toVar().hasProperty ("mapChoice"));
            expectEquals (next.toVar().getProperty ("preset", "").toString(), juce::String ("a"));
            expectEquals (next.mapStatus(), kDec5Found);
            send (next, h2, 49, 127, 3000);
            expectEquals (next.getPreset(), 1);
            // setPreset keeps a fixed choice fixed (on the map given); -1 is Auto, found again
            next.setMapChoice (0);
            next.setPreset (1);
            expectEquals (next.getMapChoice(), 1);
            next.setPreset (-1);
            expectEquals (next.getMapChoice(), -1);
            expectEquals (next.getPreset(), -1);
            // settings without a choice (older versions, or Auto) are Auto; another layout drops the choice
            KeyboardHub old;
            old.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            old.setMapChoice (1);
            auto noChoice = saved.clone();
            noChoice.getDynamicObject()->removeProperty ("mapChoice");
            old.fromVar (noChoice);
            expectEquals (old.getMapChoice(), -1);
            expectEquals (old.getPreset(), 1, "the map it was on");
            old.setMapChoice (1);
            old.setLayout (0, KeyboardLayouts::kMiniLab37);
            expectEquals (old.getMapChoice(), -1);
            old.setMapChoice (0);
            expectEquals (old.getMapChoice(), -1, "a single map: nothing to choose");
        }

        beginTest ("a preset's unmeasured controls are learned in the map the keyboard is on; the other map keeps its own");
        {
            KeyboardHub hub;
            LogHost host;
            hub.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.process (host);
            send (hub, host, 49, 127);
            send (hub, host, 49, 0);
            expectEquals (hub.getPreset(), 1);
            hub.beginControlLearn (control ("B3"));
            send (hub, host, 51, 127);                 // a momentary button: press, release
            send (hub, host, 51, 0);
            const auto learned = hub.getControl (control ("B3")).binding;
            expect (learned.type == KeyBinding::CC && learned.number == 51 && learned.value == KeyBinding::kAnyValue);
            host.buttons.clear();
            send (hub, host, 51, 127);
            send (hub, host, 51, 0);
            expect (host.buttons == std::vector<int> { 3, -3 });
            hub.beginControlLearn (control ("F3"));
            send (hub, host, 35, 40);
            expectEquals ((int) hub.getControl (control ("F3")).binding.number, 35);
            hub.setPreset (0);
            expectEquals ((int) hub.getControl (control ("B3")).binding.number, 15);
            expectEquals ((int) hub.getControl (control ("F3")).binding.number, 22);
            KeyboardHub restored;
            restored.attachDevice (kOxygen, KeyboardLayouts::kOxygen49);
            hub.setPreset (1);
            restored.fromVar (hub.toVar());
            expectEquals ((int) restored.getControl (control ("B3")).binding.number, 51);
        }

        beginTest ("engine: the 2026-12-14 capture replayed in time, device-stamped: B1 records track 1, B2 track 2; the fader sweeps before it change nothing");
        {
            Rig rig (48000.0, 20.0, 0, 4);
            rig.sizes = { 480 };
            rig.engine->setPressMode (PressMode::Mute);
            rig.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            rig.post (Command::Type::SetDeviceLatency, 0, 0, 480, 480.0, 480);
            const auto id = midiDeviceId (MidiDevices::groupKey ("Oxygen 49 MKV"));
            rig.engine->keyboardHub().attachDevice (id, KeyboardLayouts::kOxygen49);
            rig.block (480);
            const auto volume0 = rig.engine->trackParams (0).volume.load(), volume1 = rig.engine->trackParams (1).volume.load();
            int at = 0;
            bool b1Seen = false, b2Seen = false;
            for (const auto& c : capture ("preset-map1-2026-12-14.tsv"))
            {
                if (c.ms > at)
                    rig.run ((int64_t) (c.ms - at) * 48);
                at = std::max (at, c.ms);
                rig.engine->pushKeyboardMidi (id, c.bytes, c.size, c.port, juce::Time::getMillisecondCounterHiRes() * 0.001);
                if (c.cc (49) && c.bytes[2] == 0 && ! b1Seen)
                {
                    b1Seen = true;
                    rig.run (480);
                    expect (rig.state (0, 0) == ClipState::Recording, "B1");
                    expectEquals (rig.engine->transport().selectedTrack.load(), 0);
                    expectEquals (rig.engine->trackParams (0).volume.load(), volume0, "F1's sweep before the map was known");
                    expectEquals (rig.engine->trackParams (1).volume.load(), volume1, "F2's sweep before the map was known");
                }
                if (c.cc (50) && c.bytes[2] == 0 && ! b2Seen)
                {
                    b2Seen = true;
                    rig.run (480);
                    expect (rig.state (1, 0) == ClipState::Recording, "B2");
                    expectEquals (rig.engine->transport().selectedTrack.load(), 1);
                }
            }
            rig.run (48000);
            expect (b1Seen && b2Seen);
            expect (rig.state (1, 0) == ClipState::Recording, "B1's hold never touched track 2");
            expectEquals (rig.callbackAllocations, 0LL);
        }
    }
};

OxygenPresetMapsTest oxygenPresetMapsTest;

//==============================================================================
/** "Learn this keyboard": a guided learn of a whole map, saved as one more map of the device that is
    then found from what arrives like the factory ones; and the map status the Keys view shows. */
class KeyboardLearnTest : public juce::UnitTest
{
public:
    KeyboardLearnTest() : juce::UnitTest ("KeyboardLearn", kCategory) {}

    using Maps = OxygenPresetMapsTest;
    using LogHost = Maps::LogHost;

    static void send (KeyboardHub& hub, KeyboardHost& host, int cc, int value, uint32_t ms = 0)
    {
        Maps::send (hub, host, (uint8_t) cc, (uint8_t) value, ms);
    }
    static int control (const char* name) { return Maps::control (name); }

    /** A preset LoopMind does not know: faders CC 33-41, fader buttons momentary CC 49-57. */
    static constexpr int kFader[9] { 33, 34, 35, 36, 37, 38, 39, 40, 41 };
    static constexpr int kButton[9] { 49, 50, 51, 52, 53, 54, 55, 56, 57 };

    /** Every fader swept (the sweep goes on after its step took it) and every button tapped. */
    static void learnFadersAndButtons (KeyboardHub& hub, KeyboardHost& host, const int* faders, const int* buttons)
    {
        for (int f = 0; f < 9; ++f)
            for (int v : { 10, 20, 30, 40 })
                send (hub, host, faders[f], v);
        for (int b = 0; b < 9; ++b)
        {
            send (hub, host, buttons[b], 127);
            send (hub, host, faders[b], 90);   // a fader nudged between: an earlier step's CC, ignored
            send (hub, host, buttons[b], 0);
        }
    }

    static KeyboardHub* attached (KeyboardHub& hub, LogHost& host)
    {
        hub.attachDevice (Maps::kOxygen, KeyboardLayouts::kOxygen49);
        hub.process (host);
        return &hub;
    }

    void runTest() override
    {
        beginTest ("learn a whole map by its messages; it acts, and it is found again after switching presets");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            send (hub, host, 20, 64);   // the Dec 5 preset, then the keyboard is switched to another
            expectEquals (hub.getPreset(), 0);
            const auto writesBefore = host.writes.size();
            expect (hub.beginMapLearn());
            expectEquals (hub.getMapLearnStepCount(), 26, "F1-F9, B1-B9, then K1-K8");
            expectEquals (hub.getMapLearnRequiredSteps(), 18);
            expectEquals (hub.mapLearnPrompt(), juce::String ("Step 1 of 26: Move fader 1 (F1)"));
            expectEquals (hub.getMapLearnControl(), control ("F1"));
            send (hub, host, 33, 10);
            expectEquals (hub.mapLearnCheck(), juce::String ("F1: CC 33"));
            expectEquals (hub.mapLearnPrompt(), juce::String ("Step 2 of 26: Move fader 2 (F2)"));
            for (int v : { 20, 30, 40 })
                send (hub, host, 33, v);
            expectEquals (hub.getMapLearnStep(), 1, "the same fader still moving is not fader 2");
            hub.mapLearnBack();
            expectEquals (hub.getMapLearnStep(), 0);
            expect (hub.getMapLearnCapture (0).type == KeyBinding::None, "Back forgets the step");
            learnFadersAndButtons (hub, host, kFader, kButton);
            expectEquals (hub.getMapLearnStep(), 18);
            expect (hub.mapLearnPrompt().startsWith ("Step 19 of 26: Turn knob 1 (K1)"), hub.mapLearnPrompt());
            expect (hub.mapLearnPrompt().contains ("optional"));
            expectEquals (hub.mapLearnCheck(), juce::String ("B9: CC 57 (value 127)"));
            expectEquals (hub.learnPhrase (hub.layoutOf(), control ("B3")), juce::String ("Press the button under fader 3 (B3)"));
            expect (host.writes.size() == writesBefore && host.buttons.empty() && host.actions.empty() && host.board == 0,
                    "while learning, the controls do nothing else");
            expectEquals (hub.getMapCount(), 2);

            expectEquals (hub.finishMapLearn ("learned Dec 14"), 2);
            expect (! hub.isMapLearning());
            expectEquals (hub.getMapCount(), 3);
            expectEquals (hub.getPreset(), 2, "the map just learned is the one the keyboard is on");
            // no control settles every map here (the learned map sends the Dec 14 map's B1 / B2): the pick is offered
            expectEquals (hub.mapStatus(), juce::String ("Oxygen 49: learned Dec 14, found automatically - if that is wrong, "
                                                         "pick the map in Keys > Pads & mapping"));
            const auto b1 = hub.getControl (control ("B1")).binding;
            expect (b1.type == KeyBinding::CC && b1.number == 49 && b1.value == KeyBinding::kAnyValue, "a momentary button");
            expectEquals ((int) hub.getControl (control ("F9")).binding.number, 41);
            expectEquals ((int) hub.getControl (control ("K1")).binding.number, 31, "skipped knobs keep the map they came from");
            expect (hub.getControl (control ("K2")).binding.type == KeyBinding::None, "... unless a learned control took its CC (33: F1)");
            expectEquals ((int) hub.getControl (control ("Play")).binding.number, 94, "the DAW-port transport is kept");
            expect (hub.getControl (control ("F1")).target == KeyTarget::TrackVolume, "the layout's targets");

            // it acts: B3 cycles track 3, F3 is track 3's volume
            send (hub, host, 51, 127, 1000);
            send (hub, host, 51, 0, 1100);
            expect (host.buttons == std::vector<int> { 3, -3 });
            for (int v = 0; v <= 127; v += 8)
                send (hub, host, 35, v);
            expect (host.writesTo (KeyTarget::TrackVolume, 2) > 0);

            // back on the Dec 5 preset: its B1 says so; the learned map's own fader brings it back
            host.buttons.clear();
            send (hub, host, 15, 0, 2000);
            send (hub, host, 15, 0, 2100);
            expectEquals (hub.getPreset(), 0);
            expect (host.buttons == std::vector<int> { 1, -1 });
            send (hub, host, 33, 50);   // F1 here is also the Dec 14 map's F1: not enough to tell
            expectEquals (hub.getPreset(), 0);
            send (hub, host, 36, 50);   // F4: only the learned map has it
            expectEquals (hub.getPreset(), 2);
            // from not known: B1 (CC 49) means the same in both maps that have it, so it acts; F5 decides
            hub.setPreset (-1);
            host.buttons.clear();
            send (hub, host, 49, 127, 3000);
            send (hub, host, 49, 0, 3100);
            expectEquals (hub.getPreset(), -1);
            expect (host.buttons == std::vector<int> { 1, -1 });
            send (hub, host, 37, 50);
            expectEquals (hub.getPreset(), 2);
            // switched to the factory Dec 14 map by hand, the learned map's own messages still win it back
            hub.setPreset (1);
            send (hub, host, 57, 127, 4000);
            expectEquals (hub.getPreset(), 2);
        }

        beginTest ("value-encoded buttons (one CC, a value each) are learned with their values and paired");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            for (int f = 0; f < 9; ++f)
                hub.mapLearnSkip();   // faders: keep the factory map's
            static constexpr int cc[9] { 16, 16, 16, 16, 16, 16, 16, 17, 17 };
            static constexpr int value[9] { 0, 14, 32, 39, 49, 62, 127, 0, 14 };
            for (int b = 0; b < 9; ++b)
            {
                send (hub, host, cc[b], value[b], (uint32_t) (b * 1000));         // press
                send (hub, host, cc[b], value[b], (uint32_t) (b * 1000 + 100));   // the doubled release
            }
            expectEquals (hub.getMapLearnStep(), 18, "each doubled message is one press");
            expectEquals (hub.finishMapLearn(), 2);
            expect (hub.getMapName (2).startsWith ("learned "), hub.getMapName (2));
            for (int b = 0; b < 9; ++b)
            {
                const auto binding = hub.getControl (control (("B" + juce::String (b + 1)).toRawUTF8())).binding;
                expect (binding.number == cc[b] && binding.value == value[b], "B" + juce::String (b + 1));
            }
            expectEquals ((int) hub.getControl (control ("F1")).binding.number, 20, "skipped: the factory map's fader");
            hub.setPreset (-1);
            send (hub, host, 16, 14, 20000);   // B2: only the learned map has it, so it decides
            expectEquals (hub.getPreset(), 2);
            send (hub, host, 16, 14, 20100);
            send (hub, host, 17, 0, 21000);    // B8
            send (hub, host, 17, 0, 21100);
            expect (host.buttons == std::vector<int> { 2, -2, 8, -8 }, "paired press / release");
        }

        beginTest ("Cancel changes nothing; a learn is cancelled by another learn or hiding the view");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            send (hub, host, 49, 127);
            send (hub, host, 49, 0);
            const auto saved = juce::JSON::toString (hub.toVar());
            const auto preset = hub.getPreset(), maps = hub.getMapCount();
            const auto version = hub.getConfigVersion();
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, kFader, kButton);
            hub.cancelMapLearn();
            expect (! hub.isMapLearning());
            expectEquals (juce::JSON::toString (hub.toVar()), saved);
            expectEquals (hub.getPreset(), preset);
            expectEquals (hub.getMapCount(), maps);
            expectEquals ((juce::int64) hub.getConfigVersion(), (juce::int64) version, "nothing to save");
            expectEquals (hub.finishMapLearn(), -1, "nothing left to save after Cancel");
            // the controls work again at once
            host.buttons.clear();
            send (hub, host, 50, 127);
            send (hub, host, 50, 0);
            expect (host.buttons == std::vector<int> { 2, -2 });
            expect (hub.beginMapLearn());
            hub.beginControlLearn (control ("K1"));
            expect (! hub.isMapLearning(), "a single control's learn takes over");
            hub.cancelLearn();
            expect (hub.beginMapLearn());
            hub.cancelLearn();   // the Keys view hidden
            expect (! hub.isMapLearning());
        }

        beginTest ("settings round trip with several learned maps; the same preset learned again replaces its map; forget one");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, kFader, kButton);
            expectEquals (hub.finishMapLearn ("studio"), 2);
            // (no performance controller among them: CC 64-67 are the pedals, which a learn never takes)
            static constexpr int faders2[9] { 80, 81, 82, 83, 84, 85, 86, 87, 88 };
            static constexpr int buttons2[9] { 90, 91, 92, 93, 94, 95, 96, 97, 98 };
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, faders2, buttons2);
            expectEquals (hub.finishMapLearn ("live"), 3);
            expectEquals (hub.getMapCount(), 4);
            expectEquals (hub.getPreset(), 3);
            static const char* faderNames[9] { "F1", "F2", "F3", "F4", "F5", "F6", "F7", "F8", "F9" };
            static const char* buttonNames[9] { "B1", "B2", "B3", "B4", "B5", "B6", "B7", "B8", "B9" };
            for (int i = 0; i < 9; ++i)
            {
                const auto f = hub.getControl (control (faderNames[i])).binding, b = hub.getControl (control (buttonNames[i])).binding;
                expect (f.type == KeyBinding::CC && f.number == faders2[i] && f.value == KeyBinding::kAnyValue,
                        juce::String (faderNames[i]) + " of the live map: CC " + juce::String (f.number));
                expect (b.type == KeyBinding::CC && b.number == buttons2[i] && b.value == KeyBinding::kAnyValue,
                        juce::String (buttonNames[i]) + " of the live map: CC " + juce::String (b.number));
            }

            const auto json = juce::JSON::toString (hub.toVar());
            const auto saved = juce::JSON::parse (json);
            expectEquals (saved.getProperty ("preset", "").toString(), juce::String ("learned-2"));
            expectEquals (saved.getProperty ("learnedMaps", {}).size(), 2);
            bool f1Map0 = false;   // "controls" is still map 0, as older versions read it
            for (const auto& entry : *saved.getProperty ("controls", {}).getArray())
                if (entry.getProperty ("control", "").toString() == "F1")
                    f1Map0 = (int) entry.getProperty ("number", -1) == 20;
            expect (f1Map0);

            KeyboardHub restored;
            LogHost h2;
            attached (restored, h2);
            restored.fromVar (saved);
            expectEquals (restored.getMapCount(), 4);
            expectEquals (restored.getPreset(), 3);
            expectEquals (restored.getMapName (2), juce::String ("studio"));
            expectEquals (restored.getMapName (3), juce::String ("live"));
            expectEquals (juce::JSON::toString (restored.toVar()), json);
            for (int m = 0; m < 4; ++m)
            {
                hub.setPreset (m);
                restored.setPreset (m);
                for (int c = 0; c < hub.layoutOf().numControls; ++c)
                    expect (hub.getControl (c) == restored.getControl (c), "map " + juce::String (m) + ", control " + juce::String (c));
            }
            // the restored keyboard finds its learned maps from what arrives
            restored.setPreset (-1);
            send (restored, h2, 35, 64);
            expectEquals (restored.getPreset(), 2);
            send (restored, h2, 82, 64);
            expectEquals (restored.getPreset(), 3);

            // learning the "studio" preset again replaces its map instead of adding one never told apart
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, kFader, kButton);
            expectEquals (hub.finishMapLearn ("studio 2"), 2);
            expectEquals (hub.getMapCount(), 4);
            expectEquals (hub.getMapName (2), juce::String ("studio 2"));

            // forget "studio 2": "live" moves up, the keyboard is found again
            hub.setPreset (2);
            expect (! hub.removeLearnedMap (1), "a factory map stays");
            expect (hub.removeLearnedMap (2));
            expectEquals (hub.getMapCount(), 3);
            expectEquals (hub.getMapName (2), juce::String ("live"));
            expectEquals (hub.getPreset(), -1);
            send (hub, host, 82, 64);
            expectEquals (hub.getPreset(), 2);
            // a saved preset naming a learned map that is gone is not known
            auto stale = saved.clone();
            stale.getDynamicObject()->setProperty ("preset", "learned-7");
            KeyboardHub third;
            LogHost h3;
            attached (third, h3);
            third.fromVar (stale);
            expectEquals (third.getPreset(), -1);
        }

        beginTest ("a learned map picked for good: saved by its learned id, a new learn while fixed fixes the new map, forgetting it goes back to Auto");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, kFader, kButton);
            expectEquals (hub.finishMapLearn ("studio"), 2);
            hub.setMapChoice (2);
            expectEquals (hub.mapStatus(), juce::String ("Oxygen 49: studio, picked in Keys > Pads & mapping"));
            send (hub, host, 20, 64);   // the Dec 5 map's F1: no detection
            send (hub, host, 15, 0, 1000);
            expectEquals (hub.getPreset(), 2);
            const auto saved = juce::JSON::parse (juce::JSON::toString (hub.toVar()));
            expectEquals (saved.getProperty ("mapChoice", "").toString(), juce::String ("learned-1"));
            KeyboardHub restored;
            LogHost h2;
            attached (restored, h2);
            restored.fromVar (saved);
            expectEquals (restored.getMapChoice(), 2);
            expectEquals (restored.getPreset(), 2);
            for (int v = 0; v <= 127; v += 8)
                send (restored, h2, 35, v);   // its F3
            expect (h2.writesTo (KeyTarget::TrackVolume, 2) > 0);
            // a new learn while a map is fixed: the preset just learned is the one the keyboard is on
            static constexpr int faders2[9] { 80, 81, 82, 83, 84, 85, 86, 87, 88 };
            static constexpr int buttons2[9] { 90, 91, 92, 93, 94, 95, 96, 97, 98 };
            expect (hub.beginMapLearn());
            learnFadersAndButtons (hub, host, faders2, buttons2);
            expectEquals (hub.finishMapLearn ("live"), 3);
            expectEquals (hub.getMapChoice(), 3);
            // "studio" forgotten: "live" moves up and stays the choice
            expect (hub.removeLearnedMap (2));
            expectEquals (hub.getMapChoice(), 2);
            expectEquals (hub.getMapName (hub.getMapChoice()), juce::String ("live"));
            // the fixed map forgotten: Auto, found again from what arrives
            expect (hub.removeLearnedMap (2));
            expectEquals (hub.getMapChoice(), -1);
            expectEquals (hub.getPreset(), -1);
            send (hub, host, 49, 127, 5000);
            expectEquals (hub.getPreset(), 1);
        }

        beginTest ("the map status: not recognised until a control only one known preset has moves; an unknown control says so again");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (! hub.isMapRecognised());
            expectEquals (hub.mapStatus(), Maps::kUnknown);
            expect (! hub.hasControlArrived());
            auto version = hub.getMapStatusVersion();
            send (hub, host, 33, 64);   // K2 or the Dec 14 preset's F1: still not known
            expect (hub.hasControlArrived());
            expect (hub.getMapStatusVersion() != version, "the first control shows the status");
            expectEquals (hub.mapStatus(), Maps::kShared);
            version = hub.getMapStatusVersion();
            send (hub, host, 20, 64);
            expect (hub.isMapRecognised());
            expectEquals (hub.mapStatus(), Maps::kDec5Found);
            expect (hub.getMapStatusVersion() != version);
            version = hub.getMapStatusVersion();
            send (hub, host, 21, 64);
            expectEquals ((juce::int64) hub.getMapStatusVersion(), (juce::int64) version, "unchanged: nothing to show again");
            send (hub, host, 99, 64);   // a fader of a preset no map knows
            expect (! hub.isMapRecognised());
            expectEquals (hub.mapStatus(), Maps::kDec5Stray);
            expectEquals (hub.getPreset(), 0, "the map in use stays");
            expect (host.board > 0, "it still reaches learned board mappings");
            send (hub, host, 1, 64);    // the mod wheel is the instrument's: no change
            expect (! hub.isMapRecognised());
            send (hub, host, 49, 127);
            expectEquals (hub.mapStatus(), Maps::kDec14Found);
            // a layout with one map has nothing to pick: no status
            KeyboardHub mini;
            mini.attachDevice (Maps::kOxygen, KeyboardLayouts::kMiniLab37);
            expect (mini.isMapRecognised());
            expect (mini.mapStatus().isEmpty());
            // ... until a map is learned for it (MiniLab: faders, then its knobs and the main encoder)
            expect (mini.beginMapLearn());
            expectEquals (mini.getMapLearnRequiredSteps(), 4);
            expectEquals (mini.mapLearnPrompt(), juce::String ("Step 1 of 15: Move fader 1 (F1)"));
            mini.mapLearnSkip();
            expectEquals (mini.finishMapLearn(), -1, "nothing learned: nothing saved");
        }

        beginTest ("a key played is not a control message: it does not show the map status");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            const auto version = hub.getMapStatusVersion();
            const uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 };
            hub.handle (host, Maps::kOxygen, on, 3, 1, 0);
            hub.handle (host, Maps::kOxygen, off, 3, 1, 0);
            expect (! hub.hasControlArrived(), "a note is not a control");
            expectEquals ((juce::int64) hub.getMapStatusVersion(), (juce::int64) version);
            const uint8_t play[3] { 0x90, 94, 127 };   // the Play button (a Mackie note on the DAW port) is one
            hub.handle (host, Maps::kOxygen, play, 3, 2, 0);
            expect (hub.hasControlArrived());
            expect (hub.getMapStatusVersion() != version);
        }

        beginTest ("Learn this keyboard stops when the profile's layout changes or its profile goes to another keyboard");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            send (hub, host, 40, 10);   // F1 taken
            expectEquals (hub.getMapLearnStep(), 1);
            hub.setLayout (0, KeyboardLayouts::kMiniLab37);
            expect (! hub.isMapLearning(), "the steps were the Oxygen's controls");
            expectEquals (hub.finishMapLearn(), -1);
            expectEquals (hub.getMapCount(), 1, "no map of mixed-up controls");

            KeyboardHub full;   // every profile in use: a fifth keyboard takes the oldest one's
            for (uint32_t d = 1; d <= (uint32_t) KeyboardHub::kMaxKeyDevices; ++d)
                full.attachDevice (100 + d, KeyboardLayouts::kOxygen49);
            expect (full.beginMapLearn (0));
            expectEquals (full.attachDevice (200, KeyboardLayouts::kGeneric), 0);
            expect (! full.isMapLearning (0));
            expectEquals (full.getMapLearnStepCount(), 0);
        }

        beginTest ("Learn this keyboard says why a performance controller (sustain, mod wheel) is not taken");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            expect (hub.mapLearnRefusal().isEmpty());
            send (hub, host, 64, 127);   // a fader this preset has on CC 64
            expectEquals (hub.getMapLearnStep(), 0, "never taken: the pedal stays the instrument's");
            expectEquals (hub.mapLearnRefusal(), juce::String ("CC 64 (sustain pedal) is a performance controller: it stays with "
                                                                "the instrument - Skip this control"));
            send (hub, host, 1, 30);
            expect (hub.mapLearnRefusal().startsWith ("CC 1 (mod wheel)"), hub.mapLearnRefusal());
            send (hub, host, 40, 10);    // the next message a step takes clears it
            expectEquals (hub.getMapLearnStep(), 1);
            expect (hub.mapLearnRefusal().isEmpty());
            expectEquals (hub.mapLearnCheck(), juce::String ("F1: CC 40"));
            send (hub, host, 64, 127);
            hub.mapLearnSkip();
            expect (hub.mapLearnRefusal().isEmpty(), "Skip moves on");
            hub.cancelMapLearn();
            expect (hub.mapLearnRefusal().isEmpty());
        }

        beginTest ("the map status while a control two presets share moves: what settles it, not \"move fader 1\"");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expectEquals (hub.mapStatus(), Maps::kUnknown);
            send (hub, host, 33, 64);    // the Dec 14 preset's F1, the Dec 5 preset's K2
            expectEquals (hub.getPreset(), -1);
            expect (! hub.isMapRecognised());
            expectEquals (hub.mapStatus(), Maps::kShared);
            auto version = hub.getMapStatusVersion();
            send (hub, host, 34, 64);
            expectEquals (hub.mapStatus(), Maps::kShared);
            expectEquals ((juce::int64) hub.getMapStatusVersion(), (juce::int64) version, "unchanged: nothing to show again");
            send (hub, host, 99, 64);    // a control no map knows: another preset altogether
            expectEquals (hub.mapStatus(), Maps::kUnknown);
            expect (hub.getMapStatusVersion() != version);
            send (hub, host, 33, 64);    // never settles it, whatever came before
            expectEquals (hub.getPreset(), -1);
            expectEquals (hub.mapStatus(), Maps::kShared);
            hub.setPreset (-1);          // Auto, found again: nothing moved yet
            expectEquals (hub.mapStatus(), Maps::kUnknown);
            send (hub, host, 33, 64);
            send (hub, host, 49, 127);   // what the status asks for settles it
            expect (hub.isMapRecognised());
            expectEquals (hub.mapStatus(), Maps::kDec14Found);
        }

        beginTest ("a control relearned onto another's CC leaves that one unbound: the maps still switch both ways, and the status names what still settles them");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            send (hub, host, 20, 64);
            expectEquals (hub.getPreset(), 0);
            hub.beginControlLearn (control ("K8"));
            send (hub, host, 31, 64);    // K1's CC: K8 takes it and K1 is left unbound (map 0 no longer binds every control)
            expectEquals ((int) hub.getControl (control ("K8")).binding.number, 31);
            expect (hub.getControl (control ("K1")).binding.type == KeyBinding::None);
            // the keyboard on the Dec 14 preset: an unmeasured fader keeps the map, a fader button switches
            send (hub, host, 35, 64);
            expectEquals (hub.getPreset(), 0);
            send (hub, host, 49, 127, 1000);
            send (hub, host, 49, 0, 1100);
            expectEquals (hub.getPreset(), 1);
            // back on the Dec 5 preset: K8 (CC 31 now, the Dec 5 map's alone) switches back
            send (hub, host, 31, 64);
            expectEquals (hub.getPreset(), 0);
            expectEquals (hub.mapStatus(), Maps::kDec5Found);
            // K1 relearned onto CC 49 (the Dec 14 preset's B1): B1 no longer tells the maps apart, B2 still does
            hub.beginControlLearn (control ("K1"));
            send (hub, host, 49, 64);
            expectEquals ((int) hub.getControl (control ("K1")).binding.number, 49);
            expectEquals (hub.mapStatus(), juce::String ("Oxygen 49: full map (Dec 5 preset), found automatically - if that is wrong, "
                                                         "press the button under fader 2 or pick the map in Keys > Pads & mapping"));
            send (hub, host, 49, 127, 2000);
            expectEquals (hub.getPreset(), 0, "CC 49 is on both maps now");
            send (hub, host, 50, 127, 3000);
            expectEquals (hub.getPreset(), 1, "B2 (CC 50) is still the Dec 14 map's alone");
            send (hub, host, 15, 14, 4000);
            expectEquals (hub.getPreset(), 0, "and the Dec 5 preset's B2 the Dec 5 map's");
        }

        beginTest ("a lone learned button that sends the same value on press and release still presses");
        {
            KeyboardHub hub;
            LogHost host;
            attached (hub, host);
            expect (hub.beginMapLearn());
            for (int s = 0; s < 16; ++s)   // F1-F9 and B1-B7 keep what they had
                hub.mapLearnSkip();
            expectEquals (hub.getMapLearnControl(), control ("B8"));
            send (hub, host, 24, 0);       // the Dec 5 preset's B8: CC 24 value 0, once on press, once on release
            send (hub, host, 24, 0);
            expectEquals (hub.getMapLearnStep(), 17, "the second message is its release, not B9");
            expectEquals (hub.finishMapLearn ("B8 only"), 2);
            const auto b8 = hub.getControl (control ("B8")).binding;
            expect (b8.type == KeyBinding::CC && b8.number == 24 && b8.value == 0, "a paired button keeps its value");
            expect (host.buttons.empty());
            send (hub, host, 24, 0, 1000);
            send (hub, host, 24, 0, 1100);
            expect (host.buttons == std::vector<int> { 8, -8 }, "B8 pressed and released");
        }
    }
};

KeyboardLearnTest keyboardLearnTest;

//==============================================================================
/** Arturia KeyStep 37 mk2 and the original KeyStep: port names, CC banks, MMC SysEx, strips, tap / hold. */
class KeyStepMapsTest : public juce::UnitTest
{
public:
    KeyStepMapsTest() : juce::UnitTest ("KeyStepMaps", kCategory) {}

    static constexpr uint32_t kDev = 77;
    static void send (KeyboardHub& hub, KeyboardHost& host, uint8_t a, uint8_t b, uint8_t c, uint32_t timeMs = 0)
    {
        const uint8_t m[3] { a, b, c };
        hub.handle (host, kDev, m, 3, 1, timeMs);
    }
    static void mmc (KeyboardHub& hub, KeyboardHost& host, uint8_t command, bool viaPush = false)
    {
        const uint8_t m[6] { 0xf0, 0x7f, 0x7f, 0x06, command, 0xf7 };
        if (viaPush)
        {
            hub.push (kDev, m, 6, 1);
            hub.process (host);
        }
        else
            hub.handle (host, kDev, m, 6, 1, 0);
    }
    static int control (int layout, const char* name) { return KeyboardLayouts::get (layout).find (name); }

    void runTest() override
    {
        using namespace KeyboardLayouts;
        beginTest ("port names: KeyStep 37 vs the original vs KeyStep Pro; Oxygen and MiniLab unchanged");
        {
            expectEquals (forDeviceName ("KeyStep 37"), kKeyStep37);
            expectEquals (forDeviceName ("Arturia KeyStep 37"), kKeyStep37);
            expectEquals (forDeviceName ("MIDIIN2 (KeyStep 37 MIDI)"), kKeyStep37);
            expectEquals (forDeviceName ("keystep37"), kKeyStep37);
            expectEquals (forDeviceName ("KeyStep"), kKeyStep);
            expectEquals (forDeviceName ("Arturia KeyStep 32"), kKeyStep);
            expectEquals (forDeviceName ("Arturia KeyStep"), kKeyStep);
            expectEquals (forDeviceName ("KeyStep Pro"), kGeneric);
            expectEquals (forDeviceName ("Arturia KeyStepPro"), kGeneric);
            expectEquals (forDeviceName ("Oxygen 49"), kOxygen49);
            expectEquals (forDeviceName ("Minilab37 MIDI"), kMiniLab37);
            expectEquals (forDeviceName ("Some USB Keyboard"), kGeneric);
            expect (! get (kKeyStep37).hasPads() && ! get (kKeyStep).hasPads());
        }

        beginTest ("KeyStep 37: CC to target in each of the 4 banks");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("ladder-bass"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kDev, kKeyStep37);
            hub.process (host);
            struct Row { const char* name; int cc; KeyTarget target; int param; };
            static const Row rows[16] {
                { "A1", 16, KeyTarget::TrackVolume, 0 }, { "A2", 17, KeyTarget::TrackVolume, 1 },
                { "A3", 18, KeyTarget::TrackVolume, 2 }, { "A4", 19, KeyTarget::TrackVolume, 3 },
                { "B1", 74, KeyTarget::Macro, 0 }, { "B2", 71, KeyTarget::Macro, 1 },
                { "B3", 76, KeyTarget::Macro, 2 }, { "B4", 77, KeyTarget::Macro, 3 },
                { "C1", 73, KeyTarget::Macro, 4 }, { "C2", 75, KeyTarget::SelectedTrackPan, 0 },
                { "C3", 97, KeyTarget::SelectedTrackVolume, 0 }, { "C4", 72, KeyTarget::MasterVolume, 0 },
                { "D1", 80, KeyTarget::TrackVolume, 4 }, { "D2", 81, KeyTarget::TrackVolume, 5 },
                { "D3", 82, KeyTarget::TrackVolume, 6 }, { "D4", 83, KeyTarget::TrackVolume, 7 } };
            for (const auto& r : rows)
            {
                const auto k = hub.getControl (control (kKeyStep37, r.name));
                expect (k.target == r.target && k.param == r.param, r.name);
                expectEquals ((int) k.binding.number, r.cc, r.name);
            }
            // bank A knob 3 = track 3 volume (soft takeover: picked up at 0, then follows)
            send (hub, host, 0xb0, 18, 0);
            send (hub, host, 0xb0, 18, 90);
            expectWithinAbsoluteError (host.values[2], 90.0f / 127.0f, 1.0e-6f);
            // bank B knob 1 = the instrument's macro 1
            auto* bass = host.instruments[0].get();
            send (hub, host, 0xb0, 74, (uint8_t) std::lround (bass->getMacro (0) * 127.0f));
            send (hub, host, 0xb0, 74, 127);
            expectWithinAbsoluteError (bass->getMacro (0), 1.0f, 1.0e-6f);
            // bank D knob 1 = track 5 volume
            send (hub, host, 0xb0, 80, 0);
            send (hub, host, 0xb0, 80, 50);
            expectWithinAbsoluteError (host.values[4], 50.0f / 127.0f, 1.0e-6f);
            expectEquals (host.boardMessages, 0);
        }

        beginTest ("KeyStep 37: touch strips and notes play the instrument; clock / start / stop dropped");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kDev, kKeyStep37);
            hub.process (host);
            send (hub, host, 0x90, 60, 100);
            expectEquals (host.instruments[0]->activeVoices(), 1);
            send (hub, host, 0xe0, 0, 100);
            expectEquals (hub.getPitchBend(), 100 << 7);
            send (hub, host, 0xb0, 1, 77);
            expectEquals (hub.getModWheel(), 77);
            expectEquals (host.boardMessages, 0);
            expect (host.actions.empty());
            for (uint8_t rt : { (uint8_t) 0xf8, (uint8_t) 0xfa, (uint8_t) 0xfb, (uint8_t) 0xfc })
            {
                hub.handle (host, kDev, &rt, 1, 1, 0);
                hub.push (kDev, &rt, 1, 1);
            }
            hub.process (host);
            expect (host.actions.empty());
            expectEquals (host.instruments[0]->activeVoices(), 1);
        }

        beginTest ("original KeyStep: no knob / fader targets; strips are never re-purposed");
        {
            const auto& l = get (kKeyStep);
            for (int c = 0; c < l.numControls; ++c)
                expect (l.controls[(size_t) c].kind == KeyControlKind::Button, l.controls[(size_t) c].name);
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kDev, kKeyStep);
            hub.process (host);
            send (hub, host, 0xe0, 0, 100);
            expectEquals (hub.getPitchBend(), 100 << 7);
            send (hub, host, 0xb0, 1, 77);
            expectEquals (hub.getModWheel(), 77);
            send (hub, host, 0x90, 60, 100);   // sequencer / arpeggiator notes are notes
            expectEquals (host.instruments[0]->activeVoices(), 1);
            expect (host.actions.empty());
            expectEquals (host.boardMessages, 0);
            for (uint8_t rt : { (uint8_t) 0xf8, (uint8_t) 0xfa, (uint8_t) 0xfb, (uint8_t) 0xfc })
            {
                hub.handle (host, kDev, &rt, 1, 1, 0);
                hub.push (kDev, &rt, 1, 1);
            }
            hub.process (host);
            expect (host.actions.empty());
        }

        beginTest ("original KeyStep: MMC SysEx reaches the actions, also through the hub queue");
        {
            KeyboardHub hub;
            FakeHost host;
            hub.attachDevice (kDev, kKeyStep);
            hub.process (host);
            mmc (hub, host, 0x06);   // Record strobe
            mmc (hub, host, 0x02);   // Play
            mmc (hub, host, 0x01);   // Stop
            mmc (hub, host, 0x03);   // Deferred Play
            mmc (hub, host, 0x07);   // Record Exit
            expectEquals ((int) host.actions.size(), 5);
            if (host.actions.size() == 5)
            {
                expect (host.actions[0] == Action::Cycle && host.actions[1] == Action::PlayStopAll && host.actions[2] == Action::StopAll
                        && host.actions[3] == Action::PlayStopAll && host.actions[4] == Action::Cycle);
            }
            host.actions.clear();
            mmc (hub, host, 0x01, true);   // survives the hub's queue (push -> process)
            mmc (hub, host, 0x02, true);
            expect (host.actions.size() == 2 && host.actions[0] == Action::StopAll && host.actions[1] == Action::PlayStopAll);
            host.actions.clear();
            mmc (hub, host, 0x09);          // an MMC command no button uses
            expect (host.actions.empty());
            expectEquals (host.boardMessages, 0);
            // the engine path: pushKeyboardMidi -> the same
            Rig r;
            r.engine->keyboardHub().attachDevice (kDev, kKeyStep);
            r.block (64);
            r.engine->setTrackInstrument (0, createInstrument (presetIndex ("grand")));
            r.block (64);
            const uint8_t rec[6] { 0xf0, 0x7f, 0x7f, 0x06, 0x06, 0xf7 };
            r.engine->pushKeyboardMidi (kDev, rec, 6);
            r.run (4800);
            expect (r.state (0, 0) == ClipState::Recording, "Record (MMC) starts the selected slot");
            const uint8_t stop[6] { 0xf0, 0x7f, 0x7f, 0x06, 0x01, 0xf7 };
            r.engine->pushKeyboardMidi (kDev, stop, 6);
            r.run (4800);
            expect (! r.engine->transport().running.load() || r.state (0, 0) != ClipState::Recording);
        }

        beginTest ("original KeyStep: CC transport mode by MIDI learn; MMC is re-learnable too");
        {
            KeyboardHub hub;
            FakeHost host;
            hub.attachDevice (kDev, kKeyStep);
            hub.process (host);
            const auto play = control (kKeyStep, "Play");
            hub.beginControlLearn (play);
            send (hub, host, 0xb0, 118, 127);
            expectEquals (hub.getControlLearn(), -1);
            expect (hub.getControl (play).binding.type == KeyBinding::CC && hub.getControl (play).binding.number == 118);
            send (hub, host, 0xb0, 118, 127);
            expect (host.actions.size() == 1 && host.actions[0] == Action::PlayStopAll);
            mmc (hub, host, 0x02);   // no longer bound to MMC
            expectEquals ((int) host.actions.size(), 1);
            hub.beginControlLearn (play);
            mmc (hub, host, 0x03);   // learn from MMC again
            expect (hub.getControl (play).binding.type == KeyBinding::Mmc);
            mmc (hub, host, 0x02);
            expectEquals ((int) host.actions.size(), 2);
            KeyboardHub restored;
            restored.fromVar (hub.toVar());
            expect (restored.getControl (play).binding.type == KeyBinding::Mmc);
            expect (restored.getControl (control (kKeyStep, "Rec")).binding.type == KeyBinding::Mmc);
        }

        beginTest ("original KeyStep: Hold = CC 102, tap = next track, hold = undo at 0.6 s, CC 64 stays sustain");
        {
            KeyboardHub hub;
            FakeHost host;
            host.instruments[0] = createInstrument (presetIndex ("grand"));
            host.instruments[0]->prepare (kRate, 512);
            hub.attachDevice (kDev, kKeyStep);
            hub.process (host);
            const auto hold = control (kKeyStep, "Hold");
            expect (hub.getControl (hold).target == KeyTarget::Action && hub.getControl (hold).param == (int) Action::NextTrackOrNew);
            expectEquals ((int) hub.getControl (hold).binding.number, 102);
            // a tap: nothing on the press, next track on the release
            send (hub, host, 0xb0, 102, 127, 1000);
            expect (host.actions.empty());
            hub.checkHolds (host, 1300);
            expect (host.actions.empty());
            send (hub, host, 0xb0, 102, 0, 1400);
            expect (host.actions.size() == 1 && host.actions[0] == Action::NextTrackOrNew);
            hub.checkHolds (host, 5000);   // nothing pending any more
            expectEquals ((int) host.actions.size(), 1);
            host.actions.clear();
            // a hold: Undo once, at the threshold; the release does nothing
            send (hub, host, 0xb0, 102, 127, 2000);
            hub.checkHolds (host, 2599);
            expect (host.actions.empty());
            hub.checkHolds (host, 2600);
            expect (host.actions.size() == 1 && host.actions[0] == Action::Undo);
            hub.checkHolds (host, 3500);
            expectEquals ((int) host.actions.size(), 1);
            send (hub, host, 0xb0, 102, 0, 4000);
            expectEquals ((int) host.actions.size(), 1);
            expectEquals (host.boardMessages, 0);
            // CC 64 is sustain: the instrument, never the button
            send (hub, host, 0x90, 60, 100);
            send (hub, host, 0xb0, 64, 127);
            send (hub, host, 0x80, 60, 0);
            expectEquals (host.instruments[0]->activeVoices(), 1, "sustained");
            send (hub, host, 0xb0, 64, 0);
            expectEquals ((int) host.actions.size(), 1);
            // learning Hold never takes CC 64; another CC is taken, and 102 goes free
            host.actions.clear();
            hub.beginControlLearn (hold);
            send (hub, host, 0xb0, 64, 127);
            expectEquals (hub.getControlLearn(), hold);
            send (hub, host, 0xb0, 85, 127);
            expectEquals (hub.getControlLearn(), -1);
            expectEquals ((int) hub.getControl (hold).binding.number, 85);
            send (hub, host, 0xb0, 85, 127, 6000);
            send (hub, host, 0xb0, 85, 0, 6100);
            expect (host.actions.size() == 1 && host.actions[0] == Action::NextTrackOrNew);
            // re-targetable: its tap follows the chosen action, the hold stays Undo
            auto k = hub.getControl (hold);
            k.param = (int) Action::Redo;
            hub.setControl (hold, k);
            host.actions.clear();
            send (hub, host, 0xb0, 85, 127, 7000);
            send (hub, host, 0xb0, 85, 0, 7100);
            expect (host.actions.size() == 1 && host.actions[0] == Action::Redo);
        }

        beginTest ("NextTrackOrNew: next, wrap, at most one new empty track, none while an empty one waits");
        {
            Rig r (48000.0, 20.0, 0, 2);
            r.post (Command::Type::SetQuantize, 0, 0, (int64_t) Quantize::Off);
            r.block (64);
            const auto sel = [&] { return r.engine->transport().selectedTrack.load(); };
            const auto tracks = [&] { return r.engine->transport().numTracks.load(); };
            expectEquals (sel(), 0);
            expectEquals (tracks(), 2);
            r.engine->postAction (Action::NextTrackOrNew);
            r.run (64);
            expectEquals (sel(), 1);
            r.engine->postAction (Action::NextTrackOrNew);   // the last track is empty: wraps, adds nothing
            r.run (64);
            expectEquals (sel(), 0);
            expectEquals (tracks(), 2);
            // record something on the last track: past it, one new empty track
            r.engine->postAction (Action::CycleTrack2);   // selects track 2 and records
            r.run (4800);
            r.engine->postAction (Action::CycleTrack2);
            r.run (4800);
            expect (r.state (1, 0) != ClipState::Empty);
            expectEquals (sel(), 1);
            r.engine->postAction (Action::NextTrackOrNew);
            r.run (64);
            expectEquals (tracks(), 3);
            expectEquals (sel(), 2);
            r.engine->postAction (Action::NextTrackOrNew);   // empty last track: wraps to 1, no second new track
            r.run (64);
            expectEquals (tracks(), 3);
            expectEquals (sel(), 0);
            r.engine->postAction (Action::NextTrackOrNew);
            r.engine->postAction (Action::NextTrackOrNew);
            r.run (64);
            expectEquals (sel(), 2);
            r.engine->postAction (Action::NextTrackOrNew);
            r.run (64);
            expectEquals (tracks(), 3);
            expectEquals (sel(), 0);
        }
    }
};

//==============================================================================
class InstrumentTrackTest : public juce::UnitTest
{
public:
    InstrumentTrackTest() : juce::UnitTest ("InstrumentTrack", kCategory) {}

    void runTest() override
    {
        beginTest ("live MIDI preserves a strike inside the buffer and compensates the collection and output delays");
        for (const int offset : { 17, 201 })
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };
            r.engine->setTrackInstrument (0, createInstrument (presetIndex ("ep-tine")));
            r.post (Command::Type::SetDeviceLatency, 0, 0, 300, 256.0, 100);
            r.post (Command::Type::SetQuantize, 0, 0, (int) Quantize::Off);
            r.block (64);
            r.cycle (0, 0);
            r.run (2048);
            const auto blockStart = r.pos();
            const auto now = juce::Time::getHighResolutionTicks();
            const auto tickRate = (double) juce::Time::getHighResolutionTicksPerSecond();
            const uint8_t on[] { 0x90, 60, 100 };
            r.engine->keyboardHub().push (3, on, 3, 1, now - (int64_t) std::llround ((256 - offset) * tickRate / kRate));
            r.engine->process (nullptr, 0, nullptr, 0, 256, nullptr, now);
            r.run (4800);
            r.cycle (0, 0);
            r.run (1024);
            const auto clip = r.copyClip (0, 0);
            const auto expected = blockStart - 256 + offset - 100 - r.anchor (0, 0);
            // the held key still rings at the close: it rings on into the loop start (its tail),
            // so the strike is looked for past that, after 64 silent samples
            const auto from = (int64_t) std::max<int64_t> (0, expected - 64);
            const auto onset = std::find_if (clip.begin() + from, clip.end(), [] (float v) { return std::abs (v) > 1.0e-5f; });
            const auto frame = std::distance (clip.begin(), onset);
            expect (frame >= expected && frame <= expected + 8,
                    "recorded key at " + juce::String (frame) + " expected " + juce::String (expected));
        }

        beginTest ("recording an instrument track makes a stereo loop, shifted by output latency only");
        {
            Rig r;
            r.source = [] (int64_t, int) { return 0.0f; };   // silent audio inputs
            r.engine->setTrackInstrument (0, createInstrument (presetIndex ("ep-tine")));
            r.post (Command::Type::SetDeviceLatency, 0, 0, 300, 0.0, 100);
            r.post (Command::Type::SetQuantize, 0, 0, (int64_t) Quantize::Off);
            r.block (64);
            r.cycle (0, 0);
            r.run (4800);
            expect (r.state (0, 0) == ClipState::Recording);
            const auto struck = r.pos();
            uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 };
            r.engine->pushKeyboardMidi (3, on, 3);
            r.run (24000);
            r.engine->pushKeyboardMidi (3, off, 3);
            r.run (96000);   // the release has died away: nothing rings on into the loop start
            r.cycle (0, 0);
            r.run (4800);
            expect (r.state (0, 0) == ClipState::Playing);
            expectEquals (r.slot (0, 0).channels.load(), 2);
            const auto left = r.copyClip (0, 0, 0);
            int64_t onset = -1;
            for (size_t i = 0; i < left.size() && onset < 0; ++i)
                if (std::abs (left[i]) > 1.0e-5f)
                    onset = (int64_t) i;
            const auto expected = struck - 100 - r.anchor (0, 0);
            expect (onset >= expected && onset <= expected + 8,
                    "onset " + juce::String (onset) + " expected " + juce::String (expected));
            double sum = 0.0;
            for (auto v : left) sum += (double) v * v;
            expectGreaterThan (std::sqrt (sum / (double) left.size()), 1.0e-3);
        }

        beginTest ("a song instrument records stereo keys alongside an independent mono input");
        {
            Rig r;
            auto& engine = *r.engine;
            r.source = [] (int64_t, int input) { return input == 0 ? 0.25f : -0.5f; };
            engine.setNumSongTracks (2);
            engine.setSongTrackInput (0, 0, false);
            engine.setSongTrackInput (1, 1, false);
            engine.setSongInstrumentPreset (1, presetIndex ("ep-tine"));
            engine.setTrackInstrument (0, createInstrument (presetIndex ("ep-tine")));
            engine.setAppMode (AppMode::Song);
            engine.setSelectedSongTrack (0);
            engine.setSongArmMask (3);
            r.post (Command::Type::SetDeviceLatency, 0, 0, 300, 0.0, 100);
            r.block (64);
            expect (engine.startSongRecordMask (3));
            r.run (512);
            const uint8_t on[3] { 0x90, 60, 100 }, off[3] { 0x80, 60, 0 };
            engine.pushKeyboardMidi (3, on, 3);
            r.run (12000);
            expect (engine.getTrackInstrument (0)->activeVoices() == 0, "the loop instrument did not double the note");
            engine.pushKeyboardMidi (3, off, 3);
            r.run (512);
            engine.stopSongRecord();
            r.run (1024);
            SongRecording mic, keys;
            expect (engine.pollSongRecording (mic) && engine.pollSongRecording (keys));
            expect (mic.take != nullptr && keys.take != nullptr);
            if (mic.take != nullptr && keys.take != nullptr)
            {
                expectEquals (mic.songTrack, 0);
                expectEquals (keys.songTrack, 1);
                expectEquals (mic.take->numChannels(), 1);
                expectEquals (keys.take->numChannels(), 2);
                expectEquals (mic.start, keys.start);
                expectEquals (mic.take->length(), keys.take->length());
                expect (mic.take->length() > 12000);
                const auto& audio = mic.take->channels.front();
                const auto& sound = keys.take->channels.front();
                expect (std::all_of (audio.begin(), audio.end(), [] (float v) { return std::abs (v - 0.25f) < 0.001f; }));
                const auto onset = std::find_if (sound.begin(), sound.end(), [] (float v) { return std::abs (v) > 1.0e-5f; });
                const auto frame = std::distance (sound.begin(), onset);
                expect (frame >= 412 && frame <= 420, "only output latency shifts the note at frame 512");
                expect (! sound.empty() && std::abs (sound.front()) < 1.0e-5f, "the previous audio input is silent");
            }
            engine.setSongInstrumentPreset (1, -1);
            expect (! engine.songInputIsStereo (1));
            expectEquals (engine.songTrackParams (1).inputChannel.load(), 1);
            expectEquals (r.callbackAllocations, 0LL);
        }

        beginTest ("Song saves the instrument by id and retains the physical input for switching back");
        {
            Rig r;
            ProjectInfo project;
            project.songTracks.push_back (ProjectIO::makeSongTrack (0, "Keys"));
            project.songTracks[0].instrumentPreset = presetIndex ("ep-tine");
            project.songTracks[0].settings.inputChannel = 1;
            ProjectIO::installSongTracks (*r.engine, project);
            r.block (64);
            const auto folder = juce::File::createTempFile ("-song-instrument");
            juce::String error;
            expect (ProjectIO::save (*r.engine, project, folder, error), error);
            ProjectIO::resetMixer (*r.engine);
            expect (r.engine->getSongInstrument (0) == nullptr);
            ProjectInfo restored;
            expect (ProjectIO::load (*r.engine, restored, folder, error), error);
            r.block (64);
            const auto* sound = r.engine->getSongInstrument (0);
            expect (sound != nullptr && sound->getPresetIndex() == presetIndex ("ep-tine"));
            expectEquals (r.engine->songTrackParams (0).inputChannel.load(), 1);
            expect (folder.deleteRecursively());
        }

        beginTest ("project JSON round trip keeps preset, macros and MIDI input");
        {
            Rig r;
            ProjectInfo info;
            int created = -1;
            juce::String error;
            expect (InstrumentTracks::addInstrumentTrack (*r.engine, info, presetIndex ("ladder-bass"), created, error));
            r.block (64);
            r.engine->getTrackInstrument (created)->setMacro (2, 0.9f);
            info.trackMidiInputs[(size_t) created] = "Oxygen 49";
            const auto v = InstrumentTracks::toVar (*r.engine, info, created);
            InstrumentTracks::fromVar (*r.engine, info, 0, v);
            auto* copy = r.engine->getTrackInstrument (0);
            expect (copy != nullptr && copy->getPresetIndex() == presetIndex ("ladder-bass"));
            expectWithinAbsoluteError (copy->getMacro (2), 0.9f, 1.0e-6f);
            expectEquals ((int64_t) r.engine->getTrackMidiInput (0), (int64_t) midiDeviceId ("Oxygen 49"));
            bool amp = false;
            for (const auto& slot : info.trackFx[(size_t) created])
                amp = amp || ((slot.type == FxType::Amp || slot.type == FxType::Cab) && ! slot.bypassed);
            expect (! amp, "no guitar amp / cab on an instrument track");
            expect (isTrackChain (info.trackFx[(size_t) created]), "instrument tracks carry the fixed track chain");
        }

        beginTest ("no allocation in the callback with instrument tracks playing");
        {
            Rig r;
            r.sizes = { 1, 32, 64, 128, 333, 512, 1024 };
            juce::Random rng (99);
            for (int step = 0; step < 300; ++step)
            {
                const auto t = rng.nextInt (4);
                switch (rng.nextInt (8))
                {
                    case 0: r.engine->setTrackInstrument (t, rng.nextInt (4) == 0 ? nullptr
                                                          : createInstrument (rng.nextInt (InstrumentPresets::count()))); break;
                    case 1: case 2: r.cycle (t, rng.nextInt (3)); break;
                    case 3: r.post (Command::Type::Select, t, 0); break;
                    default:
                    {
                        const uint8_t on[3] { (uint8_t) (rng.nextBool() ? 0x90 : 0x99), (uint8_t) (30 + rng.nextInt (60)), 100 };
                        const uint8_t cc[3] { 0xb0, (uint8_t) (rng.nextBool() ? 64 : 12 + rng.nextInt (8)), (uint8_t) rng.nextInt (128) };
                        r.engine->pushKeyboardMidi (4, on, 3);
                        r.engine->pushKeyboardMidi (4, cc, 3);
                        break;
                    }
                }
                r.run (512);
            }
            expectEquals (r.callbackAllocations, 0LL);
        }
    }
};

//==============================================================================
class MidiDeviceGroupsTest : public juce::UnitTest
{
public:
    MidiDeviceGroupsTest() : juce::UnitTest ("MidiDeviceGroups", kCategory) {}

    void runTest() override
    {
        beginTest ("the FBV's four Windows ports are one board; keyboards group too");
        std::vector<MidiDevices::Port> ports {
            { "FBV Shortboard Mk II", true, true },
            { "MIDIIN2 (FBV Shortboard Mk II)", true, true },
            { "MIDIIN3 (FBV Shortboard Mk II)", true, true },
            { "MIDIIN4 (FBV Shortboard Mk II)", true, false },
            { "Oxygen 49", true, true },
            { "MIDIIN2 (Oxygen 49)", true, true },
        };
        const auto groups = MidiDevices::group (ports);
        expectEquals ((int) groups.size(), 2);
        expect (groups[0].board && groups[0].name == "FBV Shortboard MkII");
        expectEquals (groups[0].ports.size(), 4);
        expect (groups[0].connected());
        expect (! groups[1].board && groups[1].name == "Oxygen 49");
        expectEquals (groups[1].ports.size(), 2);
        expect (midiDeviceId (MidiDevices::groupKey ("MIDIIN2 (Oxygen 49)")) == midiDeviceId ("Oxygen 49"));
    }
};

//==============================================================================
class InstrumentCpuTest : public juce::UnitTest
{
public:
    InstrumentCpuTest() : juce::UnitTest ("InstrumentCpu", kCategory) {}

    void runTest() override
    {
        beginTest ("per-block cost at 32 / 64 / 128 samples, 8 and 16 voices");
        const juce::ScopedNoDenormals noDenormals;
        std::cout << "\n  preset              voices    32 smp    64 smp   128 smp   (% of the block's real time at 48 kHz)\n";
        float worstPiano64 = 0.0f, worst64 = 0.0f;
        for (int p = 0; p < InstrumentPresets::count(); ++p)
        {
            const auto& info = InstrumentPresets::get (p);
            for (int voices : { 8, 16 })
            {
                juce::String line = juce::String (info.name).paddedRight (' ', 20) + juce::String (voices).paddedLeft (' ', 6);
                for (int block : { 32, 64, 128 })
                {
                    Player player (p, block);
                    auto strike = [&]
                    {
                        for (int v = 0; v < voices; ++v)
                            player.on (info.engine == InstrumentEngine::Pads ? kPadNoteBase + v % 10 : 36 + v * 3, 100);
                    };
                    strike();
                    player.render (2400);
                    const int blocks = (int) (0.25 * kRate) / block;
                    float* ch[] { player.left.data(), player.right.data() };
                    const auto start = std::chrono::steady_clock::now();
                    for (int b = 0; b < blocks; ++b)
                    {
                        if (info.engine == InstrumentEngine::Pads && b % 64 == 0)
                            strike();
                        player.instrument->process (ch, 2, block);
                    }
                    const auto seconds = std::chrono::duration<double> (std::chrono::steady_clock::now() - start).count();
                    const auto percent = (float) (100.0 * seconds / ((double) blocks * block / kRate));
                    line << juce::String (percent, 2).paddedLeft (' ', 9) << "%";
                    if (block == 64)
                    {
                        worst64 = std::max (worst64, percent);
                        if (info.engine == InstrumentEngine::Piano && voices == 16)
                            worstPiano64 = std::max (worstPiano64, percent);
                    }
                }
                std::cout << "  " << line << "\n";
            }
        }
        std::cout << std::endl;
#if ! JUCE_DEBUG
        expectLessThan (worstPiano64, 25.0f, "full piano, 16 voices, 64-sample block");
        expectLessThan (worst64, 50.0f, "every preset, 16 voices, 64-sample block");
#endif
    }
};

InstrumentSoundsTest instrumentSoundsTest;
InstrumentVoicesTest instrumentVoicesTest;
KeyboardRoutingTest keyboardRoutingTest;
OxygenMkvMapTest oxygenMkvMapTest;
KeyStepMapsTest keyStepMapsTest;
InstrumentTrackTest instrumentTrackTest;
MidiDeviceGroupsTest midiDeviceGroupsTest;
InstrumentCpuTest instrumentCpuTest;
} // namespace
