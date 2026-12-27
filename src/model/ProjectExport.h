#pragma once
#include "ProjectState.h"
#include "SceneState.h"
#include "SongLayout.h"
#include "../engine/FxInserts.h"

namespace lm
{
// Prepared and destroyed on the message thread. The worker touches only its private engine.
class ProjectExport final : public juce::Thread
{
public:
    ProjectExport() : Thread ("LoopMind offline export") {}
    ~ProjectExport() override { signalThreadShouldExit(); waitForThreadToExit (-1); }

    juce::String error;
    juce::File result;
    /** The Multitrack's Stems mode, before prepare (state, true, 0, true, the project's folder): every
        file has SongLayout::stemsLength, track mutes and solos are left out, and the files replace
        those of the last run in the folder's Stems. No other file there is lost: stems.txt lists
        what a run wrote, and one with a stem's name that is not listed is renamed. Refused while
        a take is unread: its track would go missing from the set. */
    void keepEqual() noexcept { equal = true; }
    /** After prepare: "6 tracks, 34 bars, 120 bpm 4/4". */
    juce::String summary() const
    {
        const auto files = (int) std::count (used.begin(), used.end(), true);
        return juce::String (files) + (files == 1 ? " track, " : " tracks, ") + juce::String (bars) + " bars" + tempo;
    }
    bool prepare (const ProjectState& state, bool multitrack, int scene, bool separate,
                  const juce::File& directory)
    {
        song = multitrack;
        stems = separate;
        parent = directory;
        selectedScene = scene;
        rate = state.rate;
        if (song)
        {
            for (const auto& item : state.song)
                if (item.take && item.length > 0 && item.track >= 0 && item.track < (int) used.size())
                {
                    length = std::max (length, item.end());
                    used[(size_t) item.track] = true;
                }
            if (equal)
            {
                for (const auto& take : state.unloadedTakes)
                    if (const auto* items = take.getProperty ("items", {}).getArray(); items != nullptr && ! items->isEmpty())
                    {
                        error = "a take could not be read when the project was opened";
                        return false;
                    }
                const auto bpm = (double) state.settings.getProperty ("bpm", 0.0);
                const auto numerator = (int) state.settings.getProperty ("numerator", 4), denominator = (int) state.settings.getProperty ("denominator", 4);
                const auto bar = SongLayout::barSamples (bpm, numerator, denominator, rate);
                length = SongLayout::stemsLength (length, bar);
                bars = (int) (length / bar);
                if (bpm > 1.0)
                    tempo = ", " + juce::String (bpm, 3).trimCharactersAtEnd ("0").trimCharactersAtEnd (".") + " bpm "
                          + juce::String (numerator) + "/" + juce::String (denominator);
            }
        }
        else
            for (const auto& loop : state.loops)
                if (loop.scene == scene)
                {
                    length = std::max (length, (int64_t) loop.audio->front().size());
                    used[(size_t) loop.track] = true;
                }
        if (length <= 0 || rate <= 0)
        {
            error = song ? "No Multitrack audio to export" : "No loops in this scene";
            return false;
        }
        if (length > (int64_t) 0xffff0000 / 8)
        {
            error = "The stereo WAV would exceed 4 GB.";
            return false;
        }
        EngineConfig config;
        config.recordPoolBuffers = 2;
        config.maxClipSeconds = 1;
        config.asyncPoolRefill = config.freezeReplay = false;
        engine = std::make_unique<Engine> (config);
        engine->prepare (rate, block, 0, kMaxDeviceChannels);
        ProjectIO::PluginHooks hooks;
        juce::StringArray missing;
        hooks.load = [&] (MixerStripKind kind, int index, const juce::var& slots)
        {
            if (! slots.isArray() || slots.size() == 0 || kind == MixerStripKind::Input
                || (kind == MixerStripKind::Track && (song || ! used[(size_t) index])) || (stems && kind != MixerStripKind::Track)) return;
            const auto set = offline ? offline (slots, rate, missing) : nullptr;
            if (! set) { missing.addIfNotAlreadyThere ("unavailable insert"); return; }
            auto path = std::make_unique<InsertPath> (set);
            if (kind == MixerStripKind::Track) engine->setTrackInserts (index, nullptr, std::move (path));
            if (kind == MixerStripKind::Bus) engine->setBusInserts (index, std::move (path));
            if (kind == MixerStripKind::Output) engine->setOutputInserts (index, std::move (path));
        };
        // Install only audio that can play. Each installed loop also needs a full-size overdub buffer.
        auto source = std::make_unique<ProjectState> (state);
        std::erase_if (source->loops, [this] (const auto& loop) { return song || loop.scene != selectedScene; });
        if (! song)
        {
            source->song.clear();
            source->settings = SceneStates::only (source->settings, selectedScene);   // as the scene sounds, whichever plays
        }
        if (! source->apply (*engine, info, error, &hooks)) return false;
        if (! missing.isEmpty())
        {
            error = "Export needs these plugins: " + missing.joinIntoString (", ");
            return false;
        }
        engine->setAppMode (song ? AppMode::Song : AppMode::Loop);
        engine->streamParams().destination.store (-1);
        for (int t = 0; t < kMaxTracks; ++t) engine->trackParams (t).monitor.store (false);
        for (int t = 0; t < kMaxSongTracks; ++t) engine->songTrackParams (t).monitor.store (false);
        if (equal)
        {
            for (int t = 0; t < kMaxSongTracks; ++t)
            {
                engine->songTrackParams (t).mute.store (false);
                engine->songTrackParams (t).solo.store (false);
            }
            engine->song().setStopAtEnd (false);   // the effects ring out in the last bar
        }
        engine->clickTrack().exists.store (false);   // the click is in no export, and its solo silences none
        engine->clickTrack().solo.store (false);
        Command click;
        click.type = Command::Type::SetMetronome;
        click.i64 = 0;
        engine->post (click);
        return true;
    }

    void run() override
    {
        const auto base = (song ? juce::String ("Multitrack") : "Scene " + juce::String (selectedScene + 1))
                        + (stems ? " stems" : " mix");
        const auto temp = parent.getChildFile (".loopmind-" + juce::Uuid().toString());
        if (temp.exists() || ! temp.createDirectory()) { error = "Cannot create export folder"; return; }
        try
        {
            if (render (temp) && ! threadShouldExit())
            {
                if (equal)
                    replaceStems (parent.getChildFile ("Stems"));
                else
                {
                    const auto target = parent.getNonexistentChildFile (base, stems ? "" : ".wav", false);
                    const auto source = stems ? temp : temp.getChildFile ("mix.wav");
                    if (! target.exists() && source.moveFileTo (target)) result = target;
                    else error = "Could not finish writing the export";
                }
            }
        }
        catch (...) { error = "Offline rendering failed"; }
        // Only remove files created in this job's private staging directory.
        for (const auto& file : created)
            if (file.existsAsFile()) file.deleteFile();
        temp.deleteFile();
        if (result == juce::File() && error.isEmpty()) error = "Export cancelled or disk full";
    }

private:
    struct InsertPath final : FxInserts
    {
        explicit InsertPath (std::shared_ptr<FxInserts> s) : set (std::move (s)) {}
        void prepare (double, int) override {} // PluginRack::offlineSet already prepared the instances.
        int latencySamples() const noexcept override { return set->latencySamples(); }
        void processPoint (int p, float* const* data, int channels, int n) noexcept override { set->processPoint (p, data, channels, n); }
        void setHostTempo (double bpm) noexcept override { set->setHostTempo (bpm); }
        std::shared_ptr<FxInserts> set;
    };
    static constexpr int block = 256;
    static constexpr int maxTracks = kMaxTracks > kMaxSongTracks ? kMaxTracks : kMaxSongTracks;
    decltype (ProjectIO::PluginHooks::offline) offline = ProjectIO::pluginHooks().offline;
    std::unique_ptr<Engine> engine;
    ProjectInfo info;
    bool song = false, stems = false, equal = false;
    int selectedScene = 0, bars = 0;
    juce::String tempo;   // ", 120 bpm 4/4"; empty without a tempo
    int64_t length = 0;
    double rate = 0;
    juce::File parent;
    std::vector<juce::File> created;
    std::array<bool, maxTracks> used {};

    /** Puts the rendered files over their namesakes in `folder` and removes the ones the last run
        wrote and this one did not (a deleted or renamed track). */
    void replaceStems (const juce::File& folder)
    {
        const auto list = folder.getChildFile ("stems.txt");
        juce::StringArray names, listed;
        for (const auto& file : created)
            names.add (file.getFileName());
        const auto old = list.loadFileAsString();
        const bool ours = old.startsWith ("LoopMind stems"), ignoreCase = ! juce::File::areFileNamesCaseSensitive();
        if (ours)
            listed.addLines (old);
        for (int i = listed.size(); --i >= 0;)
        {
            const auto& name = listed[i];   // only a stem's name, never a path
            if (name.length() < 9 || ! name.substring (0, 2).containsOnly ("0123456789") || name.substring (2, 5) != " - "
                || ! name.endsWith (".wav") || juce::File::createLegalFileName (name) != name)
                listed.remove (i);
        }
        auto stale = listed;
        for (const auto& name : names)
            stale.removeString (name, ignoreCase);
        const auto write = [&] (const juce::StringArray& files)
        {
            return list.replaceWithText ("LoopMind stems: " + summary() + ", " + juce::String (juce::roundToInt (rate))
                                         + " Hz\nEvery file is the same length. Put them all at bar 1.\n\n" + files.joinIntoString ("\n") + "\n", false, false, "\n");
        };
        error = "A stem file is in use or the disk is full";
        if (! folder.createDirectory()) return;
        const auto keep = [] (const juce::File& file) { return ! file.exists() || file.moveFileTo (file.getNonexistentSibling()); };
        if (! ours && ! keep (list)) return;
        const auto remove = [&] (bool recased)
        {
            for (const auto& name : stale)
                if (names.contains (name, true) == recased && ! folder.getChildFile (name).deleteFile()) return false;
            return true;
        };
        if (! remove (true)) return;   // first: on some drives this is the new file's own name
        for (const auto& name : names)   // the player's own file with a stem's name
            if (! listed.contains (name, ignoreCase) && ! keep (folder.getChildFile (name))) return;
        auto both = names;
        both.addArray (stale);
        if (! write (both)) return;   // listed first: a run cut short is cleaned up by the next
        for (const auto& file : created)
            if (! file.replaceFileIn (folder.getChildFile (file.getFileName()))) return;
        if (! remove (false) || ! write (names)) return;
        error.clear();
        result = folder;
    }

    bool render (const juce::File& temp)
    {
        juce::WavAudioFormat wav;
        std::array<std::unique_ptr<juce::AudioFormatWriter>, maxTracks> writers;
        juce::AudioBuffer<float> outputs (kMaxDeviceChannels, block), tracks (2 * maxTracks, block);
        Engine::StemCapture tap;
        tap.song = song;
        for (int t = 0; t < (stems ? maxTracks : 1); ++t)
        {
            if (stems && ! used[(size_t) t]) continue;
            auto filename = juce::String ("mix.wav");
            if (stems)
            {
                const auto label = song ? info.songTracks.at ((size_t) t).name : info.trackNames[(size_t) t];
                filename = juce::String (t + 1).paddedLeft ('0', 2) + " - " + juce::File::createLegalFileName (label).substring (0, 80) + ".wav";
                tap.channels[(size_t) t] = { tracks.getWritePointer (2*t), tracks.getWritePointer (2*t+1) };
            }
            created.push_back (temp.getChildFile (filename));
            std::unique_ptr<juce::OutputStream> stream = created.back().createOutputStream();
            if (! stream) return false;
            writers[(size_t) t] = wav.createWriterFor (stream, juce::AudioFormatWriterOptions()
                .withSampleRate (rate).withNumChannels (2).withBitsPerSample (32)
                .withSampleFormat (juce::AudioFormatWriterOptions::SampleFormat::floatingPoint));
            if (! writers[(size_t) t]) return false;
        }
        // Drain posted installs and settle faders/mutes on silence before sample zero.
        engine->process (nullptr, 0, outputs.getArrayOfWritePointers(), kMaxDeviceChannels, block);
        // Scene launches normally crossfade mutes. Start the export with the requested mutes settled.
        if (! song && selectedScene != engine->transport().activeScene.load())
            engine->setSceneMutes (engine->transport().activeScene.load(), engine->sceneMuteMask (selectedScene));
        for (int i = 0; i < (int) (rate * 0.2) + block; i += block)
            engine->process (nullptr, 0, outputs.getArrayOfWritePointers(), kMaxDeviceChannels, block);
        if (stems) engine->offlineStems = &tap;
        if (song) engine->song().startOffline();
        else
        {
            Command launch;
            launch.type = Command::Type::LaunchScene;
            launch.track = 0;
            launch.scene = selectedScene;
            engine->post (launch);
            // Apply the launch before the first audio block supplies tempo to synchronized FX.
            engine->process (nullptr, 0, nullptr, 0, 0);
        }
        for (int64_t pos = 0; pos < length; pos += block)
        {
            if (threadShouldExit()) return false;
            const int n = (int) std::min<int64_t> (block, length - pos);
            tracks.clear();
            outputs.clear();
            engine->process (nullptr, 0, outputs.getArrayOfWritePointers(), kMaxDeviceChannels, n);
            if (! stems)
                for (int channel = 2; channel < kMaxDeviceChannels; ++channel)
                    outputs.addFrom (channel % 2, 0, outputs, channel, 0, n);
            for (int t = 0; t < maxTracks; ++t)
                if (auto& writer = writers[(size_t) t])
                {
                    auto& audio = stems ? tracks : outputs;
                    const float* pair[] { audio.getReadPointer (2*t), audio.getReadPointer (2*t+1) };
                    if (! writer->writeFromFloatArrays (pair, 2, n)) return false;
                }
        }
        engine->offlineStems = nullptr;
        for (auto& writer : writers)
            if (writer)
            {
                if (! writer->flush()) return false;
                writer.reset();
            }
        for (const auto& file : created)
        {
            std::unique_ptr<juce::AudioFormatReader> reader (wav.createReaderFor (file.createInputStream().release(), true));
            if (! reader || reader->lengthInSamples != length || reader->numChannels != 2) return false;
        }
        return true;
    }
};
}
