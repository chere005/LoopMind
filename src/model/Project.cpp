#include "Project.h"
#include "../engine/Resampler.h"

#include <new>

namespace lm
{
ProjectInfo::ProjectInfo()
{
    for (int t = 0; t < kMaxTracks; ++t)
        trackNames[(size_t) t] = "Track " + juce::String (t + 1);
    for (int s = 0; s < kMaxScenes; ++s)
        sceneNames[(size_t) s] = "Scene " + juce::String (s + 1);
}

namespace ProjectIO
{
static juce::String clipFileName (int t, int s, const juce::String& stamp)
{
    return "t" + juce::String (t + 1) + "_s" + juce::String (s + 1) + "_" + stamp + ".wav";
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
    return writeWav (file, ptrs, snap.channels, snap.length, engine.getSampleRate(), error);
}

bool importClip (Engine& engine, int t, int s, const juce::File& file, juce::String& error, bool* truncated)
{
    std::vector<std::vector<float>> data;
    ReadOptions opt;
    opt.maxLength = engine.getMaxClipSamples();
    opt.truncated = truncated;
    if (! readAudio (file, engine.getSampleRate(), data, error, opt))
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

static juce::var trackToVar (const Engine& e, const ProjectInfo& info, int t)
{
    const auto& tp = e.trackParams (t);
    auto* o = new juce::DynamicObject();
    o->setProperty ("name", info.trackNames[(size_t) t]);
    o->setProperty ("volume", tp.volume.load());
    o->setProperty ("pan", tp.pan.load());
    o->setProperty ("mute", tp.mute.load());
    o->setProperty ("solo", tp.solo.load());
    o->setProperty ("monitor", tp.monitor.load());
    o->setProperty ("printFx", tp.printFx.load());
    o->setProperty ("arm", tp.arm.load());
    o->setProperty ("inputChannel", tp.inputChannel.load());
    o->setProperty ("stereoInput", tp.stereoInput.load());
    o->setProperty ("outputChannel", tp.outputChannel.load());
    return juce::var (o);
}

static juce::StringArray referencedFiles (const juce::File& projectFile)
{
    juce::StringArray files;
    if (! projectFile.existsAsFile())
        return files;
    const auto root = juce::JSON::parse (projectFile.loadFileAsString());
    if (const auto* clips = root.getProperty ("clips", {}).getArray())
        for (const auto& c : *clips)
            files.addIfNotAlreadyThere (c.getProperty ("file", "").toString());
    return files;
}

bool save (const Engine& engine, const ProjectInfo& info, const juce::File& folder, juce::String& error)
{
    if (! folder.createDirectory())
    {
        error = "Cannot create " + folder.getFullPathName();
        return false;
    }
    auto audioDir = folder.getChildFile ("audio");
    if (! audioDir.createDirectory())
    {
        error = "Cannot create " + audioDir.getFullPathName();
        return false;
    }

    const auto projectFile = folder.getChildFile (kProjectFileName);
    const auto previouslyReferenced = referencedFiles (projectFile);

    const auto& ts = engine.transport();
    auto* root = new juce::DynamicObject();
    const juce::var rootVar (root);
    root->setProperty ("format", "LoopMind");
    root->setProperty ("version", kFormatVersion);
    root->setProperty ("sampleRate", engine.getSampleRate());
    root->setProperty ("bpm", ts.bpm.load());
    root->setProperty ("numerator", ts.numerator.load());
    root->setProperty ("denominator", ts.denominator.load());
    root->setProperty ("quantize", ts.quantize.load());
    root->setProperty ("mode", ts.mode.load() == (int) LoopMode::Free ? "free" : "tempo");
    root->setProperty ("countInBars", ts.countInBars.load());
    root->setProperty ("freeBars", ts.freeBars.load());
    root->setProperty ("metronome", ts.metronomeOn.load());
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

    const auto nt = ts.numTracks.load();
    const auto ns = ts.numScenes.load();
    root->setProperty ("numTracks", nt);
    root->setProperty ("numScenes", ns);

    juce::Array<juce::var> trackList, sceneList, clipList;
    for (int t = 0; t < nt; ++t)
        trackList.add (trackToVar (engine, info, t));
    for (int s = 0; s < ns; ++s)
        sceneList.add (info.sceneNames[(size_t) s]);

    // 1. new, uniquely named WAVs (the old project still points at its own files)
    const auto stamp = juce::String::toHexString (juce::Time::currentTimeMillis())
                       + juce::String::toHexString (juce::Random::getSystemRandom().nextInt (0xffff));
    juce::Array<juce::File> written;
    juce::StringArray referenced;
    auto rollback = [&written]
    {
        for (auto& f : written)
            f.deleteFile();
    };

    std::array<std::array<bool, kMaxScenes>, kMaxTracks> occupied {};
    for (int t = 0; t < nt; ++t)
    {
        for (int s = 0; s < ns; ++s)
        {
            const auto state = engine.slotStatus (t, s).getState();
            if (state == ClipState::Empty || state == ClipState::ArmedRecord || state == ClipState::Recording)
                continue;

            ClipSnapshot snap;
            if (! engine.readClip (t, s, snap))
                continue;
            occupied[(size_t) t][(size_t) s] = true;

            const auto name = clipFileName (t, s, stamp);
            const auto file = audioDir.getChildFile (name);
            written.add (file);
            const float* ptrs[2] = { snap.audio->channel (0), snap.audio->channel (std::min (1, snap.audio->numChannels - 1)) };
            if (! writeWav (file, ptrs, snap.channels, snap.length, engine.getSampleRate(), error))
            {
                rollback();
                return false;
            }

            auto* c = new juce::DynamicObject();
            c->setProperty ("track", t);
            c->setProperty ("scene", s);
            c->setProperty ("name", info.clipNames[(size_t) t][(size_t) s]);
            c->setProperty ("file", "audio/" + name);
            c->setProperty ("length", (juce::int64) snap.length);
            c->setProperty ("layers", snap.layerCount);
            if (snap.exactLength != (double) snap.length)
                c->setProperty ("exactLength", snap.exactLength);
            clipList.add (juce::var (c));
            referenced.add ("audio/" + name);
        }
    }

    // 2. clips that failed to load stay in the project (and their files stay on disk)
    juce::StringArray preserved;
    for (const auto& u : info.unloadedClips)
    {
        const auto rel = u.getProperty ("file", "").toString();
        if (rel.isEmpty())
            continue;
        preserved.add (rel);

        if (info.folder != juce::File() && info.folder != folder)
        {
            const auto src = info.folder.getChildFile (rel);
            const auto dst = folder.getChildFile (rel);
            if (src.existsAsFile() && ! dst.existsAsFile())
            {
                dst.getParentDirectory().createDirectory();
                if (src.copyFileTo (dst))
                    written.add (dst);
            }
        }

        const auto t = (int) u.getProperty ("track", -1);
        const auto s = (int) u.getProperty ("scene", -1);
        if (t >= 0 && t < nt && s >= 0 && s < ns && ! occupied[(size_t) t][(size_t) s])
        {
            clipList.add (u);
            referenced.add (rel);
        }
    }

    root->setProperty ("tracks", trackList);
    root->setProperty ("scenes", sceneList);
    root->setProperty ("clips", clipList);

    // 3. JSON via a temporary file, swapped in only when fully written
    {
        juce::TemporaryFile temp (projectFile);
        {
            juce::FileOutputStream out (temp.getFile());
            if (! out.openedOk())
            {
                error = "Cannot write project file";
                rollback();
                return false;
            }
            out.writeText (juce::JSON::toString (rootVar, false), false, false, nullptr);
            out.flush();
            if (! out.getStatus().wasOk())
            {
                error = "Cannot write project file: " + out.getStatus().getErrorMessage();
                rollback();
                return false;
            }
        }
        if (! temp.overwriteTargetFileWithTemporary())
        {
            error = "Cannot replace " + projectFile.getFullPathName();
            rollback();
            return false;
        }
    }

    // 4. only now: remove the WAVs the previous save used and this one does not. Files no
    //    project file ever referenced, and clips that failed to load, are never touched.
    for (const auto& rel : previouslyReferenced)
        if (! referenced.contains (rel) && ! preserved.contains (rel) && rel.startsWith ("audio/"))
            folder.getChildFile (rel).deleteFile();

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

bool load (Engine& engine, ProjectInfo& info, const juce::File& folder, juce::String& error)
{
    const auto file = folder.getChildFile (kProjectFileName);
    if (! file.existsAsFile())
    {
        error = "No " + juce::String (kProjectFileName) + " in " + folder.getFullPathName();
        return false;
    }

    const auto root = juce::JSON::parse (file.loadFileAsString());
    if (! root.isObject() || root.getProperty ("format", "").toString() != "LoopMind")
    {
        error = "Not a LoopMind project";
        return false;
    }

    postSimple (engine, Command::Type::ResetAll);

    const auto nt = juce::jlimit (1, kMaxTracks, (int) root.getProperty ("numTracks", 4));
    const auto ns = juce::jlimit (1, kMaxScenes, (int) root.getProperty ("numScenes", 8));
    {
        Command c;
        c.type = Command::Type::SetGridSize;
        c.track = nt;
        c.scene = ns;
        engine.post (c);
    }

    info = ProjectInfo();
    info.folder = folder;

    if (const auto* tracks = root.getProperty ("tracks", {}).getArray())
    {
        for (int t = 0; t < tracks->size() && t < kMaxTracks; ++t)
        {
            const auto& v = tracks->getReference (t);
            auto& tp = engine.trackParams (t);
            info.trackNames[(size_t) t] = v.getProperty ("name", info.trackNames[(size_t) t]).toString();
            tp.volume.store ((float) (double) v.getProperty ("volume", 1.0));
            tp.pan.store ((float) (double) v.getProperty ("pan", 0.0));
            tp.mute.store ((bool) v.getProperty ("mute", false));
            tp.solo.store ((bool) v.getProperty ("solo", false));
            tp.monitor.store ((bool) v.getProperty ("monitor", true));
            tp.printFx.store ((bool) v.getProperty ("printFx", true));
            tp.arm.store ((bool) v.getProperty ("arm", true));
            tp.inputChannel.store ((int) v.getProperty ("inputChannel", t));
            tp.stereoInput.store ((bool) v.getProperty ("stereoInput", false));
            tp.outputChannel.store ((int) v.getProperty ("outputChannel", 0));
        }
    }

    if (const auto* scenes = root.getProperty ("scenes", {}).getArray())
        for (int s = 0; s < scenes->size() && s < kMaxScenes; ++s)
            info.sceneNames[(size_t) s] = scenes->getReference (s).toString();

    const auto rate = engine.getSampleRate();
    const auto savedRate = (double) root.getProperty ("sampleRate", rate);
    const bool rateDiffers = savedRate > 0 && std::abs (savedRate - rate) > 0.5;
    const auto ratio = rateDiffers ? rate / savedRate : 1.0;
    const auto savedMaster = (int64_t) (juce::int64) root.getProperty ("masterLength", (juce::int64) 0);
    const auto master = rateDiffers ? (int64_t) std::llround ((double) savedMaster * ratio) : savedMaster;

    if (const auto* clips = root.getProperty ("clips", {}).getArray())
    {
        for (const auto& c : *clips)
        {
            const auto t = (int) c.getProperty ("track", -1);
            const auto s = (int) c.getProperty ("scene", -1);
            if (t < 0 || t >= nt || s < 0 || s >= ns)
                continue;

            info.clipNames[(size_t) t][(size_t) s] = c.getProperty ("name", "").toString();
            const auto audioFile = folder.getChildFile (c.getProperty ("file", "").toString());
            const auto savedLength = (int64_t) (juce::int64) c.getProperty ("length", (juce::int64) 0);
            const auto savedExact = (double) c.getProperty ("exactLength", (double) savedLength);
            const auto layers = (int) c.getProperty ("layers", 1);

            ReadOptions opt;
            double exact = savedExact;
            if (rateDiffers && savedLength > 0)
            {
                opt.exactLength = rescaledLength (savedLength, savedExact, savedMaster, master, ratio, exact);
                opt.cyclic = true;
            }

            juce::String err;
            std::vector<std::vector<float>> data;
            bool ok = readAudio (audioFile, rate, data, err, opt);
            if (ok)
            {
                const float* ptrs[2] = { data[0].data(), data[std::min<size_t> (1, data.size() - 1)].data() };
                ok = engine.installClip (t, s, ptrs, (int) data.size(), (int64_t) data[0].size(), exact, layers);
                if (! ok)
                    err = "Engine command queue is full (or not enough memory): " + audioFile.getFileName();
            }
            if (! ok)
            {
                error += err + "\n";
                info.unloadedClips.add (c);   // kept in the project, file never deleted
            }
        }
    }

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
    postSimple (engine, Command::Type::SetMetronome, (bool) root.getProperty ("metronome", false) ? 1 : 0);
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

    return error.isEmpty();
}

bool resampleSession (Engine& engine, double oldRate, juce::String& error)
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

    bool ok = true;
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
            const auto len = rescaledLength (snap.length, snap.exactLength, oldMaster, newMaster, ratio, exact);
            try
            {
                std::vector<std::vector<float>> data ((size_t) snap.channels, std::vector<float> ((size_t) len));
                const auto step = (double) snap.length / (double) len;
                for (int c = 0; c < snap.channels; ++c)
                    Resampler::process (snap.audio->channel (c), snap.length, data[(size_t) c].data(), len, step, true);

                const float* ptrs[2] = { data[0].data(), data[std::min<size_t> (1, data.size() - 1)].data() };
                if (! engine.installClip (t, s, ptrs, snap.channels, len, exact, snap.layerCount))
                {
                    error += "Could not convert track " + juce::String (t + 1) + " scene " + juce::String (s + 1) + "\n";
                    ok = false;
                }
            }
            catch (const std::bad_alloc&)
            {
                error += "Not enough memory to convert track " + juce::String (t + 1) + " scene " + juce::String (s + 1) + "\n";
                ok = false;
            }
        }
    }

    postSimple (engine, Command::Type::SetTempo, 0, ts.bpm.load());   // relock free-mode tempo to the new master
    return ok;
}
} // namespace ProjectIO
} // namespace lm
