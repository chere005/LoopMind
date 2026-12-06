// Split stems: the model file and its download, the stem job (stub separator and, when the
// model is installed, the real one), SongModel::addStems, and the item name in the saved song.

#include "AllocGuard.h"
#include "TestRig.h"
#include "model/SongModel.h"
#include "stems/StemModelFile.h"
#include "stems/StemSplitter.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cmath>
#include <deque>
#include <mutex>
#include <thread>

#if ! JUCE_WINDOWS
 #include <stdlib.h>
#endif

namespace
{
using namespace lmtest;
using namespace lm;

/** The test's stand-in for the message thread: callbacks queue here and the test drains them. */
struct Mailbox
{
    StemPoster poster()
    {
        return [this] (std::function<void()> f)
        {
            std::lock_guard<std::mutex> g (lock);
            queue.push_back (std::move (f));
        };
    }

    void drain()
    {
        for (;;)
        {
            std::function<void()> f;
            {
                std::lock_guard<std::mutex> g (lock);
                if (queue.empty())
                    return;
                f = std::move (queue.front());
                queue.pop_front();
            }
            f();
        }
    }

    template <typename Done>
    bool waitFor (Done done, int timeoutMs)
    {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds (timeoutMs);
        while (std::chrono::steady_clock::now() < end)
        {
            drain();
            if (done())
                return true;
            std::this_thread::sleep_for (std::chrono::milliseconds (5));
        }
        drain();
        return done();
    }

    std::mutex lock;
    std::deque<std::function<void()>> queue;
};

std::shared_ptr<SongTake> sineTake (int64_t n, double rate, int channels)
{
    auto t = std::make_shared<SongTake>();
    t->channels.assign ((size_t) channels, std::vector<float> ((size_t) n));
    for (int c = 0; c < channels; ++c)
        for (int64_t i = 0; i < n; ++i)
            t->channels[(size_t) c][(size_t) i] = (float) (0.4 * std::sin (2.0 * 3.14159265358979 * (440.0 + 110.0 * c) * (double) i / rate)
                                                           + 0.1 * std::sin (2.0 * 3.14159265358979 * 55.0 * (double) i / rate));
    return t;
}

/** A separator that is deliberately wrong: a scaled copy, noise, a scaled copy, silence. */
Separator imperfectSeparator()
{
    return [] (const StereoAudio& in, const StemProgress& progress, const std::atomic<bool>&,
               std::array<StereoAudio, 4>& out, juce::String&)
    {
        progress (0.0f, "Splitting");
        juce::Random rng (7);
        for (auto& s : out)
        {
            s.left.assign (in.length(), 0.0f);
            s.right.assign (in.length(), 0.0f);
        }
        for (size_t i = 0; i < in.length(); ++i)
        {
            out[0].left[i] = 0.3f * in.left[i];
            out[0].right[i] = 0.3f * in.right[i];
            out[1].left[i] = 0.1f * (rng.nextFloat() - 0.5f);
            out[1].right[i] = 0.1f * (rng.nextFloat() - 0.5f);
            out[2].left[i] = 0.2f * in.left[i];
            out[2].right[i] = 0.2f * in.right[i];
        }
        progress (1.0f, "Splitting");
        return true;
    };
}

double maxSumError (const SongTake& source, const StemResult& r)
{
    double worst = 0.0;
    for (int c = 0; c < source.numChannels(); ++c)
        for (int64_t i = 0; i < source.length(); ++i)
        {
            double sum = 0.0;
            for (const auto& t : r.takes)
                sum += t->channels[(size_t) c][(size_t) i];
            worst = std::max (worst, std::abs (sum - (double) source.channels[(size_t) c][(size_t) i]));
        }
    return worst;
}

struct JobOutcome
{
    bool done = false, failed = false;
    StemResult result;
    juce::String error;
    std::vector<juce::String> phases;
    float lastProgress = 0.0f;
};

void setEnv (const char* name, const juce::String& value)
{
   #if JUCE_WINDOWS
    _putenv_s (name, value.toRawUTF8());
   #else
    if (value.isEmpty())
        unsetenv (name);
    else
        setenv (name, value.toRawUTF8(), 1);
   #endif
}

juce::File tempFolder (const juce::String& prefix)
{
    return juce::File::getSpecialLocation (juce::File::tempDirectory)
        .getChildFile (prefix + juce::String::toHexString (juce::Random::getSystemRandom().nextInt()));
}

class StemSplitTest : public juce::UnitTest
{
public:
    StemSplitTest() : juce::UnitTest ("StemSplit", "Song") {}

    JobOutcome runJob (std::shared_ptr<const SongTake> take, double rate, Separator sep, int timeoutMs = 20000)
    {
        Mailbox mail;
        JobOutcome o;
        StemJob job (take, rate, std::move (sep),
                     [&o] (float f, const juce::String& phase)
                     {
                         o.lastProgress = f;
                         if (o.phases.empty() || o.phases.back() != phase)
                             o.phases.push_back (phase);
                     },
                     [&o] (StemResult r) { o.result = r; o.done = true; },
                     [&o] (const juce::String& e) { o.error = e; o.failed = true; });
        job.setPoster (mail.poster());
        job.start();
        mail.waitFor ([&] { return o.done || o.failed; }, timeoutMs);
        return o;
    }

    void runTest() override
    {
        beginTest ("stems of a stereo 48 kHz take sum back to it exactly, whatever the separator got wrong");
        {
            const auto take = sineTake (72000, 48000.0, 2);
            const auto o = runJob (take, 48000.0, imperfectSeparator());
            expect (o.done, "the job delivers: " + o.error);
            if (o.done)
            {
                for (const auto& t : o.result.takes)
                {
                    expectEquals (t->numChannels(), 2);
                    expectEquals ((int64_t) t->length(), (int64_t) take->length());
                }
                expect (maxSumError (*take, o.result) < 1.0e-4, "stems sum to the source");
                // order: Drums = the 0.3 copy, Other holds the rest (the 0.2 copy and the residual)
                const auto i = (size_t) 30000;
                expectWithinAbsoluteError (o.result.takes[StemResult::Drums]->channels[0][i], 0.3f * take->channels[0][i], 0.02f);
                expect (std::abs (o.result.takes[StemResult::Vocals]->channels[0][i]) < 0.02f, "Vocals is the silent stem");
                float otherPeak = 0.0f;
                for (size_t k = 20000; k < 21000; ++k)
                    otherPeak = std::max (otherPeak, std::abs (o.result.takes[StemResult::Other]->channels[0][k]));
                expect (otherPeak > 0.1f, "Other carries what the others did not");
                expectEquals (o.phases.front(), juce::String ("Loading model"));
                expect (std::find (o.phases.begin(), o.phases.end(), juce::String ("Splitting")) != o.phases.end() && o.phases.back() == "Finishing");
                expectWithinAbsoluteError (o.lastProgress, 1.0f, 1e-6f);
            }
        }

        beginTest ("a mono 44.1 kHz take gives mono stems that sum to it");
        {
            const auto take = sineTake (50001, 44100.0, 1);
            const auto o = runJob (take, 44100.0, imperfectSeparator());
            expect (o.done, o.error);
            if (o.done)
            {
                for (const auto& t : o.result.takes)
                {
                    expectEquals (t->numChannels(), 1);
                    expectEquals ((int64_t) t->length(), (int64_t) take->length());
                }
                expect (maxSumError (*take, o.result) < 1.0e-4);
            }
        }

        beginTest ("a separator's failure comes back as plain words");
        {
            const auto o = runJob (sineTake (4000, 44100.0, 1), 44100.0,
                                   [] (const StereoAudio&, const StemProgress&, const std::atomic<bool>&,
                                       std::array<StereoAudio, 4>&, juce::String& error)
                                   { error = "Not enough memory"; return false; });
            expect (o.failed && ! o.done);
            expectEquals (o.error, juce::String ("Not enough memory"));
        }

        beginTest ("cancelling mid-run delivers nothing and leaves the song and its undo history alone");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            SongItem item;
            item.take = sineTake (5000, 48000.0, 2);
            item.length = 5000;
            const auto id = song.insert (item);

            Mailbox mail;
            std::atomic<bool> entered { false }, sawCancel { false };
            bool delivered = false;
            {
                StemJob job (item.take, 48000.0,
                             [&] (const StereoAudio&, const StemProgress& progress, const std::atomic<bool>& cancel,
                                  std::array<StereoAudio, 4>&, juce::String&)
                             {
                                 progress (0.3f, "Splitting");
                                 entered = true;
                                 for (int i = 0; i < 1000 && ! cancel; ++i)
                                     std::this_thread::sleep_for (std::chrono::milliseconds (5));
                                 sawCancel = cancel.load();
                                 return false;
                             },
                             [&] (float, const juce::String&) { delivered = true; },
                             [&] (StemResult) { delivered = true; },
                             [&] (const juce::String&) { delivered = true; });
                job.setPoster (mail.poster());
                job.start();
                for (int i = 0; i < 400 && ! entered; ++i)
                    std::this_thread::sleep_for (std::chrono::milliseconds (5));
                expect (entered);
                job.cancel();
                for (int i = 0; i < 400 && job.isRunning(); ++i)
                    std::this_thread::sleep_for (std::chrono::milliseconds (5));
                expect (! job.isRunning(), "the job stops promptly");
            }
            mail.drain();
            expect (sawCancel);
            expect (! delivered, "a cancelled job delivers nothing");
            expectEquals ((int) song.items().size(), 1);
            expect (song.find (id) != nullptr && ! song.find (id)->muted);
            expect (song.undo(), "the insert is still the one undo step");
            expect (! song.canUndo());
        }

        beginTest ("destroying a job whose callbacks are still queued never calls them");
        {
            Mailbox mail;
            bool called = false;
            {
                StemJob job (sineTake (4000, 44100.0, 1), 44100.0, imperfectSeparator(),
                             [&] (float, const juce::String&) { called = true; },
                             [&] (StemResult) { called = true; }, [&] (const juce::String&) { called = true; });
                job.setPoster (mail.poster());
                job.start();
                for (int i = 0; i < 400; ++i)
                {
                    {
                        std::lock_guard<std::mutex> g (mail.lock);
                        if (mail.queue.size() >= 4)
                            break;
                    }
                    std::this_thread::sleep_for (std::chrono::milliseconds (5));
                }
            }
            mail.drain();
            expect (! called);
        }

        beginTest ("addStems mutes the source and adds four named members in one stack, as one undo step");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            SongItem src;
            src.take = sineTake (6000, 48000.0, 2);
            src.track = 2;
            src.start = 9000;
            src.length = 12000;
            src.offset = 100;
            src.fadeIn = 50;
            src.fadeOut = 70;
            src.reverse = true;
            src.gain = 0.7f;
            src.pan = -0.25f;
            src.sourceScene = 1;
            src.sourceTrack = 3;
            src.printed = true;
            const auto id = song.insert (src);
            const auto before = song.items();

            const std::array<std::shared_ptr<const SongTake>, 4> takes { sineTake (6000, 48000.0, 2), sineTake (6000, 48000.0, 2),
                                                                         sineTake (6000, 48000.0, 2), sineTake (6000, 48000.0, 2) };
            expect (song.addStems (9999, takes).empty(), "an unknown source is refused");
            expect (song.addStems (id, { takes[0], nullptr, takes[2], takes[3] }).empty(), "a missing take is refused");
            expectEquals ((int) song.items().size(), 1);

            const auto ids = song.addStems (id, takes);
            expectEquals ((int) ids.size(), 4);
            expectEquals ((int) song.items().size(), 5);
            const auto* source = song.find (id);
            expect (source != nullptr && source->muted);
            expect (source != nullptr && source->stack != 0);
            const char* names[] { "Drums", "Bass", "Vocals", "Other" };
            for (size_t i = 0; i < ids.size(); ++i)
            {
                const auto* s = song.find (ids[i]);
                expect (s != nullptr);
                if (s == nullptr || source == nullptr)
                    continue;
                expectEquals (s->name, juce::String (names[i]));
                expectEquals (SongNames::item (info, *s), juce::String (names[i]));
                expectEquals (s->stack, source->stack);
                expectEquals (s->track, 2);
                expectEquals ((int64_t) s->start, (int64_t) 9000);
                expectEquals ((int64_t) s->length, (int64_t) 12000);
                expectEquals ((int64_t) s->offset, (int64_t) 100);
                expectEquals ((int64_t) s->fadeIn, (int64_t) 50);
                expectEquals ((int64_t) s->fadeOut, (int64_t) 70);
                expect (s->reverse && s->printed && ! s->muted);
                expectWithinAbsoluteError (s->gain, 0.7f, 1e-6f);
                expectWithinAbsoluteError (s->pan, -0.25f, 1e-6f);
                expectEquals (s->sourceScene, 1);
                expectEquals (s->sourceTrack, 3);
                expect (s->take == takes[i]);
            }
            expectEquals ((int) song.stackMembers (source->stack).size(), 5);

            expect (song.undo(), "one undo step");
            expectEquals ((int) song.items().size(), 1);
            const auto& back = song.items()[0];
            expectEquals (back.id, before[0].id);
            expect (! back.muted && back.stack == 0 && back.name.isEmpty() && back.take == before[0].take);
            expect (song.redo());
            expectEquals ((int) song.items().size(), 5);
            expect (song.undo() && song.undo() && song.items().empty(), "the insert before it is the next step");
            expect (song.redo() && song.redo());
            expect (song.find (id)->muted);
            expectEquals (song.find (ids[3])->name, juce::String ("Other"));
        }

        beginTest ("stems of a stack member join that stack");
        {
            Rig r;
            const auto clip = [&] (int track, float v)
            {
                std::vector<float> data (3000, v);
                const float* p[] { data.data() };
                r.engine->installClip (track, 0, p, 1, 3000);
                r.block (16);
                r.engine->service();
            };
            clip (0, 0.1f);
            clip (1, 0.2f);
            ProjectInfo info;
            SongModel song (*r.engine, info);
            const auto members = song.addSceneStack (0, 2, 0);
            expectEquals ((int) members.size(), 2);
            const auto stack = song.find (members[0])->stack;
            expect (stack != 0);
            const auto ids = song.addStems (members[0], { sineTake (3000, 48000.0, 1), sineTake (3000, 48000.0, 1),
                                                          sineTake (3000, 48000.0, 1), sineTake (3000, 48000.0, 1) });
            expectEquals ((int) ids.size(), 4);
            for (const auto sid : ids)
                expectEquals (song.find (sid)->stack, stack);
            expectEquals ((int) song.stackMembers (stack).size(), 6);
            expect (song.find (members[0])->muted && ! song.find (members[1])->muted);
        }

        beginTest ("an item's name is saved with the project; old projects without one load unchanged");
        {
            const auto folder = tempFolder ("LoopMindStemNameTest-");
            {
                Rig r;
                ProjectInfo info;
                SongModel song (*r.engine, info);
                SongItem a;
                a.take = sineTake (2000, 48000.0, 1);
                a.length = 2000;
                const auto id = song.insert (a);
                song.addStems (id, { sineTake (2000, 48000.0, 1), sineTake (2000, 48000.0, 1),
                                     sineTake (2000, 48000.0, 1), sineTake (2000, 48000.0, 1) });
                juce::String error;
                expect (ProjectIO::save (*r.engine, info, folder, error), error);
            }
            {
                Rig r;
                ProjectInfo info;
                juce::String error;
                expect (ProjectIO::load (*r.engine, info, folder, error), error);
                expectEquals ((int) info.songItems.size(), 5);
                if (info.songItems.size() == 5)
                {
                    expectEquals (info.songItems[0].name, juce::String());
                    expect (info.songItems[0].muted);
                    expectEquals (info.songItems[1].name, juce::String ("Drums"));
                    expectEquals (info.songItems[4].name, juce::String ("Other"));
                    expectEquals (info.songItems[2].stack, info.songItems[0].stack);
                }
            }
            folder.deleteRecursively();
        }

        beginTest ("a song with a stem stack renders with no audio-thread allocation");
        {
            Rig r;
            ProjectInfo info;
            SongModel song (*r.engine, info);
            SongItem a;
            a.take = sineTake (4000, 48000.0, 2);
            a.length = 8000;
            a.track = 1;
            const auto id = song.insert (a);
            song.addStems (id, { sineTake (4000, 48000.0, 2), sineTake (4000, 48000.0, 2),
                                 sineTake (4000, 48000.0, 2), sineTake (4000, 48000.0, 2) });
            r.engine->song().play();
            r.block (256);
            const auto before = allocguard::count();
            {
                allocguard::Scope guard;
                for (int i = 0; i < 30; ++i)
                    r.block (256);
            }
            expectEquals (allocguard::count() - before, 0LL);
            r.engine->song().collectGarbage();
        }

        beginTest ("the model file: a wrong file is not installed; the hash is checked");
        {
            const auto folder = tempFolder ("LoopMindStemModelTest-");
            folder.createDirectory();
            const auto file = folder.getChildFile ("model.bin");
            {
                juce::FileOutputStream out (file);
                const std::vector<char> zeros (1 << 20, 0);
                juce::int64 left = StemModelFile::kSize;
                while (left > 0)
                {
                    const auto n = (size_t) std::min<juce::int64> (left, (juce::int64) zeros.size());
                    out.write (zeros.data(), n);
                    left -= (juce::int64) n;
                }
            }
            expectEquals (file.getSize(), (juce::int64) StemModelFile::kSize);
            const auto originalOverride = juce::SystemStats::getEnvironmentVariable ("LOOPMIND_STEM_MODEL", {});
            setEnv ("LOOPMIND_STEM_MODEL", file.getFullPathName());
            expectEquals (StemModelFile::path().getFullPathName(), file.getFullPathName());
            expect (! StemModelFile::isInstalled(), "right size, wrong hash");
            setEnv ("LOOPMIND_STEM_MODEL", folder.getChildFile ("missing.bin").getFullPathName());
            expect (! StemModelFile::isInstalled(), "missing");
            setEnv ("LOOPMIND_STEM_MODEL", {});
            expect (StemModelFile::path().getFullPathName().endsWith (StemModelFile::kFileName));
            expect (StemModelFile::path().getFullPathName().contains ("LoopMind"));
            setEnv ("LOOPMIND_STEM_MODEL", originalOverride);

            const auto small = folder.getChildFile ("abc.bin");
            small.replaceWithText ("abc");
            const juce::String abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
            expect (StemModelFile::verify (small, 3, abc));
            expect (! StemModelFile::verify (small, 3, "00" + abc.substring (2)));
            expect (! StemModelFile::verify (small, 4, abc));
            folder.deleteRecursively();
        }

        beginTest ("the download tries the next address, checks the hash, and moves the file into place");
        {
            const auto folder = tempFolder ("LoopMindStemDownloadTest-");
            folder.createDirectory();
            const auto good = folder.getChildFile ("good.bin");
            good.replaceWithText ("abc");
            const auto bad = folder.getChildFile ("bad.bin");
            bad.replaceWithText ("abd");
            const juce::String abc = "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
            const auto run = [&] (std::vector<juce::String> urls, const juce::File& target, juce::String& error)
            {
                Mailbox mail;
                bool done = false, ok = false;
                double last = 0.0;
                StemModelFile::Download::Spec spec;
                spec.urls = std::move (urls);
                spec.target = target;
                spec.size = 3;
                spec.sha256 = abc;
                spec.post = mail.poster();
                StemModelFile::Download d (spec, [&] (double f, juce::int64, juce::int64) { last = f; },
                                           [&] (bool o, const juce::String& e) { ok = o; error = e; done = true; });
                d.start();
                mail.waitFor ([&] { return done; }, 10000);
                expect (done);
                if (ok)
                    expectWithinAbsoluteError (last, 1.0, 1e-9);
                return ok;
            };
            juce::String error;
            const auto target = folder.getChildFile ("models").getChildFile ("m.bin");
            expect (! run ({ juce::URL (bad).toString (true) }, target, error));
            expect (error.containsIgnoreCase ("checksum"), error);
            expect (! target.exists() && ! target.getSiblingFile ("m.bin.part").exists());
            expect (! run ({ juce::URL (folder.getChildFile ("nothing.bin")).toString (true) }, target, error));
            expect (error.isNotEmpty());
            expect (run ({ juce::URL (folder.getChildFile ("nothing.bin")).toString (true), juce::URL (bad).toString (true),
                           juce::URL (good).toString (true) }, target, error), error);
            expect (target.existsAsFile() && ! target.getSiblingFile ("m.bin.part").exists());
            expect (StemModelFile::verify (target, 3, abc));
            folder.deleteRecursively();
        }

       #if LOOPMIND_STEMS
        beginTest ("the real separator splits drums, bass and a tone and the stems sum back exactly");
        {
            if (! StemModelFile::isInstalled())
            {
                logMessage ("skipped: no model");
            }
            else
            {
                const double rate = 48000.0;
                const int64_t n = (int64_t) (6.0 * rate);
                auto take = std::make_shared<SongTake>();
                take->channels.assign (2, std::vector<float> ((size_t) n));
                juce::Random rng (3);
                for (int64_t i = 0; i < n; ++i)
                {
                    const auto t = (double) i / rate;
                    const auto beat = std::fmod (t, 0.5);
                    const auto kick = beat < 0.15 ? std::sin (2.0 * 3.14159265358979 * (120.0 - 400.0 * beat) * beat) * std::exp (-beat * 20.0) : 0.0;
                    const auto hat = (std::fmod (t + 0.25, 0.5) < 0.04 ? 0.5 : 0.0) * (rng.nextFloat() * 2.0 - 1.0);
                    const auto bass = 0.3 * std::sin (2.0 * 3.14159265358979 * 55.0 * t);
                    const auto tone = 0.15 * std::sin (2.0 * 3.14159265358979 * 660.0 * t);
                    take->channels[0][(size_t) i] = (float) (0.8 * kick + hat + bass + tone);
                    take->channels[1][(size_t) i] = (float) (0.8 * kick + 0.7 * hat + bass + 0.8 * tone);
                }
                const auto o = runJob (take, rate, makeDemucsSeparator (StemModelFile::path()), 300000);
                expect (o.done, "the job delivers: " + o.error);
                if (o.done)
                {
                    expect (maxSumError (*take, o.result) < 1.0e-4, "stems sum to the source");
                    const auto rms = [] (const SongTake& t)
                    {
                        double s = 0.0;
                        for (const auto v : t.channels[0])
                            s += (double) v * v;
                        return std::sqrt (s / (double) t.length());
                    };
                    expect (rms (*o.result.takes[StemResult::Drums]) > 1.0e-3, "Drums is not silent");
                    expect (rms (*o.result.takes[StemResult::Bass]) > 1.0e-3, "Bass is not silent");
                    logMessage ("real separator RMS: drums " + juce::String (rms (*o.result.takes[0]), 4) + ", bass "
                                + juce::String (rms (*o.result.takes[1]), 4) + ", vocals " + juce::String (rms (*o.result.takes[2]), 4)
                                + ", other " + juce::String (rms (*o.result.takes[3]), 4));
                }
            }
        }
       #endif
    }
};

static StemSplitTest stemSplitTest;
} // namespace
