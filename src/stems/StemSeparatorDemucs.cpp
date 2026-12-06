// The real separator: demucs.cpp (third_party/demucs.cpp, MIT) running htdemucs on several threads.
//
// The multi-threaded driver is adapted from demucs.cpp's cli-apps/threaded_inference.hpp (MIT,
// Sevag Hanssian and the demucs.cpp contributors; after free-music-demixer): the song is cut into
// one segment per thread, each padded by 0.75 s of its neighbours, separated independently, and
// overlap-added with a triangular ramp.

#include "StemSplitter.h"

#if LOOPMIND_STEMS

#include "model.hpp"
#include "tensor.hpp"

#include <Eigen/Dense>

#include <algorithm>
#include <cmath>
#include <memory>
#include <mutex>
#include <thread>

namespace lm
{
namespace
{
struct Cancelled {};

constexpr int kOverlap = 33075;          // 0.75 s at 44.1 kHz
constexpr double kSegmentSeconds = 30.0;   // at least this much audio per thread

Eigen::Tensor3dXf separateThreaded (const demucscpp::demucs_model& model, const Eigen::MatrixXf& audio, int numThreads,
                                    const std::function<void (float)>& progress, const std::atomic<bool>& cancel)
{
    const int total = (int) audio.cols();
    const int segmentLength = (int) std::ceil ((double) total / (double) numThreads);
    constexpr int kSources = 4;

    std::vector<Eigen::MatrixXf> segments;
    for (int i = 0; i < numThreads; ++i)
    {
        const int start = i * segmentLength;
        const int end = std::min (total, start + segmentLength);
        Eigen::MatrixXf segment = Eigen::MatrixXf::Zero (2, std::max (0, end - start) + 2 * kOverlap);
        if (i == 0)
            segment.block (0, 0, 2, kOverlap).colwise() = audio.col (0);
        else
            segment.block (0, 0, 2, kOverlap) = audio.block (0, start - kOverlap, 2, kOverlap);
        if (i == numThreads - 1)
            segment.block (0, end - start + kOverlap, 2, total - end) = audio.block (0, end, 2, total - end);
        else
            segment.block (0, end - start + kOverlap, 2, kOverlap) = audio.block (0, end, 2, kOverlap);
        segment.block (0, kOverlap, 2, end - start) = audio.block (0, start, 2, end - start);
        segments.push_back (std::move (segment));
    }

    std::vector<Eigen::Tensor3dXf> outs ((size_t) numThreads);
    std::vector<float> done ((size_t) numThreads, 0.0f);
    std::vector<juce::String> errors ((size_t) numThreads);
    std::mutex lock;
    int lastPercent = -1;

    const auto work = [&] (int i)
    {
        try
        {
            const auto& segment = segments[(size_t) i];
            // silence has no standard deviation: the model would divide by zero
            if (segment.cwiseAbs().maxCoeff() < 1.0e-7f)
            {
                outs[(size_t) i] = Eigen::Tensor3dXf (kSources, 2, (int) segment.cols());
                outs[(size_t) i].setZero();
                std::lock_guard<std::mutex> g (lock);
                done[(size_t) i] = 1.0f;
                return;
            }
            outs[(size_t) i] = demucscpp::demucs_inference (model, segment, [&, i] (float p, const std::string&)
            {
                if (cancel)
                    throw Cancelled {};
                float mean = 0.0f;
                int percent;
                {
                    std::lock_guard<std::mutex> g (lock);
                    done[(size_t) i] = std::clamp (p, 0.0f, 1.0f);
                    for (const auto d : done)
                        mean += d;
                    mean /= (float) numThreads;
                    percent = (int) (mean * 100.0f);
                    if (percent == lastPercent)
                        return;
                    lastPercent = percent;
                }
                progress (mean);
            });
        }
        catch (const Cancelled&) {}
        catch (const std::exception& e) { errors[(size_t) i] = e.what(); }
    };

    std::vector<std::thread> threads;
    for (int i = 0; i < numThreads; ++i)
        threads.emplace_back (work, i);
    for (auto& t : threads)
        t.join();

    if (cancel)
        throw Cancelled {};
    for (const auto& e : errors)
        if (e.isNotEmpty())
            throw std::runtime_error (e.toStdString());

    Eigen::Tensor3dXf final (kSources, 2, total);
    final.setZero();

    Eigen::VectorXf ramp (segmentLength);
    for (int i = 0; i < segmentLength; ++i)
        ramp (i) = (float) std::min (i + 1, segmentLength - i);
    ramp /= ramp.maxCoeff();

    Eigen::VectorXf weights = Eigen::VectorXf::Zero (total);
    for (int i = 0; i < numThreads; ++i)
    {
        const auto& out = outs[(size_t) i];
        const int segmentStart = i * segmentLength;
        const int length = (int) out.dimension (2);
        for (int j = 0; j < segmentLength + 2 * kOverlap && j < length; ++j)
        {
            const int g = segmentStart + j - kOverlap;
            if (g < 0 || g >= total)
                continue;
            float w = 1.0f;
            if (j < kOverlap)
                w = ramp (std::min (j, segmentLength - 1));
            else if (j >= segmentLength)
                w = ramp (std::clamp (segmentLength + 2 * kOverlap - j - 1, 0, segmentLength - 1));
            for (int t = 0; t < kSources; ++t)
                for (int ch = 0; ch < 2; ++ch)
                    final (t, ch, g) += out (t, ch, j) * w;
            weights (g) += w;
        }
    }
    for (int g = 0; g < total; ++g)
        if (weights (g) > 0.0f)
            for (int t = 0; t < kSources; ++t)
                for (int ch = 0; ch < 2; ++ch)
                {
                    const auto v = final (t, ch, g) / weights (g);
                    final (t, ch, g) = std::isfinite (v) ? v : 0.0f;
                }
    return final;
}
} // namespace

Separator makeDemucsSeparator (const juce::File& modelFile)
{
    return [modelFile] (const StereoAudio& in, const StemProgress& progress, const std::atomic<bool>& cancel,
                        std::array<StereoAudio, 4>& out, juce::String& error) -> bool
    {
        try
        {
            progress (0.0f, "Loading model");
            auto model = std::make_unique<demucscpp::demucs_model>();
            if (! demucscpp::load_demucs_model (modelFile.getFullPathName().toStdString(), model.get()))
            {
                error = "Could not load the stem model " + modelFile.getFileName() + ". Delete it and download it again.";
                return false;
            }
            if (cancel)
                return false;

            const int n = (int) in.length();
            Eigen::MatrixXf audio (2, n);
            for (int i = 0; i < n; ++i)
            {
                audio (0, i) = in.left[(size_t) i];
                audio (1, i) = in.right[(size_t) i];
            }
            const auto seconds = (double) n / kStemRate;
            const auto cores = std::max (1, juce::SystemStats::getNumPhysicalCpus());
            const auto threads = std::clamp ((int) std::ceil (seconds / kSegmentSeconds), 1, cores);

            progress (0.0f, "Splitting");
            const auto result = separateThreaded (*model, audio, threads,
                                                  [&] (float f) { progress (f, "Splitting"); }, cancel);
            model.reset();   // free the weights (about 85 MB, plus the working buffers)

            for (int s = 0; s < 4; ++s)
            {
                out[(size_t) s].left.resize ((size_t) n);
                out[(size_t) s].right.resize ((size_t) n);
                for (int i = 0; i < n; ++i)
                {
                    out[(size_t) s].left[(size_t) i] = result (s, 0, i);
                    out[(size_t) s].right[(size_t) i] = result (s, 1, i);
                }
            }
            return true;
        }
        catch (const Cancelled&)
        {
            return false;
        }
        catch (const std::bad_alloc&)
        {
            error = "Not enough memory to split this audio. Try a shorter item.";
            return false;
        }
        catch (const std::exception& e)
        {
            error = juce::String ("The separation failed: ") + e.what();
            return false;
        }
    };
}
} // namespace lm
#endif
