#include "Project.h"
#include "VocalStyles.h"
#include "ProjectState.h"
#include <unordered_set>
#include "LoopStack.h"
#include "MidiTakes.h"
#include "SongModel.h"
#include "FxStackJson.h"
#include "InstrumentTracks.h"
#include "SceneState.h"
#include "ProjectMigration.h"
#include "../engine/Resampler.h"
#include "../engine/VolumeLaw.h"

#include <new>

namespace lm
{
ProjectInfo::ProjectInfo()
{
    for (int t = 0; t < kMaxTracks; ++t)
        trackNames[(size_t) t] = "Track " + juce::String (t + 1);
    for (int s = 0; s < kMaxScenes; ++s)
        sceneNames[(size_t) s] = "Scene " + juce::String (s + 1);
    for (int i = 0; i < kMixerBusCount; ++i)
        busNames[(size_t) i] = "Bus " + juce::String (i + 1);
    inputFx = trackChain();        // the whole chain loaded, all off
    trackFx.fill (trackChain());
}

void ProjectInfo::setPlaybackFx (Engine& engine, int track, FxStackConfig stack)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    const auto scene = SceneStates::follow (engine, *this);
    playbackFx[(size_t) track] = std::move (stack);
    engine.setScenePlaybackFx (track, scene, playbackFx[(size_t) track]);
}

void ProjectInfo::setVocalFx (Engine& engine, int track, bool on)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    auto& stack = vocalFx[(size_t) track];
    if (on && stack.empty())
        stack = vocalChain();
    applyFxStack (engine, MixerStripKind::Track, track);   // the chain is there before the switch
    engine.trackParams (track).vocalFx.store (on);
}

void ProjectInfo::setVocalStack (Engine& engine, int track, const FxStackConfig& stack, const juce::String& style)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    vocalFx[(size_t) track] = toVocalChain (stack);
    vocalStyle[(size_t) track] = style;
    setVocalFx (engine, track, true);
}

void ProjectInfo::resetVocals (Engine& engine, int track)
{
    if (track < 0 || track >= kMaxTracks)
        return;
    takeLiveVocals (engine);
    const auto& style = VocalStyles::original (vocalStyle[(size_t) track].toRawUTF8(), vocalFx[(size_t) track]);
    setVocalStack (engine, track, style.stack, style.name);
    engine.clearVocoderKeys (track);
}

void ProjectInfo::takeLiveVocals (const Engine& engine)
{
    for (int t = 0; t < kMaxTracks; ++t)
        if (! vocalFx[(size_t) t].empty() && engine.recordsVocals (t))
            vocalFx[(size_t) t] = ProjectIO::withLiveSettings (vocalFx[(size_t) t], engine.getVocalChain (t));
}

void ProjectInfo::applyFxStack (Engine& engine, MixerStripKind kind, int index) const
{
    using GetChain = InputProcessor* (Engine::*) (int) const noexcept;
    using SetChain = void (Engine::*) (int, std::unique_ptr<InputProcessor>);
    const auto apply = [&] (const auto& stacks, GetChain get, SetChain set)
    {
        if (index < 0 || (size_t) index >= stacks.size())
            return;
        const auto& config = stacks[(size_t) index];
        auto* chain = (engine.*get) (index);
        if (config.empty() && chain == nullptr)
            return;
        if (auto* stack = dynamic_cast<MixerFxStack*> (chain); stack != nullptr && stack->updateConfig (config))
            return;
        (engine.*set) (index, config.empty() ? nullptr : std::make_unique<MixerFxStack> (config));
    };

    switch (kind)
    {
        case MixerStripKind::Input:
        {
            auto* chain = engine.getInputChain();
            if (auto* stack = dynamic_cast<MixerFxStack*> (chain); stack != nullptr && stack->updateConfig (inputFx))
                break;
            if (! inputFx.empty() || chain != nullptr)
                engine.setInputChain (inputFx.empty() ? nullptr : std::make_unique<MixerFxStack> (inputFx));
            break;
        }
        case MixerStripKind::Track:
            if (index >= 0 && index < kMaxTracks && ! vocalFx[(size_t) index].empty())
            {
                const auto& vocals = vocalFx[(size_t) index];
                if (auto* chain = engine.getVocalChain (index); chain == nullptr || ! chain->updateConfig (vocals))
                    engine.setVocalChain (index, std::make_unique<MixerFxStack> (vocals));
            }
            // only an instrument track has FX of its own (docs/INPUT-FX.md); its chain stays in the
            // engine while any scene of the track plays an instrument
            if (index >= 0 && index < kMaxTracks && engine.getTrackInstrument (index) == nullptr)
            {
                if (engine.hasTrackChain (index) && ! engine.playsInstrumentAnywhere (index))
                    engine.setTrackChain (index, nullptr);
                break;
            }
            apply (trackFx, &Engine::getTrackChain, &Engine::setTrackChain);
            break;
        case MixerStripKind::Bus:    apply (busFx, &Engine::getBusChain, &Engine::setBusChain); break;
        case MixerStripKind::Output: apply (outputFx, &Engine::getOutputChain, &Engine::setOutputChain); break;
        case MixerStripKind::Master: break;
        case MixerStripKind::SongTrack:
        {
            if (index < 0 || (size_t) index >= songTracks.size())
                break;
            const auto& config = songTracks[(size_t) index].fx;
            auto* chain = engine.getSongTrackChain (index);
            if (auto* stack = dynamic_cast<MixerFxStack*> (chain); stack != nullptr && stack->updateConfig (config))
                break;
            engine.setSongTrackChain (index, config.empty() ? nullptr : std::make_unique<MixerFxStack> (config));
            break;
        }
    }
}

SongTrackSettings SongTrackSettings::from (const TrackParams& p)
{
    SongTrackSettings s;
    s.volume = p.volume.load();
    s.pan = p.pan.load();
    s.mute = p.mute.load();
    s.solo = p.solo.load();
    s.monitor = p.monitor.load();
    s.inputChannel = p.inputChannel.load();
    s.stereoInput = p.stereoInput.load();
    s.inputTrim = p.inputTrim.load();
    s.outputChannel = p.outputChannel.load();
    s.outputBus = p.outputBus.load();
    s.sendBus = p.sendBus.load();
    s.sendLevel = p.sendLevel.load();
    return s;
}

void SongTrackSettings::apply (TrackParams& p) const
{
    p.volume.store (volume);
    p.pan.store (pan);
    p.mute.store (mute);
    p.solo.store (solo);
    p.monitor.store (monitor);
    p.inputChannel.store (inputChannel);
    p.stereoInput.store (stereoInput);
    p.inputTrim.store (inputTrim);
    p.outputChannel.store (outputChannel);
    p.outputBus.store (outputBus);
    p.sendBus.store (sendBus);
    p.sendLevel.store (sendLevel);
}

namespace ProjectIO
{
void resetMixer (Engine& engine, TrackInput newTrackInput)
{
    const TrackParams defaults;
    for (int t = 0; t < kMaxTracks; ++t)
    {
        // the instrument goes before its FX, as InstrumentTracks::chooseSlot does: the audio
        // thread then holds the FX while the instrument fades out (Engine::takeTrackFx)
        InstrumentTracks::clearInstrument (engine, t);
        engine.dropKeptState (t);
        if (const auto& hooks = pluginHooks(); hooks.dropKept)
            hooks.dropKept (t);
        if (engine.hasTrackChain (t)) engine.setTrackChain (t, nullptr);
        engine.setMonitorOfKind (t, false, true);
        engine.setPlaybackFx (t, {});
        auto& track = engine.trackParams (t);
        track.volume.store (defaults.volume.load());
        track.pan.store (defaults.pan.load());
        track.mute.store (defaults.mute.load());
        track.solo.store (defaults.solo.load());
        track.monitor.store (defaults.monitor.load());
        track.liveFx.store (defaults.liveFx.load());
        track.vocalFx.store (false);
        track.inputChannel.store (newTrackInput.valid() ? newTrackInput.channel : defaults.inputChannel.load());
        track.stereoInput.store (newTrackInput.valid() ? newTrackInput.stereo : defaults.stereoInput.load());
        track.outputChannel.store (defaults.outputChannel.load());
        track.inputTrim.store (defaults.inputTrim.load());
        track.outputBus.store (defaults.outputBus.load());
        track.sendBus.store (defaults.sendBus.load());
        track.sendLevel.store (defaults.sendLevel.load());
        for (int s = 0; s < kMaxScenes; ++s)
            engine.setSceneValues (t, s, {});   // every scene's switches
    }
    {
        auto& click = engine.clickTrack();   // no click track, as in a project from before it
        engine.removeClickTrack();   // (a metronome alone takes what the button showed)
        click.solo.store (false);
        click.pan.store (0.0f);
        click.songMute.store (false);
        click.songOff.store (false);
        for (auto& mute : click.mutes)
            mute.store (false);
    }
    // the input chain: on the input new tracks record, at unity. Its stack is the project's
    // (installTrackChains); its plugins go with the previous project's, below.
    engine.setBoardInput (newTrackInput.valid() ? newTrackInput : TrackInput {});
    engine.setBoardTrim (1.0f);
    engine.setNumSongTracks (0);
    for (int st = 0; st < kMaxSongTracks; ++st)
    {
        SongTrackSettings {}.apply (engine.songTrackParams (st));
        engine.setSongInstrumentPreset (st, -1);
        if (engine.getSongTrackChain (st) != nullptr) engine.setSongTrackChain (st, nullptr);
    }
    for (int i = 0; i < kMixerBusCount; ++i)
    {
        auto& bus = engine.busParams (i);
        bus.volume.store (1.0f);
        bus.mute.store (false);
        bus.outputChannel.store (0);
        engine.setBusOutputBus (i, kMixerHardware);
        if (engine.getBusChain (i) != nullptr) engine.setBusChain (i, nullptr);
    }
    for (int i = 0; i < kMixerOutputCount; ++i)
    {
        auto& output = engine.outputParams (i);
        output.volume.store (1.0f);
        output.mute.store (false);
        if (engine.getOutputChain (i) != nullptr) engine.setOutputChain (i, nullptr);
    }
    engine.setMasterVolume (1.0f);
    {
        auto& stream = engine.streamParams();
        stream.source.store (0);
        stream.destination.store (-1);
        stream.includeClick.store (false);
        stream.volume.store (1.0f);
        stream.mute.store (false);
    }
    if (pluginHooks().load)
    {
        pluginHooks().load (MixerStripKind::Input, 0, {});
        for (int t = 0; t < kMaxTracks; ++t)
        {
            pluginHooks().load (MixerStripKind::Track, t, {});
            for (int s = 0; s < kMaxScenes && pluginHooks().loadScene; ++s)
                pluginHooks().loadScene (t, s, {});
        }
        for (int i = 0; i < kMixerBusCount; ++i)
            pluginHooks().load (MixerStripKind::Bus, i, {});
        for (int i = 0; i < kMixerOutputCount; ++i)
            pluginHooks().load (MixerStripKind::Output, i, {});
    }
}

static thread_local PluginHooks* isolatedHooks = nullptr;

PluginHooks& pluginHooks()
{
    if (isolatedHooks) return *isolatedHooks;
    static PluginHooks hooks;
    return hooks;
}

static juce::var savedPlugins (MixerStripKind kind, int index)
{
    if (! pluginHooks().save)
        return {};
    auto v = pluginHooks().save (kind, index);
    return v.isArray() && v.getArray()->size() > 0 ? v : juce::var();
}

static juce::String clipFileName (int t, int s, const juce::String& stamp)
{
    return "t" + juce::String (t + 1) + "_s" + juce::String (s + 1) + "_" + stamp + ".wav";
}

bool isProjectAudioPath (const juce::String& rel)
{
    if (! rel.endsWith (".wav"))
        return false;
    const bool legacy = rel.startsWith ("audio/");
    const auto name = legacy ? rel.substring (6) : rel;
    if (! legacy)
    {
        // Only our UUID-stamped WAVs can be managed beside the manifest.
        const bool take = name.startsWith ("song-take-");
        if (! take && ! (name.startsWithChar ('t') && name.contains ("_s")))
            return false;
        auto stem = name.dropLastCharacters (4);
        if (! take && stem.contains ("_m"))
            stem = stem.upToLastOccurrenceOf ("_m", false, false);
        const auto id = stem.fromLastOccurrenceOf (take ? "-" : "_", false, false);
        if (id.length() != 32 || ! id.containsOnly ("0123456789abcdef"))
            return false;
    }
    if (name.length() <= 4 || name.startsWithChar ('.') || name.contains ("..") || name.containsAnyOf ("/\\:"))
        return false;
    for (auto p = name.getCharPointer(); ! p.isEmpty(); ++p)
        if (*p < 0x20 || *p == 0x7f)
            return false;
    return true;
}

juce::File projectAudioFile (const juce::File& folder, const juce::String& rel)
{
    if (! isProjectAudioPath (rel))
        return {};
    const auto file = folder.getChildFile (rel);
    const auto parent = rel.startsWith ("audio/") ? folder.getChildFile ("audio") : folder;
    return file.getParentDirectory() == parent && ! parent.isSymbolicLink() && ! file.isSymbolicLink() ? file : juce::File();
}

bool isSupportedAudioFile (const juce::File& f)
{
    return f.hasFileExtension ("wav;wave;aif;aiff;flac;ogg");
}

bool writeWav (const juce::File& file, const float* const* data, int numChannels,
               int64_t length, double sampleRate, juce::String& error)
{
    auto fileStream = std::make_unique<juce::FileOutputStream> (file);
    if (! fileStream->openedOk())
    {
        error = "Cannot write " + file.getFullPathName();
        return false;
    }
    fileStream->setPosition (0);
    fileStream->truncate();

    std::unique_ptr<juce::OutputStream> stream = std::move (fileStream);
    juce::WavAudioFormat wav;
    const auto options = juce::AudioFormatWriterOptions()
                             .withSampleRate (sampleRate)
                             .withNumChannels (numChannels)
                             .withBitsPerSample (32)
                             .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = wav.createWriterFor (stream, options);
    if (writer == nullptr)
    {
        error = "Cannot create WAV writer for " + file.getFullPathName();
        return false;
    }

    constexpr int kWriteChunk = 65536;
    for (int64_t done = 0; done < length;)
    {
        const auto n = (int) std::min<int64_t> (kWriteChunk, length - done);
        const float* ptrs[2] = { data[0] + done, data[std::min (1, numChannels - 1)] + done };
        if (! writer->writeFromFloatArrays (ptrs, numChannels, n))
        {
            error = "Write failed: " + file.getFullPathName();
            return false;
        }
        done += n;
    }

    const bool flushed = writer->flush();
    writer.reset();   // finalises the header and closes the file
    if (! flushed)
    {
        error = "Write failed (disk full?): " + file.getFullPathName();
        return false;
    }

    // verify what is on disk: a truncated header or short file is a failed save
    std::unique_ptr<juce::AudioFormatReader> check (wav.createReaderFor (new juce::FileInputStream (file), true));
    if (check == nullptr || check->lengthInSamples != length || (int) check->numChannels != numChannels)
    {
        error = "Verification failed for " + file.getFullPathName();
        return false;
    }
    return true;
}

bool readAudio (const juce::File& file, double targetSampleRate,
                std::vector<std::vector<float>>& out, juce::String& error, const ReadOptions& opt)
{
    if (opt.truncated != nullptr)
        *opt.truncated = false;

    juce::AudioFormatManager fm;
    fm.registerBasicFormats();
    std::unique_ptr<juce::AudioFormatReader> reader (fm.createReaderFor (file));
    if (reader == nullptr)
    {
        error = "Unsupported or unreadable audio file: " + file.getFileName();
        return false;
    }

    const auto channels = (int) juce::jlimit (1u, 2u, reader->numChannels);
    const auto len = (int64_t) reader->lengthInSamples;
    if (len <= 0 || len > (int64_t) std::numeric_limits<int>::max())
    {
        error = "Audio file is empty or too long: " + file.getFileName();
        return false;
    }

    const auto srcRate = reader->sampleRate > 0 ? reader->sampleRate : targetSampleRate;
    const auto rateRatio = targetSampleRate > 0 ? srcRate / targetSampleRate : 1.0;   // input samples per output sample

    // output length, decided before anything big is allocated
    int64_t outLen = opt.exactLength > 0 ? opt.exactLength
                                         : std::max<int64_t> (1, (int64_t) std::llround ((double) len / rateRatio));
    if (opt.maxLength > 0 && outLen > opt.maxLength)
    {
        outLen = opt.maxLength;
        if (opt.truncated != nullptr)
            *opt.truncated = true;
    }

    // only the input that the (possibly truncated) output needs, plus the kernel's reach
    const bool cyclic = opt.cyclic && opt.exactLength > 0;
    const auto step = cyclic ? (double) len / (double) outLen : rateRatio;
    auto inNeeded = cyclic ? len : std::min<int64_t> (len, (int64_t) std::ceil ((double) outLen * step) + 64 + (int64_t) (64.0 * step));
    inNeeded = std::max<int64_t> (1, inNeeded);

    try
    {
        juce::AudioBuffer<float> buf (channels, (int) inNeeded);
        if (! reader->read (&buf, 0, (int) inNeeded, 0, true, channels > 1))
        {
            error = "Cannot read " + file.getFileName();
            return false;
        }

        out.assign ((size_t) channels, {});
        const bool sameRate = std::abs (step - 1.0) < 1.0e-12;
        for (int c = 0; c < channels; ++c)
        {
            auto& dst = out[(size_t) c];
            dst.assign ((size_t) outLen, 0.0f);
            if (sameRate)
                std::copy (buf.getReadPointer (c), buf.getReadPointer (c) + std::min (inNeeded, outLen), dst.begin());
            else
                Resampler::process (buf.getReadPointer (c), cyclic ? len : inNeeded, dst.data(), outLen, step, cyclic);
        }
    }
    catch (const std::bad_alloc&)
    {
        out.clear();
        error = "Not enough memory to import " + file.getFileName();
        return false;
    }
    return true;
}

bool exportClip (const Engine& engine, int t, int s, const juce::File& file, juce::String& error)
{
    ClipSnapshot snap;
    if (! engine.readClip (t, s, snap))
    {
        error = "Slot has no audio";
        return false;
    }
    const float* ptrs[2] = { snap.audio->channel (0), snap.audio->channel (std::min (1, snap.audio->numChannels - 1)) };
    return writeWav (file, ptrs, snap.channels, snap.length, engine.clipRate(), error);
}

bool importClip (Engine& engine, int t, int s, const juce::File& file, juce::String& error, bool* truncated)
{
    std::vector<std::vector<float>> data;
    ReadOptions opt;
    opt.maxLength = engine.getMaxClipSamples();
    opt.truncated = truncated;
    if (! readAudio (file, engine.clipRate(), data, error, opt))
        return false;

    const float* ptrs[2] = { data[0].data(), data[std::min<size_t> (1, data.size() - 1)].data() };
    if (! engine.installClip (t, s, ptrs, (int) data.size(), (int64_t) data[0].size()))
    {
        error = "Engine command queue is full (or not enough memory)";
        return false;
    }
    return true;
}

int64_t rescaledLength (int64_t length, double exactLength, int64_t oldMaster, int64_t newMaster,
                        double ratio, double& newExact)
{
    if (exactLength <= 0.0)
        exactLength = (double) length;

    // whole multiples of the master stay whole multiples of the rescaled master
    if (oldMaster > 0 && newMaster > 0 && exactLength == (double) length && length % oldMaster == 0)
    {
        const auto len = (length / oldMaster) * newMaster;
        newExact = (double) len;
        return len;
    }

    newExact = exactLength * ratio;
    const auto len = std::max<int64_t> (1, (int64_t) std::llround (newExact));
    if (std::abs (newExact - (double) len) >= 1.0)
        newExact = (double) len;
    return len;
}

static juce::var fxSlotToVar (const FxSlotConfig& slot)
{
    return FxJson::slotToVar (slot);
}

static juce::var fxStackToVar (const FxStackConfig& stack, const InputProcessor* processor)
{
    const auto* live = dynamic_cast<const MixerFxStack*> (processor);
    juce::Array<juce::var> effects;
    for (int i = 0; i < (int) stack.size(); ++i)
    {
        const auto& saved = stack[(size_t) i];
        effects.add (fxSlotToVar (live != nullptr ? live->readSlot (i).value_or (saved) : saved));
    }
    return juce::var (effects);
}

static float mixerValue (const juce::var& value, float fallback, float minimum, float maximum)
{
    return FxJson::clampedNumber (value, fallback, minimum, maximum);
}

static FxStackConfig fxStackFromVar (const juce::var& value)
{
    return FxJson::stackFromVar (value);
}

/** A track stack from a project: any older layout is mapped onto the track chain, and
    effects with no slot are reported in info.fxNotes. */
static FxStackConfig trackChainFromVar (const juce::var& value, ProjectInfo& info, int track, int scene)
{
    auto mapped = toTrackChain (fxStackFromVar (value));
    for (const auto& name : mapped.dropped)
        info.fxNotes.add ("Track " + juce::String (track + 1) + (scene >= 0 ? " scene " + juce::String (scene + 1) : juce::String())
                          + ": " + juce::String (name) + " left out (no free slot in the track chain)");
    return std::move (mapped.chain);
}

/** The effect changes LoopMind 6.4 and older recorded with a loop ("fxChanges"), for its conversion. */
static std::vector<FxAutomationPoint> fxAutomationFromVar (const juce::var& value, int64_t length)
{
    constexpr size_t kMostPoints = 1024;   // as many as a loop could hold
    std::vector<FxAutomationPoint> result;
    if (length <= 0)
        return result;
    if (const auto* entries = value.getArray())
        for (const auto& entry : *entries)
        {
            if (result.size() >= kMostPoints)
                break;
            const auto phase = entry.getProperty ("phase", {});
            const auto effects = entry.getProperty ("fx", {});
            if ((! phase.isDouble() && ! phase.isInt() && ! phase.isInt64()) || ! effects.isArray())
                continue;
            const auto position = (double) phase;
            if (! std::isfinite (position) || position < 0.0 || position >= 1.0)
                continue;
            const auto stack = fxStackFromVar (effects);
            FxAutomationPoint point;
            point.sample = std::min (length - 1, (int64_t) std::llround (position * (double) length));
            point.state.count = (int) stack.size();
            std::copy (stack.begin(), stack.end(), point.state.slots.begin());
            if (result.empty() || point.sample > result.back().sample)
                result.push_back (point);
            else if (point.sample == result.back().sample)
                result.back() = point;
        }
    return result;
}

static juce::var trackToVar (const Engine& e, const ProjectInfo& info, int t)
{
    const auto& tp = e.trackParams (t);
    auto* o = new juce::DynamicObject();
    o->setProperty ("name", info.trackNames[(size_t) t]);
    o->setProperty ("volume", tp.volume.load());
    o->setProperty ("pan", tp.pan.load());
    o->setProperty ("mute", tp.mute.load());   // the active scene's (what an older LoopMind reads)
    {
        // each scene's mute of this track (5.1 and older saved one mute for every scene: "mute")
        juce::Array<juce::var> sceneMutes;
        for (int s = 0, ns = e.transport().numScenes.load(); s < ns; ++s)
            sceneMutes.add (e.sceneMuted (t, s));
        o->setProperty ("sceneMutes", sceneMutes);
    }
    o->setProperty ("solo", tp.solo.load());
    o->setProperty ("monitor", tp.monitor.load());   // the active scene's, as the keys beside it
    // (a project opens in its first scene: what the switch is there, when that is not the same)
    if (const auto first = e.savedMonitor (t, e.getSceneInstrument (t, 0) != nullptr); first != tp.monitor.load())
        o->setProperty ("firstSceneMonitor", first);
    o->setProperty ("inputChannel", tp.inputChannel.load());
    o->setProperty ("stereoInput", tp.stereoInput.load());
    o->setProperty ("outputChannel", tp.outputChannel.load());
    o->setProperty ("inputTrim", tp.inputTrim.load());
    o->setProperty ("outputBus", tp.outputBus.load());
    o->setProperty ("sendBus", tp.sendBus.load());
    o->setProperty ("sendLevel", tp.sendLevel.load());
    if (! info.vocalFx[(size_t) t].empty())
    {
        auto* vocals = new juce::DynamicObject();
        vocals->setProperty ("on", tp.vocalFx.load());
        vocals->setProperty ("fx", fxStackToVar (info.vocalFx[(size_t) t], e.recordsVocals (t) ? e.getVocalChain (t) : nullptr));
        if (info.vocalStyle[(size_t) t].isNotEmpty())
            vocals->setProperty ("style", info.vocalStyle[(size_t) t]);
        o->setProperty ("vocalFx", juce::var (vocals));
    }
    if (! info.playbackFx[(size_t) t].empty())
        o->setProperty ("playbackFx", fxStackToVar (info.playbackFx[(size_t) t], nullptr));
    // Only instrument tracks save a separate live chain.
    if (const auto instrument = InstrumentTracks::toVar (e, info, t); instrument.isObject())
    {
        o->setProperty ("instrument", instrument);
        o->setProperty ("liveFx", tp.liveFx.load());
        o->setProperty ("fx", fxStackToVar (info.trackFx[(size_t) t], e.getTrackChain (t)));
        if (const auto plugins = savedPlugins (MixerStripKind::Track, t); plugins.isArray())
            o->setProperty ("plugins", plugins);
        if (const auto& monitor = info.audioMonitorBeforeInstrument[(size_t) t])
            o->setProperty ("audioMonitor", *monitor);
    }
    // What the track is in each scene, when they differ. The keys above hold the active scene's:
    // an older LoopMind plays every scene with that.
    if (const auto scenes = SceneStates::toVar (e, info, t); scenes.isArray())
    {
        o->setProperty ("sceneStates", scenes);
        juce::Array<juce::var> monitors { e.savedMonitor (t, false), e.savedMonitor (t, true) };
        o->setProperty ("kindMonitors", monitors);   // its MON as an audio track, as an instrument track
    }
    return juce::var (o);
}

/** The looper's input chain: its stack (live settings), its plugins, the input it is on, its trim. */
static juce::var inputFxToVar (const Engine& e, const ProjectInfo& info)
{
    auto* o = new juce::DynamicObject();
    o->setProperty ("fx", fxStackToVar (info.inputFx, e.getInputChain()));
    if (const auto plugins = savedPlugins (MixerStripKind::Input, 0); plugins.isArray())
        o->setProperty ("plugins", plugins);
    auto* input = new juce::DynamicObject();
    input->setProperty ("channel", e.boardInput().channel);
    input->setProperty ("stereo", e.boardInput().stereo);
    o->setProperty ("input", juce::var (input));
    o->setProperty ("trim", e.getBoardTrim());
    return juce::var (o);
}

static juce::var mixerToVar (const Engine& engine, const ProjectInfo& info)
{
    auto* mixer = new juce::DynamicObject();
    mixer->setProperty ("masterVolume", engine.getMasterVolume());
    {
        const auto& params = engine.streamParams();
        auto* stream = new juce::DynamicObject();
        stream->setProperty ("source", params.source.load());
        stream->setProperty ("destination", params.destination.load());
        stream->setProperty ("includeClick", params.includeClick.load());
        stream->setProperty ("volume", params.volume.load());
        stream->setProperty ("mute", params.mute.load());
        mixer->setProperty ("stream", juce::var (stream));
    }
    juce::Array<juce::var> buses, outputs;
    for (int i = 0; i < kMixerBusCount; ++i)
    {
        const auto& params = engine.busParams (i);
        auto* bus = new juce::DynamicObject();
        bus->setProperty ("name", info.busNames[(size_t) i]);
        bus->setProperty ("volume", params.volume.load());
        bus->setProperty ("mute", params.mute.load());
        bus->setProperty ("outputChannel", params.outputChannel.load());
        bus->setProperty ("outputBus", engine.getBusOutputBus (i));
        if (! info.busFx[(size_t) i].empty())
            bus->setProperty ("fx", fxStackToVar (info.busFx[(size_t) i], engine.getBusChain (i)));
        if (const auto plugins = savedPlugins (MixerStripKind::Bus, i); plugins.isArray())
            bus->setProperty ("plugins", plugins);
        buses.add (juce::var (bus));
    }
    for (int i = 0; i < kMixerOutputCount; ++i)
    {
        const auto& params = engine.outputParams (i);
        const auto volume = params.volume.load();
        const bool mute = params.mute.load();
        const auto& fx = info.outputFx[(size_t) i];
        const auto plugins = savedPlugins (MixerStripKind::Output, i);
        if (std::abs (volume - 1.0f) < 1.0e-6f && ! mute && fx.empty() && ! plugins.isArray())
            continue;
        auto* output = new juce::DynamicObject();
        output->setProperty ("pair", i);
        output->setProperty ("volume", volume);
        output->setProperty ("mute", mute);
        if (! fx.empty())
            output->setProperty ("fx", fxStackToVar (fx, engine.getOutputChain (i)));
        if (plugins.isArray())
            output->setProperty ("plugins", plugins);
        outputs.add (juce::var (output));
    }
    mixer->setProperty ("buses", buses);
    mixer->setProperty ("outputs", outputs);
    return juce::var (mixer);
}

/** The project's list of loops that have no cell: one that could not be read or converted, whose cell
    holds another loop by now or whose track or scene is gone. Entries as in "clips", with the cell they
    had. A reader that does not know the list opens the grid without them. */
static constexpr const char* kWaitingClips = "waitingClips";

/** A loop's entry as ProjectInfo::unloadedClips keeps it. Its lengths are at the rate of the project it
    was read from, which the next save may change. */
static juce::var unloadedEntry (const juce::var& clip, double projectRate)
{
    auto entry = clip.clone();
    if (auto* o = entry.getDynamicObject(); o != nullptr && ! o->hasProperty ("sampleRate"))
        o->setProperty ("sampleRate", projectRate);
    return entry;
}

static juce::StringArray referencedFiles (const juce::File& projectFile)
{
    juce::StringArray files;
    if (! projectFile.existsAsFile())
        return files;
    const auto root = juce::JSON::parse (projectFile.loadFileAsString());
    for (const auto* key : { "clips", kWaitingClips })
        if (const auto* clips = root.getProperty (key, {}).getArray())
            for (const auto& c : *clips)
            {
                files.addIfNotAlreadyThere (c.getProperty ("file", "").toString());
                LoopStacks::referencedFiles (c.getProperty ("stack", {}), files);
            }
    SongIO::referencedFiles (root.getProperty ("song", {}), files);
    return files;
}

/** The folder that keeps the project file there when this version replaces it: null for none, or one of
    this version. */
static const char* backupNameFor (const juce::File& projectFile)
{
    if (! projectFile.existsAsFile())
        return nullptr;
    const auto root = juce::JSON::parse (projectFile.loadFileAsString());
    const auto format = root.getProperty ("format", "").toString();
    if (format == kFormatV1)
        return kBackupFolderName;
    return format == kFormat && (int) root.getProperty ("version", 2) < kFormatVersion ? kBackupFolderNameV3 : nullptr;
}

/** Copies the older project in `folder` (its project file and the audio `files` it names) into a
    new folder `name` inside it: a complete project the LoopMind that saved it opens. All or nothing. */
static bool backupOlder (const juce::File& folder, const char* name, const juce::StringArray& files, juce::File& backup,
                         juce::String& error)
{
    backup = folder.getChildFile (name);
    for (int n = 2; backup.exists(); ++n)
        backup = folder.getChildFile (juce::String (name) + "-" + juce::String (n));
    // The copy is made under a staging name and gets the backup's name only when it is whole:
    // a save interrupted half way (a crash, the power) never leaves a partial backup that
    // looks like one. What such a save left under the staging name is removed first.
    const auto staging = folder.getChildFile (backup.getFileName() + ".partial");
    const auto fail = [&] (const juce::String& what)
    {
        error = "Cannot keep a backup of the older project (" + what + "). Nothing was saved.";
        staging.deleteRecursively();   // only what was just made here
        backup = juce::File();
        return false;
    };
    if (staging.exists() && ! staging.deleteRecursively())
        return fail ("cannot remove " + staging.getFullPathName());
    if (! staging.createDirectory())
        return fail ("cannot create " + staging.getFullPathName());
    if (! folder.getChildFile (kProjectFileName).copyFileTo (staging.getChildFile (kProjectFileName)))
        return fail (kProjectFileName);
    for (const auto& rel : files)
    {
        const auto source = projectAudioFile (folder, rel);   // never a path out of the folder
        const auto target = projectAudioFile (staging, rel);
        if (source == juce::File() || target == juce::File() || ! source.existsAsFile())
            continue;   // a file the old project named but did not have: nothing to keep
        if (! target.getParentDirectory().createDirectory() || ! source.copyFileTo (target) || target.getSize() != source.getSize())
            return fail (source.getFileName());
    }
    if (! staging.moveFileTo (backup) || ! backup.isDirectory())
        return fail ("cannot name it " + backup.getFileName());
    return true;
}

bool save (const Engine& engine, const ProjectInfo& info, const juce::File& folder, juce::String& error)
{
    SaveJob job;
    return prepareSave (engine, info, folder, job, error) && job.commit (error);
}

static bool captureProject (const Engine& engine, const ProjectInfo& info, const juce::File& folder, SaveJob& job,
                            juce::String& error, ProjectState* memory, const ProjectState* previous) try
{
    // A project just loaded is in the engine only after its next blocks (load posts commands).
    // Until then the engine still holds the session before it: saving that over the project
    // would empty it and delete its audio. (uint32 arithmetic: the block counter may wrap.)
    if (info.loadPending && (uint32_t) (engine.transport().blocksProcessed.load() - info.loadBlock) < 2u)
    {
        error = "The loops are still loading (is the audio device running?). Nothing was saved.";
        return false;
    }
    job.destination = folder;
    job.source = info.folder;
    const auto& audioDir = folder;
    auto& referenced = job.referenced;
    auto& preserved = job.preserved;
    const auto& ts = engine.transport();
    auto* root = new juce::DynamicObject();
    const juce::var rootVar (root);
    root->setProperty ("format", kFormat);
    root->setProperty ("version", kFormatVersion);
    root->setProperty ("requires", "LoopMind 6.6 or newer (format 4)");   // for whoever reads the file after an older LoopMind refused it
    root->setProperty ("sampleRate", engine.clipRate());
    root->setProperty ("bpm", ts.bpm.load());
    root->setProperty ("numerator", ts.numerator.load());
    root->setProperty ("denominator", ts.denominator.load());
    root->setProperty ("quantize", ts.quantize.load());
    root->setProperty ("mode", ts.mode.load() == (int) LoopMode::Free ? "free" : "tempo");
    root->setProperty ("countInBars", ts.countInBars.load());
    root->setProperty ("freeBars", ts.freeBars.load());
    root->setProperty ("metronome", ts.metronomeOn.load());
    if (info.equalStems)
        root->setProperty ("equalStems", true);
    if (const auto& click = engine.clickTrack(); click.exists.load())
    {
        // the click track: per scene mutes ("metronome" is the active scene's, for an older LoopMind)
        auto* o = new juce::DynamicObject();
        juce::Array<juce::var> mutes;
        for (int s = 0; s < ts.numScenes.load(); ++s)
            mutes.add (click.mutes[(size_t) s].load());
        o->setProperty ("sceneMutes", mutes);
        o->setProperty ("songMute", click.songMute.load());
        if (click.songOff.load())
            o->setProperty ("songOff", true);   // (muted too: an older LoopMind keeps it silent)
        o->setProperty ("solo", click.solo.load());
        o->setProperty ("pan", click.pan.load());
        root->setProperty ("clickTrack", juce::var (o));
    }
    root->setProperty ("metronomeLevel", ts.metronomeLevel.load());
    root->setProperty ("metronomeAccentDb", ts.metronomeAccentDb.load());
    root->setProperty ("metronomeSubdivisionDb", ts.metronomeSubdivisionDb.load());
    root->setProperty ("metronomeSubdivision", (int) ts.metronomeSubdivision.load());
    root->setProperty ("metronomeSound", (int) ts.metronomeSound.load());
    root->setProperty ("metronomeTiming", (int) ts.metronomeTiming.load());
    juce::Array<juce::var> metronomePattern;
    for (const auto& beat : ts.metronomeBeats)
        metronomePattern.add ((int) beat.load());
    root->setProperty ("metronomePattern", metronomePattern);
    root->setProperty ("feedback", ts.feedback.load());
    root->setProperty ("masterLength", (juce::int64) ts.masterLength.load());
    {
        // free mode: every scene's own loop length (0 = free) and tempo
        juce::Array<juce::var> sceneLoops;
        for (int s = 0; s < ts.numScenes.load(); ++s)
        {
            auto* loop = new juce::DynamicObject();
            loop->setProperty ("length", (juce::int64) ts.sceneLength[(size_t) s].load());
            loop->setProperty ("bpm", ts.sceneBpm[(size_t) s].load());
            loop->setProperty ("master", ts.sceneMasterTrack[(size_t) s].load());   // the loop that may trim L
            sceneLoops.add (juce::var (loop));
        }
        root->setProperty ("sceneLoops", sceneLoops);
    }

    const auto nt = ts.numTracks.load();
    const auto ns = ts.numScenes.load();
    root->setProperty ("numTracks", nt);
    root->setProperty ("numScenes", ns);

    juce::Array<juce::var> trackList, sceneList, clipList;
    for (int t = 0; t < nt; ++t)
    {
        if (engine.trackUsed (t))
        {
            trackList.add (trackToVar (engine, info, t));
            continue;
        }
        // a slot that holds no track (an older LoopMind shows a plain, silent one)
        auto* none = new juce::DynamicObject();
        none->setProperty ("unused", true);
        none->setProperty ("name", "Track " + juce::String (t + 1));
        none->setProperty ("monitor", false);
        trackList.add (juce::var (none));
    }
    for (int s = 0; s < ns; ++s)
        sceneList.add (info.sceneNames[(size_t) s]);

    // 1. new, uniquely named WAVs (the old project still points at its own files)
    const auto stamp = juce::Uuid().toString();
    std::array<std::array<bool, kMaxScenes>, kMaxTracks> occupied {};
    for (int t = 0; t < nt; ++t)
    {
        for (int s = 0; s < ns; ++s)
        {
            const auto state = engine.slotStatus (t, s).getState();
            if (state == ClipState::Empty)
                continue;
            const auto& status = engine.slotStatus (t, s);
            const auto version = status.contentVersion.load();
            ClipSnapshot snap;
            if (! engine.readClip (t, s, snap) || snap.state == ClipState::Recording || snap.state == ClipState::Overdubbing
                || snap.state == ClipState::ArmedRecord || status.capturing.load())
            {
                error = "Loop is recording or changing. Try saving after the take.";
                return false;
            }
            occupied[(size_t) t][(size_t) s] = true;
            const auto stack = LoopStacks::heldBy (info, t, s, snap);
            if (memory)
            {
                ProjectState::Loop loop { t, s, snap.layerCount, snap.exactLength, snap.gen, version, {}, {}, {} };
                if (previous && previous->rate == memory->rate)
                    for (const auto& old : previous->loops)
                        if (old.track == t && old.scene == s && old.generation == snap.gen && old.version == version
                            && (int64_t) old.audio->front().size() == snap.length)
                        {
                            loop.audio = old.audio;
                            break;
                        }
                if (! loop.audio)
                {
                    auto samples = std::make_shared<std::vector<std::vector<float>>>();
                    for (int ch = 0; ch < snap.channels; ++ch)
                        samples->emplace_back (snap.audio->channel (ch), snap.audio->channel (ch) + snap.length);
                    loop.audio = samples;
                }
                loop.stack = stack;
                loop.midi = MidiTakes::loopClip (engine, info, t, s);
                if (status.gen.load() != snap.gen || status.contentVersion.load() != version || status.capturing.load()
                    || status.getState() == ClipState::Overdubbing)
                {
                    error = "The loop changed during capture. Try again.";
                    return false;
                }
                memory->loops.push_back (std::move (loop));
                continue;
            }
            auto name = clipFileName (t, s, stamp);
            // Only drafts in the same folder can reuse a previously committed loop.
            const auto cached = std::find_if (job.previousClips.begin(), job.previousClips.end(), [&] (const auto& clip)
            {
                return clip.track == t && clip.scene == s && clip.generation == snap.gen && clip.version == version
                       && clip.length == snap.length && clip.rate == engine.clipRate() && snap.audio->stackTag == 0;
            });
            if (cached != job.previousClips.end())
            {
                name = cached->name;
                job.reused.add (name);
            }
            else
            {
                const auto file = audioDir.getChildFile (name);
                // Published clip pointers expire at service(). Never pass one to the writer.
                auto copy = std::make_shared<std::vector<std::vector<float>>> ((size_t) snap.channels);
                for (int channel = 0; channel < snap.channels; ++channel)
                {
                    const auto* data = snap.audio->channel (channel);
                    (*copy)[(size_t) channel].assign (data, data + snap.length);
                }
                job.assets.emplace_back (file, [file, copy, rate = engine.clipRate()] (juce::String& problem)
                {
                    const float* data[2] = { copy->front().data(), copy->back().data() };
                    return writeWav (file, data, (int) copy->size(), (int64_t) copy->front().size(), rate, problem);
                });
            }
            // the take's MIDI, so it can be edited again (an older LoopMind ignores this and plays the audio)
            const auto midi = MidiTakes::saveLoop (engine, info, t, s);
            // (after the notes too: they are those of this audio, not of what an undo left meanwhile)
            if (status.gen.load() != snap.gen || version != status.contentVersion.load() || status.capturing.load()
                || status.getState() == ClipState::Overdubbing)
            {
                error = "Loop changed while saving. Try again.";
                return false;
            }
            job.clips.push_back ({ t, s, snap.gen, version, snap.length, engine.clipRate(), name });
            auto* c = new juce::DynamicObject();
            c->setProperty ("track", t);
            c->setProperty ("scene", s);
            c->setProperty ("name", info.clipNames[(size_t) t][(size_t) s]);
            c->setProperty ("file", name);
            c->setProperty ("length", (juce::int64) snap.length);
            c->setProperty ("layers", snap.layerCount);
            if (snap.exactLength != (double) snap.length)
                c->setProperty ("exactLength", snap.exactLength);
            if (stack != nullptr)
            {
                // the members, so the stack can be opened again (an older LoopMind ignores this and plays the mix)
                // (ones that could not be read go back as they were, with their files)
                if (stack->unread.isVoid())
                {
                    c->setProperty ("stack", LoopStacks::save (*stack, audioDir, name.upToLastOccurrenceOf (".wav", false, false),
                                                               engine.clipRate(), job));
                }
                else
                {
                    c->setProperty ("stack", stack->unread.clone());
                    juce::StringArray files;
                    LoopStacks::referencedFiles (stack->unread, files);
                    for (const auto& file : files)
                        preserved.addIfNotAlreadyThere (file);
                }
            }
            if (midi.isObject())
                c->setProperty ("midi", midi);
            clipList.add (juce::var (c));
            referenced.add (name);
        }
    }

    if (memory)
    {
        root->setProperty ("inputFx", inputFxToVar (engine, info));
        root->setProperty ("tracks", trackList);
        root->setProperty ("scenes", sceneList);
        root->setProperty ("mixer", mixerToVar (engine, info));
        auto* song = new juce::DynamicObject();
        song->setProperty ("tracks", songTracksToVar (engine, info));
        root->setProperty ("song", juce::var (song));
        memory->settings = rootVar.clone();
        memory->song = info.songItems;
        memory->nextId = info.songNextId;
        memory->names = info.clipNames;
        for (const auto& entry : info.unloadedClips) memory->unloadedClips.add (entry.clone());
        for (const auto& entry : info.unloadedSongTakes) memory->unloadedTakes.add (entry.clone());
        memory->kept = info.keptFiles;
        memory->track = ts.selectedTrack.load();
        memory->scene = ts.selectedScene.load();
        return true;
    }

    // 2. clips and multitrack takes that failed to load stay in the project (and their files
    //    stay on disk; Save As copies them into the new folder). A clip whose cell is taken or
    //    gone by now waits in a list of its own: restoreProject finds it another cell.
    juce::Array<juce::var> waiting;
    const auto keepFile = [&] (const juce::String& rel) { preserved.addIfNotAlreadyThere (rel); };
    for (const auto& rel : info.keptFiles)
        keepFile (rel);
    for (const auto& u : info.unloadedClips)
    {
        juce::StringArray members;
        LoopStacks::referencedFiles (u.getProperty ("stack", {}), members);
        for (const auto& member : members)
            keepFile (member);
        if (const auto rel = u.getProperty ("file", "").toString(); rel.isNotEmpty())
        {
            keepFile (rel);
            referenced.add (rel);
        }

        const auto t = (int) u.getProperty ("track", -1);
        const auto s = (int) u.getProperty ("scene", -1);
        if (engine.trackUsed (t) && t < nt && s >= 0 && s < ns && ! occupied[(size_t) t][(size_t) s])
        {
            clipList.add (u);
            occupied[(size_t) t][(size_t) s] = true;   // (a second one kept from the same cell waits)
        }
        else
            waiting.add (u);
    }
    // SongIO::save writes back the multitrack takes an item still plays. The file of every one,
    // in use or not, is kept: one whose items the user deleted comes back with an undo.
    for (const auto& u : info.unloadedSongTakes)
        if (const auto rel = u.getProperty ("take", {}).getProperty ("file", "").toString(); rel.isNotEmpty())
            keepFile (rel);

    root->setProperty ("inputFx", inputFxToVar (engine, info));
    root->setProperty ("tracks", trackList);
    root->setProperty ("scenes", sceneList);
    root->setProperty ("clips", clipList);
    if (! waiting.isEmpty())
        root->setProperty (kWaitingClips, waiting);
    root->setProperty ("mixer", mixerToVar (engine, info));
    if (! info.songItems.empty() || ! info.songTracks.empty() || ! info.unloadedSongTakes.isEmpty())
    {
        auto song = SongIO::save (info, audioDir, stamp, engine.clipRate(), job);
        if (auto* object = song.getDynamicObject())
            object->setProperty ("tracks", songTracksToVar (engine, info));
        root->setProperty ("song", song);
    }

    job.manifest = rootVar.clone();
    return true;
}

catch (const std::bad_alloc&)
{
    error = "Not enough memory to snapshot the project. Previous save kept.";
    return false;
}

bool prepareSave (const Engine& engine, const ProjectInfo& info, const juce::File& folder, SaveJob& job, juce::String& error)
{
    return captureProject (engine, info, folder, job, error, nullptr, nullptr);
}

bool SaveJob::commit (juce::String& error)
{
    const auto& folder = destination;
    if ((requireNewFolder && folder.exists()) || folder.isSymbolicLink() || ! folder.createDirectory())
    {
        error = "Cannot create " + folder.getFullPathName();
        return false;
    }
    const auto projectFile = folder.getChildFile (kProjectFileName);
    for (const auto& name : reused)
        if (! projectAudioFile (folder, name).existsAsFile())
        {
            error = "Recovery WAV missing. Retrying a full snapshot.";
            return false;
        }
    const auto previouslyReferenced = referencedFiles (projectFile);
    juce::Array<juce::File> written;
    const auto rollback = [&written]
    {
        for (const auto& file : written)
            file.deleteFile();
    };
    for (const auto& asset : assets)
    {
        if (asset.first.exists() || asset.first.isSymbolicLink())
        {
            error = "Audio file already exists";
            rollback();
            return false;
        }
        written.add (asset.first);
        if (! asset.second (error))
        {
            rollback();
            return false;
        }
    }
    if (source != juce::File() && source != destination)
        for (const auto& rel : preserved)
        {
            const auto src = projectAudioFile (source, rel);
            const auto dst = projectAudioFile (folder, rel);
            if (src == juce::File() || ! src.existsAsFile()) continue;
            if (dst != juce::File() && dst.existsAsFile()) continue;
            if (dst == juce::File() || ! dst.getParentDirectory().createDirectory() || ! src.copyFileTo (dst))
            {
                error = "Cannot preserve " + rel;
                rollback();
                return false;
            }
            written.add (dst);
        }

    // 3. Over a project of an older version: that project first goes into its backup folder, whole
    //    (it holds dry loops; the new ones are rendered through the effects they played through).
    juce::File backup;
    if (const auto* name = backupNameFor (projectFile);
        name != nullptr && ! backupOlder (folder, name, previouslyReferenced, backup, error))
    {
        rollback();
        return false;
    }
    const auto rollbackAll = [&]
    {
        rollback();
        if (backup != juce::File())
            backup.deleteRecursively();   // made by this save: the old project is still in place
    };

    // 4. JSON via a temporary file, swapped in only when fully written
    {
        juce::TemporaryFile temp (projectFile);
        {
            juce::FileOutputStream out (temp.getFile());
            if (! out.openedOk())
            {
                error = "Cannot write project file";
                rollbackAll();
                return false;
            }
            out.writeText (juce::JSON::toString (manifest, false), false, false, nullptr);
            out.flush();
            if (! out.getStatus().wasOk())
            {
                error = "Cannot write project file: " + out.getStatus().getErrorMessage();
                rollbackAll();
                return false;
            }
        }
        if (! temp.overwriteTargetFileWithTemporary())
        {
            error = "Cannot replace " + projectFile.getFullPathName();
            rollbackAll();
            return false;
        }
    }

    for (const auto& name : reused)
        written.add (folder.getChildFile (name));
    created = written;
    created.add (projectFile);

    // 5. only now: remove the WAVs the previous save used and this one does not. Files no
    //    project file ever referenced, and clips that failed to load, are never touched.
    //    Only managed project WAVs: a hand-edited or received project file can
    //    name anything, and a path out of the folder must never be deleted.
    for (const auto& rel : previouslyReferenced)
        if (! referenced.contains (rel) && ! preserved.contains (rel))
            if (const auto file = projectAudioFile (folder, rel); file != juce::File())
                file.deleteFile();

    return true;
}

static void postSimple (Engine& e, Command::Type type, int64_t i64 = 0, double value = 0.0, int channels = 1)
{
    Command c;
    c.type = type;
    c.i64 = i64;
    c.value = value;
    c.channels = channels;
    e.post (c);
}

static int readBus (const juce::var& value)
{
    const auto bus = (int) value;
    return bus >= 0 && bus < kMixerBusCount ? bus : kMixerHardware;
}

static void loadMixer (Engine& engine, ProjectInfo& info, const juce::var& mixer)
{
    engine.setMasterVolume (mixerValue (mixer.getProperty ("masterVolume", {}), 1.0f, 0.0f, VolumeLaw::kMaxTrackGain));
    {
        const auto value = mixer.getProperty ("stream", {});
        auto& params = engine.streamParams();
        params.source.store (juce::jlimit (0, kMixerOutputCount - 1, (int) value.getProperty ("source", 0)));
        params.destination.store (juce::jlimit (-1, kMixerOutputCount - 1, (int) value.getProperty ("destination", -1)));
        params.includeClick.store ((bool) value.getProperty ("includeClick", false));
        params.volume.store (mixerValue (value.getProperty ("volume", {}), 1.0f, 0.0f, 2.0f));
        params.mute.store ((bool) value.getProperty ("mute", false));
    }
    const auto busValues = mixer.getProperty ("buses", {});
    if (const auto* buses = busValues.getArray())
        for (int i = 0; i < kMixerBusCount && i < buses->size(); ++i)
        {
            const auto& value = buses->getReference (i);
            auto& params = engine.busParams (i);
            auto& name = info.busNames[(size_t) i];
            name = value.getProperty ("name", name).toString();
            params.volume.store (mixerValue (value.getProperty ("volume", {}), 1.0f, 0.0f, 2.0f));
            params.mute.store ((bool) value.getProperty ("mute", false));
            params.outputChannel.store (juce::jlimit (0, kMaxDeviceChannels - 1, (int) value.getProperty ("outputChannel", 0)));
            engine.setBusOutputBus (i, readBus (value.getProperty ("outputBus", kMixerHardware)));
            info.busFx[(size_t) i] = fxStackFromVar (value.getProperty ("fx", {}));
            info.applyFxStack (engine, MixerStripKind::Bus, i);
            if (pluginHooks().load && value.hasProperty ("plugins"))
                pluginHooks().load (MixerStripKind::Bus, i, value.getProperty ("plugins", {}));
        }
    const auto outputValues = mixer.getProperty ("outputs", {});
    if (const auto* outputs = outputValues.getArray())
        for (const auto& value : *outputs)
        {
            const auto i = (int) value.getProperty ("pair", -1);
            if (i < 0 || i >= kMixerOutputCount)
                continue;
            auto& params = engine.outputParams (i);
            params.volume.store (mixerValue (value.getProperty ("volume", {}), 1.0f, 0.0f, 2.0f));
            params.mute.store ((bool) value.getProperty ("mute", false));
            info.outputFx[(size_t) i] = fxStackFromVar (value.getProperty ("fx", {}));
            info.applyFxStack (engine, MixerStripKind::Output, i);
            if (pluginHooks().load && value.hasProperty ("plugins"))
                pluginHooks().load (MixerStripKind::Output, i, value.getProperty ("plugins", {}));
        }
}

juce::var songTracksToVar (const Engine& engine, const ProjectInfo& info)
{
    juce::Array<juce::var> list;
    for (int i = 0; i < (int) info.songTracks.size() && i < kMaxSongTracks; ++i)
    {
        const auto& track = info.songTracks[(size_t) i];
        const auto s = SongTrackSettings::from (engine.songTrackParams (i));
        auto* o = new juce::DynamicObject();
        o->setProperty ("name", track.name);
        o->setProperty ("colour", track.colour);
        if (track.instrumentPreset >= 0 && track.instrumentPreset < InstrumentPresets::count())
            o->setProperty ("instrumentPreset", InstrumentPresets::get (track.instrumentPreset).id);
        if (track.captureScene >= 0)
            o->setProperty ("captureScene", track.captureScene);
        o->setProperty ("volume", s.volume);
        o->setProperty ("pan", s.pan);
        o->setProperty ("mute", s.mute);
        o->setProperty ("solo", s.solo);
        o->setProperty ("monitor", s.monitor);
        o->setProperty ("inputChannel", s.inputChannel);
        o->setProperty ("stereoInput", s.stereoInput);
        o->setProperty ("inputTrim", s.inputTrim);
        o->setProperty ("outputChannel", s.outputChannel);
        o->setProperty ("outputBus", s.outputBus);
        o->setProperty ("sendBus", s.sendBus);
        o->setProperty ("sendLevel", s.sendLevel);
        o->setProperty ("fx", fxStackToVar (track.fx, engine.getSongTrackChain (i)));
        list.add (juce::var (o));
    }
    return juce::var (list);
}

SongTrackInfo makeSongTrack (int index, const juce::String& name)
{
    SongTrackInfo t;
    t.name = name;
    t.colour = index;
    t.fx = trackChain();   // the whole chain, all off
    return t;
}

/** The SONG tracks of the saved `song`; a project saved before SONG tracks gets one per item track
    index used (the items of takes that could not be read included), named after the LOOPER track
    the items sat on, with default settings. */
static void loadSongTracks (ProjectInfo& info, const juce::var& song)
{
    info.songTracks.clear();
    if (const auto* list = song.getProperty ("tracks", {}).getArray())
    {
        for (const auto& v : *list)
        {
            if ((int) info.songTracks.size() >= kMaxSongTracks)
                break;
            const auto index = (int) info.songTracks.size();
            auto t = makeSongTrack (index, v.getProperty ("name", "Track " + juce::String (index + 1)).toString());
            t.colour = std::max (0, (int) v.getProperty ("colour", index));
            t.instrumentPreset = InstrumentPresets::indexOf (v.getProperty ("instrumentPreset", "").toString().toRawUTF8());
            if (const auto scene = (int) v.getProperty ("captureScene", -1); scene >= 0 && scene < kMaxScenes)
                t.captureScene = scene;
            if (v.hasProperty ("fx"))
            {
                const auto fx = fxStackFromVar (v.getProperty ("fx", {}));
                t.fx = isVocalChain (fx) ? fx : toTrackChain (fx).chain;
            }
            auto& s = t.settings;
            s.volume = mixerValue (v.getProperty ("volume", {}), 1.0f, 0.0f, VolumeLaw::kMaxTrackGain);
            s.pan = mixerValue (v.getProperty ("pan", {}), 0.0f, -1.0f, 1.0f);
            s.mute = (bool) v.getProperty ("mute", false);
            s.solo = (bool) v.getProperty ("solo", false);
            s.monitor = (bool) v.getProperty ("monitor", true);
            s.inputChannel = juce::jlimit (0, kMaxDeviceChannels - 1, (int) v.getProperty ("inputChannel", 0));
            s.stereoInput = (bool) v.getProperty ("stereoInput", false);
            s.inputTrim = mixerValue (v.getProperty ("inputTrim", {}), 1.0f, 0.0f, 4.0f);
            s.outputChannel = std::max (0, (int) v.getProperty ("outputChannel", 0));
            s.outputBus = readBus (v.getProperty ("outputBus", kMixerHardware));
            s.sendBus = readBus (v.getProperty ("sendBus", kMixerHardware));
            s.sendLevel = mixerValue (v.getProperty ("sendLevel", {}), 0.5f, 0.0f, 1.0f);
            info.songTracks.push_back (std::move (t));
        }
        return;
    }

    int used = 0;
    for (const auto& item : info.songItems)
        used = std::max (used, item.track + 1);
    for (const auto& kept : info.unloadedSongTakes)   // their items come back on these lanes
        if (const auto* list = kept.getProperty ("items", {}).getArray())
            for (const auto& o : *list)
                used = std::max (used, (int) o.getProperty ("track", 0) + 1);
    for (int i = 0; i < used && i < kMaxSongTracks; ++i)
    {
        const auto& named = info.trackNames[(size_t) i];
        info.songTracks.push_back (makeSongTrack (i, named.isEmpty() ? "Track " + juce::String (i + 1) : named));
    }
}

void installSongTracks (Engine& engine, const ProjectInfo& info)
{
    const auto count = std::min ((int) info.songTracks.size(), kMaxSongTracks);
    for (int st = 0; st < kMaxSongTracks; ++st)
    {
        engine.setSongInstrumentPreset (st, st < count ? info.songTracks[(size_t) st].instrumentPreset : -1);
        if (st < count)
        {
            info.songTracks[(size_t) st].settings.apply (engine.songTrackParams (st));
            info.applyFxStack (engine, MixerStripKind::SongTrack, st);
        }
        else
        {
            SongTrackSettings {}.apply (engine.songTrackParams (st));
            if (engine.getSongTrackChain (st) != nullptr)
                engine.setSongTrackChain (st, nullptr);
        }
    }
    engine.setNumSongTracks (count);
}

static bool restoreProject (Engine& engine, ProjectInfo& info, const juce::File& folder, juce::String& error,
                            TrackInput newTrackInput, const InputUsable& usable, const ProjectState* memory)
{
    const auto file = memory ? juce::File() : folder.getChildFile (kProjectFileName);
    if (! memory && ! file.existsAsFile())
    {
        error = "No " + juce::String (kProjectFileName) + " in " + folder.getFullPathName();
        return false;
    }

    const auto root = memory ? memory->settings : juce::JSON::parse (file.loadFileAsString());
    const auto format = root.getProperty ("format", "").toString();
    if (! root.isObject() || ! format.startsWith (kFormatV1))
    {
        error = "Not a LoopMind project";
        return false;
    }
    // An older version is converted below (version 1: LoopMind 4 and older, 2 and 3: 5.0 to 6.5).
    // Anything else must be this version: a newer project is refused here, before the session is touched, never half loaded.
    const bool version1 = format == kFormatV1;
    if (! version1 && (format != kFormat || (int) root.getProperty ("version", kFormatVersion) > kFormatVersion))
    {
        error = "This project was saved by a newer LoopMind (" + root.getProperty ("requires", "a newer version").toString()
                + "). Update LoopMind to open it.";
        return false;
    }

    // A failed undo must leave the playing session intact. The message thread is the only
    // producer, so the audio thread can only increase the free space during this restore.
    std::vector<Engine::PreparedClip> prepared;
    if (memory)
    {
        // Reset, grid, transport (up to 16), selection, beat pattern, and each scene's mutes,
        // loop and master. Reserve room for all of these as well as the clip installs.
        constexpr int controls = 2 + 16 + 1 + kMetronomeBeatCount + 3 * kMaxScenes;
        if (engine.freeCommandSlots() < controls + (int) memory->loops.size())
        {
            error = "The engine command queue is busy. Try again.";
            return false;
        }
        try
        {
            prepared.reserve (memory->loops.size());
            for (const auto& loop : memory->loops)
            {
                const auto& samples = *loop.audio;
                const float* data[] { samples.front().data(), samples.back().data() };
                prepared.push_back (engine.prepareClip (loop.track, loop.scene, data, (int) samples.size(),
                                                        (int64_t) samples.front().size(), loop.exact, loop.layers));
                if (! prepared.back())
                {
                    error = "Could not restore loop audio. Check available memory.";
                    return false;
                }
            }
        }
        catch (const std::bad_alloc&)
        {
            error = "Not enough memory to restore loops.";
            return false;
        }
    }

    engine.song().stop();
    postSimple (engine, Command::Type::ResetAll);

    // Older manifests without grid sizes used four tracks, even if fewer had clips.
    const auto nt = juce::jlimit (1, kMaxTracks, (int) root.getProperty ("numTracks", 4));
    const auto ns = juce::jlimit (1, kMaxScenes, (int) root.getProperty ("numScenes", kDefaultSceneCount));
    int firstTrack = 0;
    TrackSlots slots { nt, 0 };
    {
        if (const auto* tracks = root.getProperty ("tracks", {}).getArray())
            for (int t = 0; t < tracks->size() && t < nt; ++t)
                if ((bool) tracks->getReference (t).getProperty ("unused", false))
                    slots.unused = (uint16_t) (slots.unused | (1u << t));
        slots = slots.trimmed();
        engine.setTrackSlots (slots, ns);
        firstTrack = slots.nearest (0);
    }

    info = ProjectInfo();
    info.firstTrack = firstTrack;
    info.folder = folder;
    const bool older = version1 || (int) root.getProperty ("version", 2) < kFormatVersion;
    info.saveAsCopy = older || folder.getFileName().startsWith ("Unsaved-");
    info.loadPending = true;   // save waits until the engine has applied what is posted here
    info.loadBlock = engine.transport().blocksProcessed.load();   // (set again when all is posted)
    resetMixer (engine, newTrackInput);   // the remembered input, until the project names its board input below
    loadMixer (engine, info, root.getProperty ("mixer", {}));

    std::array<bool, kMaxTracks> legacyPrintedTracks {};
    std::vector<ProjectMigration::Track> oldTracks;   // version 1: what each track played through
    // an older project: what the loops of a cell played through (null: finished audio already)
    std::array<std::array<std::shared_ptr<const ProjectMigration::Track>, kMaxScenes>, kMaxTracks> played;
    if (const auto* tracks = root.getProperty ("tracks", {}).getArray())
    {
        for (int t = 0; t < tracks->size() && t < kMaxTracks; ++t)
        {
            const auto& v = tracks->getReference (t);
            auto& tp = engine.trackParams (t);
            if ((bool) v.getProperty ("unused", false))
            {
                tp.monitor.store (false);
                continue;
            }
            info.trackNames[(size_t) t] = v.getProperty ("name", info.trackNames[(size_t) t]).toString();
            // linear gain, 1 = 0 dB, in every format version: older projects keep their level
            // (the controls only gained +12 dB of headroom above unity, see VolumeLaw.h)
            tp.volume.store (mixerValue (v.getProperty ("volume", {}), 1.0f, 0.0f, VolumeLaw::kMaxTrackGain));
            tp.pan.store ((float) (double) v.getProperty ("pan", 0.0));
            tp.mute.store ((bool) v.getProperty ("mute", false));
            tp.solo.store ((bool) v.getProperty ("solo", false));
            tp.monitor.store ((bool) v.getProperty ("firstSceneMonitor", v.getProperty ("monitor", true)));
            // WAVs printed by a much older LoopMind, clip by clip
            legacyPrintedTracks[(size_t) t] = v.hasProperty ("printFx") && (bool) v.getProperty ("printFx", true);
            tp.inputChannel.store ((int) v.getProperty ("inputChannel", t));
            tp.stereoInput.store ((bool) v.getProperty ("stereoInput", false));
            tp.outputChannel.store ((int) v.getProperty ("outputChannel", 0));
            tp.inputTrim.store (mixerValue (v.getProperty ("inputTrim", {}), 1.0f, 0.0f, 4.0f));
            tp.outputBus.store (readBus (v.getProperty ("outputBus", kMixerHardware)));
            tp.sendBus.store (readBus (v.getProperty ("sendBus", kMixerHardware)));
            tp.sendLevel.store (mixerValue (v.getProperty ("sendLevel", {}), 0.5f, 0.0f, 1.0f));
            if (const auto vocals = v.getProperty ("vocalFx", {}); vocals.isObject())
            {
                info.vocalFx[(size_t) t] = toVocalChain (fxStackFromVar (vocals.getProperty ("fx", {})));
                info.vocalStyle[(size_t) t] = vocals.getProperty ("style", {}).toString();
                info.setVocalFx (engine, t, (bool) vocals.getProperty ("on", false));
            }
            // What the track is in scene s (`state`: its own keys, or a "sceneStates" entry). Scene 0
            // is the one in view once the engine is reset, unless a pedal goes to another while
            // this loads (follow moves the view then): each write asks which one it is.
            const auto loadState = [&] (const juce::var& state, int s)
            {
                FxStackConfig playbackStack;
                if (const auto playback = state.getProperty ("playbackFx", {}); playback.isArray() && playback.size() > 0)
                    playbackStack = trackChainFromVar (playback, info, t, -1);
                (s == info.viewScene ? info.playbackFx[(size_t) t] : info.sceneTracks[(size_t) t][(size_t) s].playbackFx) = playbackStack;
                engine.setScenePlaybackFx (t, s, playbackStack);
                InstrumentTracks::fromVar (engine, info, t, state.getProperty ("instrument", {}), s);
                if (engine.getSceneInstrument (t, s) == nullptr)
                    return;
                // Only an instrument track has FX of its own: its chain (a stack saved before the
                // fixed chain is mapped onto it, same rules as presets), its plugins, its Live FX.
                SceneStates::ensureChain (engine, t);
                auto values = engine.sceneValues (t, s);
                values.liveFx = (bool) state.getProperty ("liveFx", true);
                const auto fx = trackChainFromVar (state.getProperty ("fx", {}), info, t, -1);
                if (older && ! version1)
                {
                    auto old = std::make_shared<ProjectMigration::Track>();
                    old->instrument = true;
                    old->fx = fx;
                    old->plugins = state.getProperty ("plugins", {});
                    old->liveFx = values.liveFx;
                    old->replayFx = (bool) state.getProperty ("replayFx", true);
                    old->replayFxChanges = (bool) state.getProperty ("replayFxChanges", true);
                    old->playbackFx = ! playbackStack.empty();
                    old->pluginInstrument = state.getProperty ("instrument", {}).getProperty ("plugin", {}).getProperty ("name", "").toString();
                    played[(size_t) t][(size_t) s] = std::move (old);
                }
                values.fx = {};
                values.fx.count = std::min ((int) fx.size(), kMaxFxSlots);
                std::copy_n (fx.begin(), values.fx.count, values.fx.slots.begin());
                engine.setSceneValues (t, s, values);
                if (s == info.viewScene)
                    info.trackFx[(size_t) t] = fx;
                if (state.hasProperty ("plugins"))
                    SceneStates::loadPlugins (engine, t, s, state.getProperty ("plugins", {}));
            };
            for (int s = 0; s < kMaxScenes; ++s)
                if (const auto from = SceneStates::saved (v, s); from.sameAs >= 0)
                {
                    SceneStates::share (engine, info, t, from.sameAs, s);
                    played[(size_t) t][(size_t) s] = played[(size_t) t][(size_t) from.sameAs];
                }
                else
                    loadState (from.state, s);
            if (const auto* monitors = v.getProperty ("kindMonitors", {}).getArray(); monitors != nullptr && monitors->size() == 2)
                for (const bool kind : { false, true })
                    engine.setMonitorOfKind (t, kind, (bool) monitors->getReference (kind ? 1 : 0));
            const bool instrument = engine.getTrackInstrument (t) != nullptr;
            if (instrument)
            {
                // the MON it had as an audio track (4.0.1 kept it in "audioFxBeforeInstrument")
                const auto monitor = v.hasProperty ("audioMonitor") ? v.getProperty ("audioMonitor", {})
                                                                    : v.getProperty ("audioFxBeforeInstrument", {}).getProperty ("monitor", {});
                if (monitor.isBool())
                {
                    info.audioMonitorBeforeInstrument[(size_t) t] = (bool) monitor;
                    if (! v.hasProperty ("kindMonitors"))   // (an instrument in every scene)
                        engine.setMonitorOfKind (t, false, (bool) monitor);
                }
            }
            if (version1)
            {
                // what its loops played through, for the conversion below
                ProjectMigration::Track old;
                old.instrument = instrument;
                old.fx = instrument ? info.trackFx[(size_t) t] : trackChainFromVar (v.getProperty ("fx", {}), info, t, -1);
                if (const auto* overrides = v.getProperty ("sceneFx", {}).getArray())
                    for (const auto& entry : *overrides)
                    {
                        const auto scene = (int) entry.getProperty ("scene", -1);
                        const auto stack = entry.getProperty ("fx", {});
                        if (scene >= 0 && scene < kMaxScenes && stack.isArray())
                            old.scenes[(size_t) scene] = trackChainFromVar (stack, info, t, scene);
                    }
                old.plugins = v.getProperty ("plugins", {});
                old.pluginInstrument = v.getProperty ("instrument", {}).getProperty ("plugin", {}).getProperty ("name", "").toString();
                old.monitor = tp.monitor.load();
                old.liveFx = (bool) v.getProperty ("liveFx", true);
                old.replayFx = (bool) v.getProperty ("replayFx", true);
                old.replayFxChanges = (bool) v.getProperty ("replayFxChanges", true);
                old.input = { tp.inputChannel.load(), tp.stereoInput.load() };
                old.inputTrim = tp.inputTrim.load();
                played[(size_t) t].fill (std::make_shared<const ProjectMigration::Track> (old));
                oldTracks.push_back (std::move (old));
            }
        }
    }

    // Every scene's mutes (posted after ResetAll and the grid size). A project from before
    // per-scene mutes (or a scene it has no entry for) mutes in every scene what its track's
    // "mute" muted: it plays as it did.
    {
        const auto* tracks = root.getProperty ("tracks", {}).getArray();
        std::array<bool, kMaxTracks> trackMute {};
        for (int t = 0; t < kMaxTracks; ++t)
            trackMute[(size_t) t] = engine.trackParams (t).mute.load();   // (setSceneMutes may change it below)
        for (int s = 0; s < kMaxScenes; ++s)
        {
            uint32_t mask = 0;
            for (int t = 0; t < kMaxTracks; ++t)
            {
                bool muted = trackMute[(size_t) t];
                if (tracks != nullptr && t < tracks->size())
                    if (const auto* perScene = tracks->getReference (t).getProperty ("sceneMutes", {}).getArray();
                        perScene != nullptr && s < perScene->size())
                        muted = (bool) perScene->getReference (s);
                if (muted)
                    mask |= 1u << t;
            }
            engine.setSceneMutes (s, mask);
        }
    }

    // The input chain. Version 2: the project's. Version 1: the sound of the track that was
    // live when LoopMind 4 opened the project (its scene 1 chain when that scene had its own),
    // with that track's plugins, trim and input; no audio track: the app's default sound.
    if (! version1)
    {
        const auto input = root.getProperty ("inputFx", {});
        info.inputFx = toTrackChain (fxStackFromVar (input.getProperty ("fx", {}))).chain;
        info.inputFxLoaded = true;
        const auto where = input.getProperty ("input", {});
        const TrackInput boardInput { (int) where.getProperty ("channel", 0), (bool) where.getProperty ("stereo", false) };
        if (where.isObject() && boardInput.valid())
            engine.setBoardInput (boardInput);
        engine.setBoardTrim (mixerValue (input.getProperty ("trim", {}), 1.0f, 0.0f, 4.0f));
        if (pluginHooks().load && input.hasProperty ("plugins"))
            pluginHooks().load (MixerStripKind::Input, 0, input.getProperty ("plugins", {}));
    }
    else if (const auto source = ProjectMigration::inputSource (oldTracks); source >= 0)
    {
        const auto& old = oldTracks[(size_t) source];
        info.inputFx = old.fxFor (0);
        info.inputFxLoaded = true;
        if (old.input.valid())
            engine.setBoardInput (old.input);
        engine.setBoardTrim (old.inputTrim);
        if (pluginHooks().load && old.hasPlugins())
            pluginHooks().load (MixerStripKind::Input, 0, old.plugins);
    }
    // a board input this device lacks or has disabled stays as chosen; the open message says so
    info.inputNote = boardInputNote (engine, usable);
    // the tracks beyond the project's count wait on its board input (adding one puts it there too)
    setNewTrackInput (engine, nt, engine.boardInput());
    if (version1)
    {
        const auto source = ProjectMigration::inputSource (oldTracks);
        for (size_t t = 0; t < oldTracks.size(); ++t)
        {
            const auto& old = oldTracks[t];
            if (engine.recordsBoardInput ((int) t))
                engine.trackParams ((int) t).inputTrim.store (1.0f);   // its trim was before its chain: the board trim now
            // a track that had another sound than the one the input chain starts from: say so
            // (4.x gave a new track the live track's sound, so most tracks match)
            if (! old.instrument && (int) t != source && source >= 0 && (int) t < nt
                && ! fxStackIsDry (old.fx) && ! (old.fx == oldTracks[(size_t) source].fx))
                info.fxNotes.add ("Track " + juce::String ((int) t + 1) + " had effects of its own: its loops keep them, new takes use the Input FX");
        }
    }

    installTrackChains (engine, info);   // the input chain and every instrument track's

    if (const auto* scenes = root.getProperty ("scenes", {}).getArray())
        for (int s = 0; s < scenes->size() && s < kMaxScenes; ++s)
            info.sceneNames[(size_t) s] = scenes->getReference (s).toString();

    const auto rate = engine.getSampleRate();
    const auto savedRate = (double) root.getProperty ("sampleRate", rate);
    const bool rateDiffers = savedRate > 0 && std::abs (savedRate - rate) > 0.5;
    const auto ratio = rateDiffers ? rate / savedRate : 1.0;
    const auto savedMaster = (int64_t) (juce::int64) root.getProperty ("masterLength", (juce::int64) 0);
    const auto master = rateDiffers ? (int64_t) std::llround ((double) savedMaster * ratio) : savedMaster;

    // Per-scene loop lengths. A project saved before scene loops has none: each scene that
    // holds clips gets its shortest clip as its loop length (computed below, after resampling).
    const auto* savedSceneLoops = root.getProperty ("sceneLoops", {}).getArray();
    std::array<int64_t, kMaxScenes> savedSceneLength {}, sceneLength {}, shortestClip {};
    std::array<double, kMaxScenes> sceneTempo {};
    if (savedSceneLoops != nullptr)
        for (int s = 0; s < savedSceneLoops->size() && s < kMaxScenes; ++s)
        {
            const auto& loop = savedSceneLoops->getReference (s);
            savedSceneLength[(size_t) s] = (int64_t) (juce::int64) loop.getProperty ("length", (juce::int64) 0);
            sceneLength[(size_t) s] = rateDiffers ? (int64_t) std::llround ((double) savedSceneLength[(size_t) s] * ratio)
                                                  : savedSceneLength[(size_t) s];
            sceneTempo[(size_t) s] = (double) loop.getProperty ("bpm", 0.0);
        }

    // Clips: read them all (1), render an older project's loops that played through effects (2),
    // then install (3).
    struct PendingClip
    {
        juce::var entry;
        int track = 0, scene = 0, layers = 1;
        int savedScene = 0;        // the scene it had: another one when it waited for a cell
        bool late = false;         // an earlier open kept it: its scene may have no length of its own
        std::vector<std::vector<float>> data;
        double exact = 0.0;
        std::shared_ptr<LoopStack> stack;
        juce::var midi;            // its MIDI ("midi"; void: an audio take or an older project)
        double midiRatio = 1.0;    // loaded length / saved length (a rate change)
        bool converted = false;    // it is rendered now (2)
        juce::String fileName;
        int printLatency = 0;      // how much later its audio is than the take: it was rendered (2)
        bool unrendered = false;   // it had to be rendered through its effects (2) and could not be
    };
    std::vector<PendingClip> pending;
    std::vector<ProjectMigration::Bake> bakes;
    std::vector<size_t> bakeClip;   // bakes[i] renders pending[bakeClip[i]]
    const auto projectBpm = (double) root.getProperty ("bpm", 120.0);
    const bool freeMode = root.getProperty ("mode", "free").toString() != "tempo";
    // The tempo a scene's loops played at, as Engine::activateScene finds it. The project's tempo is
    // only that of the scene in view at the save: a scene filled by a copy or a drop and never
    // launched has none of its own saved ("bpm" 0) and played at the one its length gives.
    std::array<int64_t, kMaxScenes> playedLength = savedSceneLength;
    if (savedSceneLoops == nullptr)
        if (const auto* clips = root.getProperty ("clips", {}).getArray())
            for (const auto& c : *clips)
            {
                const auto t = (int) c.getProperty ("track", -1), s = (int) c.getProperty ("scene", -1);
                const auto length = (int64_t) (juce::int64) c.getProperty ("length", (juce::int64) 0);
                if (t < 0 || t >= nt || s < 0 || s >= ns || length <= 0)
                    continue;
                auto& shortest = playedLength[(size_t) s];
                shortest = shortest == 0 ? length : std::min (shortest, length);
            }
    const auto numerator = std::clamp ((int) root.getProperty ("numerator", 4), 1, 32);
    const auto denominator = std::clamp ((int) root.getProperty ("denominator", 4), 1, 32);
    const auto tempoOf = [&] (int s)
    {
        const auto length = playedLength[(size_t) s];
        return freeMode && length > 0 ? TempoGrid::freeTempo (savedRate > 0.0 ? savedRate : rate, length, sceneTempo[(size_t) s], numerator, denominator)
                                      : projectBpm;
    };

    // Every loop gets a cell first: its own, unless another loop has that one or its track or scene is
    // gone. Such a loop (saved in kWaitingClips) takes a free cell of its track, and without one it
    // stays in the project and is named in the open message.
    struct SavedClip
    {
        juce::var entry;
        int track = -1, scene = -1;   // its cell now (-1: none)
        bool waited = false;
    };
    std::vector<SavedClip> savedClips;
    {
        std::array<std::array<bool, kMaxScenes>, kMaxTracks> taken {};
        const auto take = [&] (SavedClip& clip, int t, int s)
        {
            if (! slots.used (t) || s < 0 || s >= ns || taken[(size_t) t][(size_t) s])
                return false;
            taken[(size_t) t][(size_t) s] = true;
            clip.track = t;
            clip.scene = s;
            return true;
        };
        for (const auto* key : { "clips", kWaitingClips })
            if (const auto* clips = root.getProperty (key, {}).getArray())
                for (const auto& c : *clips)
                {
                    SavedClip clip { c };
                    clip.waited = ! take (clip, (int) c.getProperty ("track", -1), (int) c.getProperty ("scene", -1)) || key == kWaitingClips;
                    savedClips.push_back (std::move (clip));
                }
        for (auto& clip : savedClips)   // (after every loop that has its own)
            if (clip.track < 0)
            {
                const auto t = (int) clip.entry.getProperty ("track", -1), own = (int) clip.entry.getProperty ("scene", -1);
                for (int n = 0, from = std::clamp (own + 1, 0, ns); n < ns; ++n)
                    if (take (clip, t, (from + n) % ns))
                        break;
            }
    }
    if (! savedClips.empty())
    {
        pending.reserve (savedClips.size());   // Bake::audio points into it
        for (const auto& [c, cellTrack, cellScene, waited] : savedClips)
        {
            // where it was saved (what it played through), and the cell it gets now
            const auto t = (int) c.getProperty ("track", -1);
            const auto s = (int) c.getProperty ("scene", -1);
            const bool known = t >= 0 && t < kMaxTracks && s >= 0 && s < kMaxScenes;

            if (! waited)
                info.clipNames[(size_t) t][(size_t) s] = c.getProperty ("name", "").toString();
            const auto rel = c.getProperty ("file", "").toString();
            const auto audioFile = projectAudioFile (folder, rel);   // {} for any path but audio/<name>.wav
            const auto savedLength = (int64_t) (juce::int64) c.getProperty ("length", (juce::int64) 0);
            const auto savedExact = (double) c.getProperty ("exactLength", (double) savedLength);
            const auto layers = (int) c.getProperty ("layers", 1);

            // What becomes of the loop. An older project's loop that played through effects is
            // rendered through them (2); `convert` is what that needs. A loop that cannot be
            // read, rendered or installed now stays in the project as `kept`: its entry with
            // "convert", so it is rendered when the project (this version by then) is opened
            // again, never installed dry as a final loop. An entry with "convert" is such a loop,
            // from version 1 or later: it goes first, its cell may be something else by now.
            const bool savedPrinted = (bool) c.getProperty ("printedFx", c.getProperty ("legacyPrintedFx", known && legacyPrintedTracks[(size_t) t]));
            const auto* old = known ? played[(size_t) t][(size_t) s].get() : nullptr;
            bool convertIt = false;
            juce::var convert, kept = c;
            if (! version1 && c.getProperty ("convert", {}).isObject())
            {
                convert = c.getProperty ("convert", {});
                convertIt = true;
            }
            else if (old != nullptr)
            {
                // (whether it has recorded effect changes does not depend on its length)
                const auto fate = ProjectMigration::fateOf (*old, s, savedPrinted,
                                                            ! fxAutomationFromVar (c.getProperty ("fxChanges", {}), 1).empty());
                convertIt = fate == ProjectMigration::Fate::Print;
                kept = c.clone();
                if (auto* entry = kept.getDynamicObject())
                {
                    if (convertIt)
                    {
                        auto* o = new juce::DynamicObject();
                        convert = juce::var (o);
                        o->setProperty ("fx", fxStackToVar (old->fxFor (s), nullptr));
                        if (old->hasPlugins())
                            o->setProperty ("plugins", old->plugins);
                        o->setProperty ("replayFxChanges", old->replayFxChanges);
                        o->setProperty ("bpm", tempoOf (s));
                        entry->setProperty ("convert", convert);
                    }
                    // (saved in this version, its notes would pass for ones that lie on their sound)
                    if (const auto notes = kept.getProperty ("midi", {}); notes.isObject())
                    {
                        if (const auto take = MidiJson::fromVar (notes);
                            take != nullptr && ProjectMigration::playedOn (*take, old->pluginInstrument))
                            notes.getDynamicObject()->setProperty ("early", true);
                        if (layers > 1)
                            notes.getDynamicObject()->setProperty ("gaps", (int) MidiGap::kMaybeOther);
                    }
                }
            }

            if (cellTrack < 0)
            {
                info.unloadedClips.add (unloadedEntry (kept, savedRate));
                info.unplaced.emplace_back (t, s);
                continue;
            }

            // (an entry an earlier open kept is still at the rate of the project it came from)
            const auto clipRate = (double) c.getProperty ("sampleRate", savedRate);
            const bool ownRate = clipRate > 0.0 && std::abs (clipRate - savedRate) > 0.5;
            const auto clipRatio = ownRate ? rate / clipRate : ratio;
            ReadOptions opt;
            double exact = savedExact;
            if ((ownRate ? std::abs (clipRate - rate) > 0.5 : rateDiffers) && savedLength > 0)
            {
                const bool sceneLoop = savedSceneLength[(size_t) cellScene] > 0;
                const auto now = sceneLoop ? sceneLength[(size_t) cellScene] : master;
                const auto was = ownRate ? (int64_t) std::llround ((double) now / clipRatio)
                                         : sceneLoop ? savedSceneLength[(size_t) cellScene] : savedMaster;
                opt.exactLength = rescaledLength (savedLength, savedExact, was, now, clipRatio, exact);
                opt.cyclic = true;
            }

            juce::String err;
            std::vector<std::vector<float>> data;
            bool ok = audioFile != juce::File();
            if (! ok)
                err = "Clip file " + rel.quoted() + " is not a valid project WAV";
            else
                ok = readAudio (audioFile, rate, data, err, opt);
            if (! ok)
            {
                error += err + "\n";
                info.unloadedClips.add (unloadedEntry (kept, savedRate));   // kept in the project, file never deleted
                if (convertIt)
                    info.unconverted.emplace_back (t, s);
                continue;
            }

            PendingClip clip;
            clip.entry = kept;
            clip.track = cellTrack;
            clip.scene = cellScene;
            clip.savedScene = s;
            clip.late = waited || c.hasProperty ("sampleRate");
            clip.layers = layers;
            clip.exact = exact;
            clip.fileName = audioFile.getFileName();
            const auto length = (int64_t) data[0].size();
            if (shortestClip[(size_t) cellScene] == 0 || length < shortestClip[(size_t) cellScene])
                shortestClip[(size_t) cellScene] = length;
            // (a stack's members hold no effects: once its mix is rendered through them it is one loop)
            if (c.hasProperty ("stack") && ! convertIt)
            {
                juce::String stackError;
                clip.stack = LoopStacks::load (c.getProperty ("stack", {}), folder, rate, clipRate, length,
                                               exact > 0.0 ? exact : (double) length, stackError);
                if (clip.stack == nullptr)
                {
                    error += stackError + " (the loop stack loads as one loop; its layers stay in the project"
                                          " and come back when every file can be read)\n";
                    // its members' files stay on disk: a save never deletes what it could not open
                    LoopStacks::referencedFiles (c.getProperty ("stack", {}), info.keptFiles);
                    clip.stack = LoopStacks::keepUnread (c.getProperty ("stack", {}), clipRate, length,
                                                         exact > 0.0 ? exact : (double) length);
                }
            }
            clip.data = std::move (data);
            if (clip.stack == nullptr && c.hasProperty ("midi"))
            {
                clip.midi = c.getProperty ("midi", {});
                clip.midiRatio = savedLength > 0 ? (double) length / (double) savedLength : 1.0;
            }

            clip.converted = convertIt;
            if (convertIt)
            {
                // the chain it played through
                ProjectMigration::Bake bake;
                bake.track = cellTrack;
                bake.scene = cellScene;
                bake.layers = layers;
                bake.stack = fxStackFromVar (convert.getProperty ("fx", {}));
                if ((bool) convert.getProperty ("replayFxChanges", true))
                    bake.points = fxAutomationFromVar (c.getProperty ("fxChanges", {}), length);
                const auto plugins = convert.getProperty ("plugins", {});
                bake.plugins = plugins.isArray() && plugins.size() > 0 ? plugins : juce::var();
                bake.bpm = (double) convert.getProperty ("bpm", projectBpm);
                bake.rate = rate;
                bake.hasNotes = clip.midi.isObject();
                bakes.push_back (std::move (bake));
                bakeClip.push_back (pending.size());
            }
            pending.push_back (std::move (clip));
        }
    }

    // (2) an older project's loops as they sounded
    if (! bakes.empty())
    {
        for (size_t i = 0; i < bakes.size(); ++i)
            bakes[i].audio = &pending[bakeClip[i]].data;
        ProjectMigration::render (bakes, info.fxNotes);
        // a loop that could not be rendered is not installed dry: it stays in the project (3)
        int done = 0;
        for (size_t i = 0; i < bakes.size(); ++i)
        {
            const auto& bake = bakes[i];
            auto& clip = pending[bakeClip[i]];
            clip.unrendered = ! bake.done;
            if (! bake.done)
                continue;
            ++done;
            clip.printLatency = bake.latency;
            const auto where = "Track " + juce::String (bake.track + 1) + ", scene " + juce::String (bake.scene + 1);
            for (const auto& piece : bake.missing)
            {
                auto& all = info.convertedWithout;
                auto entry = std::find_if (all.begin(), all.end(), [&piece] (const auto& e) { return e.piece == piece; });
                if (entry == all.end())
                    entry = all.insert (all.end(), ProjectInfo::ConvertedWithout { piece, {} });
                entry->loops.emplace_back (bake.track, bake.scene);
            }
            if (clip.entry.hasProperty ("stack"))
                info.flattenedStacks.emplace_back (bake.track, bake.scene);
            if (const auto& old = played[(size_t) bake.track][(size_t) bake.scene];
                old != nullptr && old->instrument && old->replayFx && ! old->liveFx)
                info.fxNotes.add (where + ": Live FX is off, so new takes are recorded without its effects");
            if (! older)
            {
                // The recording it was made from: no backup is taken of a project of this version.
                info.keptFiles.addIfNotAlreadyThere (clip.entry.getProperty ("file", "").toString());
                LoopStacks::referencedFiles (clip.entry.getProperty ("stack", {}), info.keptFiles);
                // Converted without a piece, this project is the only one that can still convert it fully;
                // and the only one with the separate layers of a loop stack.
                info.saveAsCopy = info.saveAsCopy || ! bake.missing.isEmpty() || clip.entry.hasProperty ("stack");
            }
        }
        if (done > 0)
            info.fxNotes.insert (0, juce::String (done) + (done == 1 ? " loop was" : " loops were")
                                    + " rendered through the effects of " + (done == 1 ? "its track" : "their tracks")
                                    + ": every loop is finished audio now."
                                    + (older ? " The original project is unchanged." : ""));
    }

    // (3)
    std::array<bool, kMaxScenes> lateLength {};   // scenes that take their length from such a loop
    for (auto& clip : pending)
    {
        if (clip.unrendered)
        {
            info.unloadedClips.add (unloadedEntry (clip.entry, savedRate));   // with its "convert": rendered when the project is opened again
            info.unconverted.emplace_back (clip.track, clip.savedScene);
            continue;
        }
        const auto& data = clip.data;
        const float* ptrs[2] = { data[0].data(), data[std::min<size_t> (1, data.size() - 1)].data() };
        const auto length = (int64_t) data[0].size();
        const auto tag = clip.stack != nullptr ? LoopStacks::newTag() : 0u;
        const auto notes = MidiJson::fromVar (clip.midi);
        const auto midiTag = notes != nullptr ? MidiTakes::newTag() : 0u;
        if (! engine.installClip (clip.track, clip.scene, ptrs, (int) data.size(), length, clip.exact, clip.layers,
                                  tag, nullptr, midiTag))
        {
            error += "Engine command queue is full (or not enough memory): " + clip.fileName + "\n";
            info.unloadedClips.add (unloadedEntry (clip.entry, savedRate));   // kept in the project, file never deleted
            if (clip.entry.hasProperty ("convert"))
                info.unconverted.emplace_back (clip.track, clip.savedScene);
            clip.data = {};
            continue;
        }
        if (clip.late)
        {
            info.clipNames[(size_t) clip.track][(size_t) clip.scene] = clip.entry.getProperty ("name", "").toString();
            if (clip.scene != clip.savedScene)
                info.relocated.push_back ({ clip.track, clip.savedScene, clip.scene });
            // a scene that held no loop at the save takes its length from this one, as a recording would
            if (freeMode && savedSceneLoops != nullptr && sceneLength[(size_t) clip.scene] == 0)
                lateLength[(size_t) clip.scene] = true;
        }
        if (clip.stack != nullptr)
        {
            clip.stack->pendingTag = tag;
            clip.stack->pendingBlock = engine.transport().blocksProcessed.load();
            info.loopStacks[(size_t) clip.track][(size_t) clip.scene] = std::move (clip.stack);
        }
        else if (notes != nullptr)
        {
            notes->cyclic = true;
            notes->rescale (clip.midiRatio);
            // (nothing was kept then of what an overdub held beside its notes)
            if (clip.layers > 1 && (older || clip.converted))
                notes->gaps |= MidiGap::kMaybeOther;
            ProjectMigration::alignNotes (*notes, engine.getSceneInstrument (clip.track, clip.scene), older,
                                          played[(size_t) clip.track][(size_t) clip.scene].get(), clip.printLatency);
            MidiTakes::restoreLoop (info, clip.track, clip.scene, notes, midiTag);
        }
        clip.data = {};   // the engine has its copy
    }

    {
        juce::StringArray problems;
        const auto songVar = root.getProperty ("song", {});
        if (memory)
        {
            info.songItems = memory->song;
            info.songNextId = memory->nextId;
            info.clipNames = memory->names;
            for (const auto& entry : memory->unloadedClips) info.unloadedClips.add (entry.clone());
            for (const auto& entry : memory->unloadedTakes) info.unloadedSongTakes.add (entry.clone());
            info.keptFiles = memory->kept;
            for (size_t i = 0; i < memory->loops.size(); ++i)
            {
                const auto& loop = memory->loops[i];
                const auto tag = loop.stack ? LoopStacks::newTag() : 0u;
                const auto midiTag = loop.midi ? MidiTakes::newTag() : 0u;
                if (! engine.postClip (std::move (prepared[i]), tag, nullptr, midiTag))
                {
                    error = "Engine command queue is full.";
                    return false;
                }
                if (loop.midi)
                    MidiTakes::restoreLoop (info, loop.track, loop.scene, loop.midi, midiTag);
                if (loop.stack)
                {
                    auto copy = loop.stack->clone();
                    copy->pendingTag = tag;
                    copy->pendingRevision = copy->mixedRevision;
                    copy->pendingBlock = engine.transport().blocksProcessed.load();
                    info.loopStacks[(size_t) loop.track][(size_t) loop.scene] = std::move (copy);
                }
            }
        }
        else
            SongIO::load (info, songVar, folder, rate, savedRate, problems);
        for (const auto& p : problems)
            error += p + "\n";
        loadSongTracks (info, songVar);
        installSongTracks (engine, info);
    }

    info.equalStems = (bool) root.getProperty ("equalStems", false);

    // transport settings last (installs may derive a tempo when no master exists yet). The
    // master goes in before the tempo, so a free-mode tempo locks to the right master.
    postSimple (engine, Command::Type::SetMode, root.getProperty ("mode", "free").toString() == "tempo" ? 1 : 0);
    postSimple (engine, Command::Type::SetTimeSignature, (int) root.getProperty ("numerator", 4), 0.0,
                (int) root.getProperty ("denominator", 4));
    postSimple (engine, Command::Type::SetMasterLength, master);
    postSimple (engine, Command::Type::SetTempo, 0, (double) root.getProperty ("bpm", 120.0));
    postSimple (engine, Command::Type::SetQuantize, (int) root.getProperty ("quantize", (int) Quantize::Bar));
    postSimple (engine, Command::Type::SetCountIn, (int) root.getProperty ("countInBars", 0));
    postSimple (engine, Command::Type::SetFreeBars, (int) root.getProperty ("freeBars", 0));
    if (const auto saved = root.getProperty ("clickTrack", {}); saved.isObject())
    {
        auto& click = engine.clickTrack();
        const auto* mutes = saved.getProperty ("sceneMutes", {}).getArray();
        for (int s = 0; s < kMaxScenes; ++s)
            click.mutes[(size_t) s].store (mutes != nullptr && s < mutes->size() ? (bool) mutes->getReference (s) : false);
        click.songMute.store ((bool) saved.getProperty ("songMute", false));
        click.songOff.store (click.songMute.load() && (bool) saved.getProperty ("songOff", false));
        click.solo.store ((bool) saved.getProperty ("solo", false));
        click.pan.store (juce::jlimit (-1.0f, 1.0f, (float) (double) saved.getProperty ("pan", 0.0)));
        click.exists.store (true);
    }
    postSimple (engine, Command::Type::SetMetronome, (bool) root.getProperty ("metronome", false) ? 1 : 0, 0.0, 0);
    postSimple (engine, Command::Type::SetMetronomeLevel, 0, (double) root.getProperty ("metronomeLevel", 0.5));
    postSimple (engine, Command::Type::SetMetronomeAccentLevel, 0, (double) root.getProperty ("metronomeAccentDb", 0.0));
    postSimple (engine, Command::Type::SetMetronomeSubdivisionLevel, 0, (double) root.getProperty ("metronomeSubdivisionDb", -12.0));
    postSimple (engine, Command::Type::SetMetronomeSubdivision, (int) root.getProperty ("metronomeSubdivision", 0));
    postSimple (engine, Command::Type::SetMetronomeSound, (int) root.getProperty ("metronomeSound", 0));
    postSimple (engine, Command::Type::SetMetronomeTiming, (int) root.getProperty ("metronomeTiming", 0));
    const auto pattern = root.getProperty ("metronomePattern", {});
    const auto* beats = pattern.getArray();
    const auto defaultBeats = defaultMetronomeBeats();
    for (int i = 0; i < kMetronomeBeatCount; ++i)
    {
        Command c;
        c.type = Command::Type::SetMetronomeBeat;
        c.track = i;
        c.i64 = beats != nullptr && i < beats->size() ? (int) (*beats)[i] : (int) defaultBeats[(size_t) i];
        engine.post (c);
    }
    if (root.hasProperty ("metronomeOutput"))
        postSimple (engine, Command::Type::SetMetronomeOutput, (int) root.getProperty ("metronomeOutput", 0));
    postSimple (engine, Command::Type::SetFeedback, 0, (double) root.getProperty ("feedback", 1.0));

    for (int s = 0; s < kMaxScenes; ++s)
    {
        if (lateLength[(size_t) s])
            continue;   // the install gave the scene its length, tempo and master
        Command loop;
        loop.type = Command::Type::SetSceneLoop;
        loop.scene = s;
        loop.i64 = s < ns ? (savedSceneLoops != nullptr ? sceneLength[(size_t) s] : shortestClip[(size_t) s]) : 0;
        loop.value = savedSceneLoops != nullptr ? sceneTempo[(size_t) s] : 0.0;
        engine.post (loop);
    }

    // the loop that set each scene's length (the loop-region editor lets only it trim L);
    // without one saved, the first installed clip of the scene keeps that role
    if (savedSceneLoops != nullptr)
        for (int s = 0; s < savedSceneLoops->size() && s < kMaxScenes; ++s)
        {
            const auto masterTrack = (int) savedSceneLoops->getReference (s).getProperty ("master", -2);
            if (masterTrack < -1 || lateLength[(size_t) s])
                continue;
            Command c;
            c.type = Command::Type::SetSceneMaster;
            c.scene = s;
            c.track = masterTrack;
            engine.post (c);
        }

    // a project saved with several monitoring tracks on one input (the old default was every track)
    // keeps one: the first track, which is the selected one once the load has reset the selection
    engine.enforceMonitorRule (nt, 0);
    info.loadBlock = engine.transport().blocksProcessed.load();   // all is posted: save counts blocks from here
    return error.isEmpty();
}

bool load (Engine& engine, ProjectInfo& info, const juce::File& folder, juce::String& error,
           TrackInput newTrackInput, const InputUsable& usable)
{
    return restoreProject (engine, info, folder, error, newTrackInput, usable, nullptr);
}

bool resampleSession (Engine& engine, ProjectInfo& info, double oldRate, juce::String& error)
{
    const auto newRate = engine.getSampleRate();
    if (oldRate <= 0 || newRate <= 0 || std::abs (oldRate - newRate) < 0.5)
        return true;

    const auto ratio = newRate / oldRate;
    const auto& ts = engine.transport();
    const auto oldMaster = ts.masterLength.load();
    const auto newMaster = (int64_t) std::llround ((double) oldMaster * ratio);
    const auto nt = ts.numTracks.load();
    const auto ns = ts.numScenes.load();

    postSimple (engine, Command::Type::SetMasterLength, newMaster);
    std::array<int64_t, kMaxScenes> oldScene {}, newScene {};
    for (int s = 0; s < kMaxScenes; ++s)
    {
        oldScene[(size_t) s] = ts.sceneLength[(size_t) s].load();
        newScene[(size_t) s] = (int64_t) std::llround ((double) oldScene[(size_t) s] * ratio);
        Command loop;
        loop.type = Command::Type::SetSceneLoop;
        loop.scene = s;
        loop.i64 = newScene[(size_t) s];
        loop.value = ts.sceneBpm[(size_t) s].load();
        engine.post (loop);
    }

    bool ok = true;
    struct Converted { int track, scene; std::shared_ptr<LoopStack> stack; };
    std::vector<Converted> stacks;   // put in place at the end: a copy of a clip may still need another cell's
    LoopStacks::ConvertedMembers members;
    for (int t = 0; t < nt; ++t)
    {
        for (int s = 0; s < ns; ++s)
        {
            ClipSnapshot snap;
            if (! engine.readClip (t, s, snap))
                continue;
            if (snap.state != ClipState::Playing && snap.state != ClipState::Stopped && snap.state != ClipState::Overdubbing)
                continue;

            double exact = 0.0;
            const bool sceneLoop = oldScene[(size_t) s] > 0;
            const auto was = sceneLoop ? oldScene[(size_t) s] : oldMaster, now = sceneLoop ? newScene[(size_t) s] : newMaster;
            const auto len = rescaledLength (snap.length, snap.exactLength, was, now, ratio, exact);
            try
            {
                std::vector<std::vector<float>> data ((size_t) snap.channels, std::vector<float> ((size_t) len));
                const auto step = (double) snap.length / (double) len;
                for (int c = 0; c < snap.channels; ++c)
                    Resampler::process (snap.audio->channel (c), snap.length, data[(size_t) c].data(), len, step, true);

                const float* ptrs[2] = { data[0].data(), data[std::min<size_t> (1, data.size() - 1)].data() };
                auto stack = LoopStacks::heldBy (info, t, s, snap);
                if (stack != nullptr)
                {
                    stack = LoopStacks::rescaled (*stack, len, exact, was, now, ratio, members);
                    stack->pendingTag = LoopStacks::newTag();
                    stack->pendingRevision = stack->mixedRevision;
                }
                if (! engine.installClip (t, s, ptrs, snap.channels, len, exact, snap.layerCount,
                                          stack != nullptr ? stack->pendingTag : 0u, nullptr,
                                          snap.audio->midiTag))   // the same take: its MIDI follows (MidiTakes::service)
                {
                    error += "Could not convert track " + juce::String (t + 1) + " scene " + juce::String (s + 1) + "\n";
                    ok = false;
                }
                else if (stack != nullptr)
                    stacks.push_back ({ t, s, std::move (stack) });
            }
            catch (const std::bad_alloc&)
            {
                error += "Not enough memory to convert track " + juce::String (t + 1) + " scene " + juce::String (s + 1) + "\n";
                ok = false;
            }
        }
    }

    // the wait for the mixes counts from here, when all are posted: copying a long mix takes many blocks,
    // and a stack whose wait is over before its mix arrives would be let go (LoopStacks::service)
    const auto posted = ts.blocksProcessed.load();
    for (auto& c : stacks)
    {
        c.stack->pendingBlock = posted;
        info.loopStacks[(size_t) c.track][(size_t) c.scene] = std::move (c.stack);
    }

    postSimple (engine, Command::Type::SetTempo, 0, ts.bpm.load());   // relock free-mode tempo to the new master
    return ok;
}

void deviceRateChanged (Engine& engine, double oldRate)
{
    if (oldRate <= 0.0 || engine.getSampleRate() <= 0.0 || std::abs (engine.getSampleRate() - oldRate) < 0.5)
        return;
    // A Song-only project can have takes even when every Looper cell is empty; a clip installed
    // while the device was silent is in no cell yet.
    bool anyClip = engine.getNumSongTracks() > 0 || ! engine.installsApplied();
    for (int t = 0; t < kMaxTracks; ++t)
        for (int s = 0; s < kMaxScenes; ++s)
            anyClip = anyClip || engine.slotStatus (t, s).getState() != ClipState::Empty;
    if (! anyClip)
        return;

    // Install any interrupted punch before resampling from the old rate.
    engine.song().stop();
    postSimple (engine, Command::Type::StopAll);
    engine.clipRateChange.changed (oldRate, engine.transport().blocksProcessed.load());
}

std::optional<double> convertClips (Engine& engine, ProjectInfo& info, juce::String& error)
{
    const auto& ts = engine.transport();
    const auto from = engine.clipRateChange.due (engine.getSampleRate(), ts.blocksProcessed.load(),
                                                 ts.running.load() || ts.stopping.load() || ! engine.installsApplied());
    if (! from)
        return {};
    resampleSession (engine, info, *from, error);
    engine.clipRateChange.clear();
    // until the converted clips are in, the slots still hold the old ones
    info.loadPending = true;
    info.loadBlock = ts.blocksProcessed.load();
    return from;
}

int duplicateTargetScene (Engine& engine, ProjectInfo& info, int scene)
{
    const auto& ts = engine.transport();
    const auto numTracks = ts.numTracks.load(), numScenes = ts.numScenes.load();
    if (scene < 0 || scene >= numScenes)
        return -1;
    const auto empty = [&engine] (int s)
    {
        for (int t = 0; t < kMaxTracks; ++t)
            if (engine.slotStatus (t, s).getState() != ClipState::Empty)
                return false;
        return true;
    };
    for (int s = scene + 1; s < numScenes; ++s)
        if (empty (s))
        {
            SceneStates::copyScene (engine, info, scene, s);
            return s;
        }
    if (numScenes >= kMaxScenes)
        return -1;
    // applied before the copies: commands keep their order
    SceneStates::setGridSize (engine, info, numTracks, numScenes + 1);
    SceneStates::copyScene (engine, info, scene, numScenes);
    return numScenes;
}

int duplicateScene (Engine& engine, ProjectInfo& info, int scene, int& copied)
{
    copied = 0;
    const auto numTracks = engine.transport().numTracks.load();
    const auto target = duplicateTargetScene (engine, info, scene);
    if (target < 0)
        return -1;
    for (int t = 0; t < numTracks; ++t)
    {
        if (engine.slotStatus (t, scene).getState() == ClipState::Empty)
            continue;
        if (engine.copyClip (t, scene, t, target))
            ++copied;
        info.clipNames[(size_t) t][(size_t) target] = info.clipNames[(size_t) t][(size_t) scene];
    }
    info.sceneNames[(size_t) target] = info.sceneNames[(size_t) scene] + " 2";
    return target;
}

void installTrackChains (Engine& engine, const ProjectInfo& info)
{
    info.applyFxStack (engine, MixerStripKind::Input, 0);
    for (int t = 0; t < kMaxTracks; ++t)
    {
        info.applyFxStack (engine, MixerStripKind::Track, t);
        engine.setScenePlaybackFx (t, engine.stateScene(), info.playbackFx[(size_t) t]);
    }
}

juce::var fxStackToJson (const FxStackConfig& stack)
{
    return fxStackToVar (stack, nullptr);
}

FxStackConfig fxStackFromJson (const juce::var& value)
{
    return fxStackFromVar (value);
}

FxStackConfig withLiveSettings (const FxStackConfig& stored, const InputProcessor* chain)
{
    auto stack = stored;
    if (const auto* live = dynamic_cast<const MixerFxStack*> (chain))
        for (size_t i = 0; i < stack.size(); ++i)
            if (const auto slot = live->readSlot ((int) i); slot && slot->type == stack[i].type)
                stack[i] = *slot;
    return stack;
}

FxStackConfig liveInputFx (const Engine& engine, const ProjectInfo& info)
{
    return withLiveSettings (info.inputFx, engine.getInputChain());
}

void setNewTrackInput (Engine& engine, int firstTrack, TrackInput input)
{
    if (! input.valid())
        return;
    for (int t = std::max (0, firstTrack); t < kMaxTracks; ++t)
    {
        auto& params = engine.trackParams (t);
        params.inputChannel.store (input.channel);
        params.stereoInput.store (input.stereo);
    }
    if (firstTrack <= 0)
        engine.retargetBoardInput (input);   // every track moved: the input chain is on their input
}

juce::String boardInputNote (const Engine& engine, const InputUsable& usable)
{
    // Nothing moves: the board and its tracks keep the inputs the project chose (in the engine and
    // in the file), and work again as they were when the interface is back. Until then the chain
    // and every track on its input, a new one included, hear nothing: the player is told.
    const auto board = engine.boardInput();
    if (! usable || usable (board))
        return {};
    return "The Input FX input (" + inputName (board) + ") is not available on this device: plug the interface "
           "back in, or pick another input in the Input FX menu";
}

juce::String inputName (TrackInput input)
{
    return "In " + juce::String (input.channel + 1) + (input.stereo ? "/" + juce::String (input.channel + 2) : juce::String());
}

juce::String applyDeviceTrackInput (Engine& engine, TrackInput input, bool freshTracksToo, const InputUsable& usable)
{
    const auto count = engine.transport().numTracks.load();
    // a board input this device lacks moves nothing, not even the app-open project's fresh tracks
    // (they would record another input dry): the message says so
    const bool boardUsable = ! usable || usable (engine.boardInput());
    if (freshTracksToo && input.valid() && boardUsable)
    {
        // the app-open project before any input was picked: its tracks with no clips follow too
        for (int t = 0; t < count; ++t)
        {
            bool follows = true;
            for (int s = 0; s < kMaxScenes && follows; ++s)
                follows = engine.slotStatus (t, s).getState() == ClipState::Empty;
            if (follows)
            {
                engine.trackParams (t).inputChannel.store (input.channel);
                engine.trackParams (t).stereoInput.store (input.stereo);
            }
        }
        // The input chain stays with the tracks it was on: when none of the tracks in use records
        // the board input any more (they all followed the device), the board follows too.
        if (engine.countBoardTracks (count) == 0)
        {
            bool anyAudio = false, anyOnInput = false;
            for (int t = 0; t < count; ++t)
                if (engine.getTrackInstrument (t) == nullptr)
                {
                    anyAudio = true;
                    const auto& params = engine.trackParams (t);
                    anyOnInput = anyOnInput || TrackInput { params.inputChannel.load(), params.stereoInput.load() } == input;
                }
            if (anyOnInput || ! anyAudio)
                engine.retargetBoardInput (input, count);
        }
    }
    const auto note = boardInputNote (engine, usable);
    // the tracks not in use wait on the board input, where adding one puts it
    setNewTrackInput (engine, count, engine.boardInput());
    return note;
}

bool duplicateTrack (Engine& engine, ProjectInfo& info, int source, int& created, juce::String& error)
{
    const auto& ts = engine.transport();
    const auto slots = engine.trackSlots();
    if (slots.full())
    {
        error = "All " + juce::String (kMaxTracks) + " tracks are in use. Remove a track before duplicating one.";
        return false;
    }
    if (! slots.used (source))
    {
        error = "Select a track to duplicate.";
        return false;
    }

    const auto target = slots.free (source + 1);   // beside its source when there is room
    for (int scene = 0; scene < kMaxScenes; ++scene)
        if (engine.slotStatus (target, scene).getState() != ClipState::Empty)
        {
            error = "Track " + juce::String (target + 1) + " still holds clips, so it cannot be reused.";
            return false;
        }

    const auto& from = engine.trackParams (source);
    auto& to = engine.trackParams (target);
    const auto copy = [] (auto& destination, const auto& value) { destination.store (value.load()); };
    copy (to.volume, from.volume);
    copy (to.pan, from.pan);
    copy (to.mute, from.mute);
    to.solo.store (false);
    copy (to.monitor, from.monitor);
    copy (to.inputChannel, from.inputChannel);
    copy (to.stereoInput, from.stereoInput);
    copy (to.outputChannel, from.outputChannel);
    copy (to.inputTrim, from.inputTrim);
    copy (to.outputBus, from.outputBus);
    copy (to.sendBus, from.sendBus);
    copy (to.sendLevel, from.sendLevel);

    const auto t = (size_t) target, s = (size_t) source;
    const auto sourceName = info.trackNames[s].isEmpty() ? "Track " + juce::String (source + 1) : info.trackNames[s];
    info.trackNames[t] = sourceName + " copy";
    info.clipNames[t] = {};
    info.takeLiveVocals (engine);
    info.vocalFx[t] = info.vocalFx[s];
    info.vocalStyle[t] = info.vocalStyle[s];
    info.setVocalFx (engine, target, from.vocalFx.load());
    SceneStates::copyTrack (engine, info, source, target);   // in each scene what its source is there
    info.audioMonitorBeforeInstrument[t] = info.audioMonitorBeforeInstrument[s];
    for (const bool kind : { false, true })
        engine.setMonitorOfKind (target, kind, engine.monitorOfKind (source, kind));

    engine.setTrackSlots (slots.with (target), ts.numScenes.load());
    for (int scene = 0; scene < kMaxScenes; ++scene)   // the copy mutes in each scene what its source mutes there
        engine.setSceneMute (target, scene, engine.sceneMuted (source, scene));
    Command select;
    select.type = Command::Type::Select;
    select.track = target;
    select.scene = ts.selectedScene.load();
    engine.post (select);
    created = target;
    return true;
}

void installDefaultTracks (Engine& engine, ProjectInfo& info, int scenes)
{
    engine.setTrackSlots ({ kDefaultTrackCount, 0 }, scenes);
    const auto slot = (size_t) kFirstInstrumentSlot;
    const auto preset = InstrumentPresets::defaultIndex();
    auto& params = engine.trackParams (kFirstInstrumentSlot);
    params.monitor.store (true);
    info.trackNames[slot] = InstrumentPresets::get (preset).name;
    SceneStates::clear (engine, info, kFirstInstrumentSlot, SceneStates::kEveryScene);
    InstrumentTracks::setInstrument (engine, info, kFirstInstrumentSlot, preset, nullptr, true);
    SceneStates::spread (engine, info, kFirstInstrumentSlot);
    engine.setTrackSlots (TrackSlots { kDefaultTrackCount, 0 }.with (kFirstInstrumentSlot), scenes);
}

bool takeKeysInstrument (Engine& engine, ProjectInfo& info, int source, int target)
{
    const auto scene = SceneStates::follow (engine, info);
    if (source >= kMaxTracks || target < 0 || target >= kMaxTracks || source == target
        || (source >= 0 && engine.getTrackInstrument (source) == nullptr) || engine.getTrackInstrument (target) != nullptr)
        return false;
    auto& to = engine.trackParams (target);
    if (source >= 0)
        to.inputTrim.store (engine.trackParams (source).inputTrim.load());
    to.monitor.store (false);   // (a new track hands no MON on)
    SceneStates::giveKeysInstrument (engine, info, target, scene, source);
    to.monitor.store (true);   // a keys track is heard (as chooseSlot makes it)
    engine.setMonitorOfKind (target, false, true);

    const auto t = (size_t) target;
    info.trackNames[t] = InstrumentTracks::describe (engine, target);
    info.clipNames[t] = {};
    info.audioMonitorBeforeInstrument[t].reset();   // "None": the board input, by the selection rule
    SceneStates::spread (engine, info, target);     // a new track is an instrument track in every scene
    return true;
}
} // namespace ProjectIO

std::shared_ptr<ProjectState> ProjectState::capture (const Engine& engine, const ProjectInfo& info,
                                                      const ProjectState* previous, juce::String& error)
{
    auto state = std::make_shared<ProjectState>();
    state->rate = engine.clipRate();
    ProjectIO::SaveJob scratch;
    if (! ProjectIO::captureProject (engine, info, info.folder, scratch, error, state.get(), previous))
        return {};
    return state;
}

bool ProjectState::apply (Engine& engine, ProjectInfo& info, juce::String& error, ProjectIO::PluginHooks* isolated) const
{
    if (std::abs (rate - engine.getSampleRate()) > 0.5)
    {
        error = "Audio device rate changed. Wait for conversion.";
        return false;
    }
    const juce::ScopedValueSetter<ProjectIO::PluginHooks*> scope (ProjectIO::isolatedHooks, isolated);
    auto restored = std::make_unique<ProjectInfo>();
    if (! ProjectIO::restoreProject (engine, *restored, info.folder, error, {}, {}, this))
        return false;
    restored->saveAsCopy = info.saveAsCopy;
    info = std::move (*restored);
    Command select;
    select.type = Command::Type::Select;
    select.track = track;
    select.scene = scene;
    engine.post (select);
    engine.song().publish (SongSnapshot::build (info.songItems));
    return true;
}

bool ProjectHistory::push (const Engine& engine, const ProjectInfo& info, juce::String& error)
{
    auto state = ProjectState::capture (engine, info, current(), error);
    if (! state) return false;
    append (std::move (state));
    return true;
}

bool ProjectHistory::holdsLoop (const Engine& engine, int track, int scene) const
{
    const auto* state = current();
    if (state == nullptr || track < 0 || track >= kMaxTracks || scene < 0 || scene >= kMaxScenes)
        return false;
    const auto& slot = engine.slotStatus (track, scene);
    return std::any_of (state->loops.begin(), state->loops.end(), [&] (const ProjectState::Loop& loop)
    {
        return loop.track == track && loop.scene == scene && loop.version == slot.contentVersion.load()
               && loop.layers == slot.layerCount.load() && loop.audio != nullptr
               && (int64_t) loop.audio->front().size() == slot.length.load();
    });
}

bool ProjectHistory::holdsTake (const SongItem& item) const
{
    const auto* state = current();
    return state != nullptr && std::any_of (state->song.begin(), state->song.end(), [&item] (const SongItem& held)
    { return held.id == item.id && held.take == item.take && held.midi == item.midi; });
}

void ProjectHistory::append (std::shared_ptr<ProjectState> state)
{
    if (current() && current()->rate != state->rate) reset();
    if (! states.empty()) states.resize (cursor + 1);
    states.push_back (std::move (state));
    // Limit retained audio, counting a shared recording only once.
    std::unordered_set<const void*> seen;
    size_t bytes = 0;
    for (size_t n = 0; n < states.size(); ++n)
    {
        const auto& snapshot = *states[states.size() - n - 1];
        const auto count = [&] (const auto& audio)
        {
            if (! audio.empty() && seen.insert (audio.front().data()).second)
                bytes += audio.size() * audio.front().size() * sizeof (float);
        };
        for (const auto& loop : snapshot.loops)
        {
            count (*loop.audio);
            if (loop.stack)
                for (const auto& member : loop.stack->members)
                    if (member.audio) count (*member.audio);
        }
        for (const auto& item : snapshot.song)
            if (item.take) count (item.take->channels);
        if (n >= 32 || (n >= 2 && bytes > 512u * 1024 * 1024))
        {
            while (states.size() > n) states.pop_front();
            break;
        }
    }
    cursor = states.size() - 1;
}

bool ProjectHistory::deleteLoopTrack (int removed, Engine& engine, ProjectInfo& info, juce::String& error)
{
    const auto& transport = engine.transport();
    const int count = transport.numTracks.load();
    if (! current() || engine.trackSlots().number() <= 1 || ! engine.trackUsed (removed) || info.loadPending
        || ! engine.installsApplied() || ! info.pendingMoves.empty())
    {
        error = "Track unavailable or still changing.";
        return false;
    }

    // Capture live settings too (a fader, pedal or selection may have moved since
    // the checkpoint). Unchanged recordings share the undo snapshot's samples.
    auto next = ProjectState::capture (engine, info, current(), error);
    if (! next) return false;
    auto* tracks = next->settings["tracks"].getArray();
    if (tracks == nullptr || tracks->size() != count)
    {
        error = "The track list changed. Try again.";
        return false;
    }

    const auto slots = engine.trackSlots();
    const auto left = slots.without (removed);
    const int selected = next->track == removed ? (slots.next (removed) >= 0 ? slots.next (removed) : slots.previous (removed)) : next->track;
    // (the state it applies opens in the first scene: who monitors the input there)
    if (engine.getSceneInstrument (removed, 0) == nullptr && engine.savedMonitor (removed, false))
    {
        const int successor = engine.monitorSuccessor (removed, count, selected, 0);
        if (successor >= 0)
        {
            auto* row = tracks->getReference (successor).getDynamicObject();
            // (a track that differs by scene keeps its MON per kind too, and that one is read last)
            if (const auto* kinds = row->getProperty ("kindMonitors").getArray(); kinds != nullptr && kinds->size() == 2)
                row->setProperty ("kindMonitors", juce::Array<juce::var> { true, kinds->getReference (1) });
            row->setProperty ("monitor", true);
            row->removeProperty ("firstSceneMonitor");
        }
    }
    // the slot is free: the other tracks stay on their switches
    next->track = selected;
    auto* none = new juce::DynamicObject();
    none->setProperty ("unused", true);
    none->setProperty ("name", "Track " + juce::String (removed + 1));
    none->setProperty ("monitor", false);
    tracks->set (removed, juce::var (none));
    tracks->removeRange (left.count, count - left.count);
    next->settings.getDynamicObject()->setProperty ("numTracks", left.count);
    next->names[(size_t) removed] = {};

    std::array<bool, kMaxScenes> affected {};
    std::erase_if (next->loops, [&] (const auto& loop)
    {
        if (loop.track != removed) return false;
        affected[(size_t) loop.scene] = true;
        return true;
    });
    for (int i = next->unloadedClips.size(); --i >= 0;)
    {
        auto& entry = next->unloadedClips.getReference (i);
        const int t = entry.getProperty ("track", -1);
        if (t == removed)
        {
            // Unreadable files remain protected on disk even after a save.
            const auto file = entry.getProperty ("file", {}).toString();
            if (file.isNotEmpty()) next->kept.addIfNotAlreadyThere (file);
            LoopStacks::referencedFiles (entry.getProperty ("stack", {}), next->kept);
            next->unloadedClips.remove (i);
        }
    }

    for (const auto& entry : next->unloadedClips)
    {
        const int scene = entry.getProperty ("scene", -1);
        if (scene >= 0 && scene < kMaxScenes) affected[(size_t) scene] = false;
    }
    // An empty scene becomes free. Otherwise keep its timing and move the
    // authority to trim it with its master, or to the first remaining loop.
    if (auto* scenes = next->settings["sceneLoops"].getArray())
        for (int s = 0; s < scenes->size(); ++s)
        {
            auto* scene = scenes->getReference (s).getDynamicObject();
            const int master = scene->getProperty ("master");
            const auto first = std::find_if (next->loops.begin(), next->loops.end(), [s] (const auto& loop) { return loop.scene == s; });
            if (first == next->loops.end() && affected[(size_t) s])
            {
                scene->setProperty ("length", 0);
                scene->setProperty ("bpm", 0.0);
                scene->setProperty ("master", -1);
            }
            else if (master == removed)
                scene->setProperty ("master", first == next->loops.end() ? -1 : first->track);
        }
    if (next->loops.empty() && next->unloadedClips.isEmpty())
        next->settings.getDynamicObject()->setProperty ("masterLength", 0);

    // The same preflight as Undo reserves all clip buffers before a reset.
    if (! next->apply (engine, info, error)) return false;
    append (std::move (next));
    return true;
}

bool ProjectHistory::moveLoopTrack (int from, int to, Engine& engine, ProjectInfo& info, juce::String& error)
{
    const auto slots = engine.trackSlots();
    if (engine.transport().running.load())
    {
        error = "Stop playback to reorder tracks.";
        return false;
    }
    if (! current() || ! slots.used (from) || ! slots.used (to) || info.loadPending
        || ! engine.installsApplied() || ! info.pendingMoves.empty())
    {
        error = "Track unavailable or still changing.";
        return false;
    }
    if (from == to)
        return true;
    auto next = ProjectState::capture (engine, info, current(), error);
    if (! next) return false;
    auto* tracks = next->settings["tracks"].getArray();
    if (tracks == nullptr || tracks->size() != slots.count)
    {
        error = "The track list changed. Try again.";
        return false;
    }

    const auto moved = slots.moved (from, to);
    const auto target = [&] (int t) { return t >= 0 && t < kMaxTracks ? moved[(size_t) t] : t; };

    const auto remapSources = [&] (const juce::var& list)
    {
        if (const auto* entries = list.getArray())
            for (const auto& entry : *entries)
                if (auto* o = entry.getDynamicObject(); o != nullptr && entry.hasProperty ("sourceTrack"))
                    o->setProperty ("sourceTrack", target ((int) entry.getProperty ("sourceTrack", -1)));
    };

    const auto rows = *tracks;
    const auto names = next->names;
    for (int t = 0; t < slots.count; ++t)
    {
        const auto place = target (t);
        auto row = rows.getReference (t);
        if (row.getProperty ("name", {}).toString() == "Track " + juce::String (t + 1))
            row.getDynamicObject()->setProperty ("name", "Track " + juce::String (place + 1));
        tracks->set (place, row);
        next->names[(size_t) place] = names[(size_t) t];
    }
    for (auto& loop : next->loops)
    {
        loop.track = target (loop.track);
        if (loop.stack == nullptr)
            continue;
        loop.stack = loop.stack->clone();   // (the state before the move keeps its own)
        if (! loop.stack->unread.isVoid())
        {
            loop.stack->unread = loop.stack->unread.clone();
            remapSources (loop.stack->unread.getProperty ("members", {}));
        }
        for (auto& member : loop.stack->members)
            member.sourceTrack = target (member.sourceTrack);
    }
    for (auto& entry : next->unloadedClips)
    {
        entry = entry.clone();
        entry.getDynamicObject()->setProperty ("track", target ((int) entry.getProperty ("track", -1)));
        remapSources (entry.getProperty ("stack", {}).getProperty ("members", {}));
    }
    for (auto& take : next->unloadedTakes)   // Multitrack takes kept unread: their items name their source
    {
        take = take.clone();
        remapSources (take.getProperty ("items", {}));
    }
    if (auto* scenes = next->settings["sceneLoops"].getArray())
        for (auto& scene : *scenes)
            scene.getDynamicObject()->setProperty ("master", target ((int) scene.getProperty ("master", -1)));
    for (auto& item : next->song)
        item.sourceTrack = target (item.sourceTrack);
    next->track = target (next->track);

    if (! next->apply (engine, info, error)) return false;
    append (std::move (next));
    return true;
}

bool ProjectHistory::step (bool redo, Engine& engine, ProjectInfo& info, juce::String& error)
{
    if (states.empty() || (redo ? cursor + 1 >= states.size() : cursor == 0))
    {
        error = redo ? "Nothing to redo" : "Nothing to undo";
        return false;
    }
    const size_t next = redo ? cursor + 1 : cursor - 1;
    if (! states[next]->apply (engine, info, error)) return false;
    cursor = next;
    return true;
}
} // namespace lm
