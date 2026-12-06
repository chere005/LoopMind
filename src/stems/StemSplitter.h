#pragma once

#include "../engine/Song.h"
#include "StemPost.h"

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#ifndef LOOPMIND_STEMS
 #define LOOPMIND_STEMS 0
#endif

namespace lm
{
/** The four stems of a take, in the order the SONG view lays them out. */
struct StemResult
{
    enum Stem { Drums = 0, Bass, Vocals, Other };
    std::array<std::shared_ptr<const SongTake>, 4> takes;
};

/** Stereo audio, both channels the same length. */
struct StereoAudio
{
    std::vector<float> left, right;
    size_t length() const noexcept { return left.size(); }
};

/** phase: "Loading model", "Splitting" or "Finishing"; fraction 0..1 within the whole job. */
using StemProgress = std::function<void (float fraction, const juce::String& phase)>;

/** A source separator: stereo 44.1 kHz in, four stereo stems out in Demucs order (drums, bass,
    other, vocals), each as long as the input. Runs on the job's thread; it reports progress,
    stops early (returning false, `error` empty) when `cancel` becomes true, and reports a
    failure as false with plain words in `error`. */
using Separator = std::function<bool (const StereoAudio& in, const StemProgress&, const std::atomic<bool>& cancel,
                                      std::array<StereoAudio, 4>& out, juce::String& error)>;

constexpr double kStemRate = 44100.0;

#if LOOPMIND_STEMS
/** The real separator: Demucs (htdemucs) from the model file, on several threads, freeing the
    model when done. */
Separator makeDemucsSeparator (const juce::File& modelFile);
#endif

/** Splits one take into four stems on its own thread. The take (any rate, mono or stereo) is
    resampled to 44.1 kHz, separated, and every stem comes back at the take's rate and exact
    length; what the separator missed (source minus the stems' sum) is added to Other so the four
    stems always sum to the source (a mono source gives mono stems).

    start() may be called once. Callbacks run on the message thread and never after cancel() or
    after the job is destroyed; a cancelled job delivers nothing. */
class StemJob : private juce::Thread
{
public:
    StemJob (std::shared_ptr<const SongTake> source, double sourceRate, Separator separator,
             StemProgress onProgress,
             std::function<void (StemResult)> onDone,
             std::function<void (const juce::String&)> onError);
    ~StemJob() override;

    /** Before start(): where callbacks are delivered (default: the message thread). */
    void setPoster (StemPoster);
    void start();
    /** Stop at the next chance; nothing is delivered afterwards. */
    void cancel();
    bool isRunning() const { return isThreadRunning(); }

private:
    struct Shared;
    void run() override;
    std::shared_ptr<Shared> shared;
    std::shared_ptr<const SongTake> source;
    double rate;
    Separator separator;
};
} // namespace lm
