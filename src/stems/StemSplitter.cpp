#include "StemSplitter.h"
#include "../engine/Resampler.h"

#include <cmath>
#include <future>

namespace lm
{
namespace
{
std::vector<float> resampled (const std::vector<float>& in, int64_t outLength, double step)
{
    std::vector<float> out ((size_t) std::max<int64_t> (0, outLength), 0.0f);
    Resampler::process (in.data(), (int64_t) in.size(), out.data(), outLength, step, false);
    return out;
}
} // namespace

struct StemJob::Shared
{
    std::atomic<bool> alive { true }, cancelled { false };
    StemPoster post = defaultStemPoster();
    StemProgress onProgress;
    std::function<void (StemResult)> onDone;
    std::function<void (const juce::String&)> onError;
};

StemJob::StemJob (std::shared_ptr<const SongTake> s, double sourceRate, Separator sep, StemProgress progress,
                  std::function<void (StemResult)> done, std::function<void (const juce::String&)> error)
    : juce::Thread ("Split stems"), shared (std::make_shared<Shared>()), source (std::move (s)),
      rate (sourceRate), separator (std::move (sep))
{
    shared->onProgress = std::move (progress);
    shared->onDone = std::move (done);
    shared->onError = std::move (error);
}

StemJob::~StemJob()
{
    shared->alive = false;
    shared->cancelled = true;
    stopThread (-1);
}

void StemJob::start()
{
    startThread();
}

void StemJob::setPoster (StemPoster p)
{
    shared->post = std::move (p);
}

void StemJob::cancel()
{
    shared->cancelled = true;
}

void StemJob::run()
{
    const auto sh = shared;
    const auto report = [sh] (float fraction, const juce::String& phase)
    {
        sh->post ([sh, fraction, phase]
        {
            if (sh->alive && ! sh->cancelled && sh->onProgress)
                sh->onProgress (fraction, phase);
        });
    };
    const auto fail = [sh] (const juce::String& why)
    {
        if (sh->cancelled)
            return;
        sh->post ([sh, why]
        {
            if (sh->alive && ! sh->cancelled && sh->onError)
                sh->onError (why);
        });
    };

    if (source == nullptr || source->length() <= 0 || rate <= 0.0 || ! separator)
    {
        fail ("There is no audio to split");
        return;
    }
    try
    {
        const auto n = source->length();
        const bool mono = source->numChannels() < 2;
        const auto& cancelled = sh->cancelled;
        report (0.0f, "Loading model");

        // the take as 44.1 kHz stereo
        StereoAudio in;
        const auto& src0 = source->channels[0];
        const auto& src1 = mono ? source->channels[0] : source->channels[1];
        if (std::abs (rate - kStemRate) < 1.0e-6)
        {
            in.left = src0;
            in.right = src1;
        }
        else
        {
            const auto m = std::max<int64_t> (1, (int64_t) std::llround ((double) n * kStemRate / rate));
            in.left = resampled (src0, m, rate / kStemRate);
            if (cancelled)
                return;
            in.right = mono ? in.left : resampled (src1, m, rate / kStemRate);
        }
        if (cancelled)
            return;

        std::array<StereoAudio, 4> raw;
        juce::String error;
        const bool ok = separator (in, [&] (float f, const juce::String& phase)
                                   { report (0.02f + 0.93f * juce::jlimit (0.0f, 1.0f, f), phase); },
                                   cancelled, raw, error);
        if (cancelled)
            return;
        if (! ok)
        {
            fail (error.isNotEmpty() ? error : juce::String ("The separation failed"));
            return;
        }
        report (0.95f, "Finishing");

        // each stem back at the take's rate and exact length (demucs order: drums, bass, other, vocals)
        const auto channels = mono ? 1 : 2;
        std::array<std::vector<std::vector<float>>, 4> back;
        std::vector<std::future<void>> pending;
        for (size_t s = 0; s < 4; ++s)
        {
            back[s].resize ((size_t) channels);
            pending.push_back (std::async (std::launch::async, [&, s]
            {
                if (cancelled)
                    return;
                for (int c = 0; c < channels; ++c)
                {
                    const auto& a = raw[s].left;
                    const auto& b = raw[s].right;
                    std::vector<float> ch;
                    if (mono)
                    {
                        ch.resize (a.size());   // a mono source gives mono stems
                        for (size_t i = 0; i < a.size(); ++i)
                            ch[i] = 0.5f * (a[i] + (i < b.size() ? b[i] : 0.0f));
                    }
                    else
                        ch = c == 0 ? a : b;
                    if (std::abs (rate - kStemRate) < 1.0e-6)
                    {
                        ch.resize ((size_t) n, 0.0f);
                        back[s][(size_t) c] = std::move (ch);
                    }
                    else
                        back[s][(size_t) c] = resampled (ch, n, kStemRate / rate);
                }
            }));
        }
        for (auto& f : pending)
            f.get();
        if (cancelled)
            return;

        // what the separator missed goes to Other: the four stems sum to the source
        const std::array<size_t, 4> demucsIndex { 0, 1, 3, 2 };   // Drums, Bass, Vocals, Other
        StemResult result;
        std::array<std::shared_ptr<SongTake>, 4> takes;
        for (auto& t : takes)
        {
            t = std::make_shared<SongTake>();
            t->channels.resize ((size_t) channels);
        }
        for (int c = 0; c < channels; ++c)
        {
            const auto& original = source->channels[(size_t) c];
            auto& d = back[0][(size_t) c];
            auto& b = back[1][(size_t) c];
            auto& o = back[2][(size_t) c];
            auto& v = back[3][(size_t) c];
            for (int64_t i = 0; i < n; ++i)
            {
                const auto sum = (double) d[(size_t) i] + b[(size_t) i] + o[(size_t) i] + v[(size_t) i];
                o[(size_t) i] = (float) ((double) o[(size_t) i] + ((double) original[(size_t) i] - sum));
            }
            for (size_t s = 0; s < 4; ++s)
                takes[s]->channels[(size_t) c] = std::move (back[demucsIndex[s]][(size_t) c]);
        }
        for (size_t s = 0; s < 4; ++s)
            result.takes[s] = takes[s];

        if (cancelled)
            return;
        sh->post ([sh, result]
        {
            if (sh->alive && ! sh->cancelled && sh->onProgress)
                sh->onProgress (1.0f, "Finishing");
            if (sh->alive && ! sh->cancelled && sh->onDone)
                sh->onDone (result);
        });
    }
    catch (const std::exception& e)
    {
        fail (juce::String ("The separation failed: ") + e.what());
    }
}
} // namespace lm
