#pragma once

#include <juce_core/juce_core.h>

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace lm
{
/** A parsed Neural Amp Modeler (.nam) model: immutable weights plus the precomputed
    steady state for silence. Own implementation of the NAM file format (no third-party
    code): A1 WaveNet (0.5.x), A2 WaveNet (0.7.x: per-layer kernels and activations,
    bottleneck, layer 1x1, convolutional head), LSTM, and "SlimmableContainer" (the
    largest submodel is used). */
struct NamWeights;

/** WaveNet models run layer by layer over chunks of up to this many samples. */
inline constexpr int kNamBlock = 32;

/** Message thread: reads and parses a .nam file. Returns null and sets `error` on failure. */
std::shared_ptr<const NamWeights> loadNamModel (const juce::File&, juce::String& error);
std::shared_ptr<const NamWeights> parseNamModel (const juce::var& json, juce::String& error);

/** The model's "sample_rate" (48000 when absent). */
double namSampleRate (const NamWeights&) noexcept;
/** metadata.loudness (dB), NaN when absent. */
float namLoudnessDb (const NamWeights&) noexcept;
/** Floats a NamRunner needs (history rings and scratch) to run this model. */
size_t namStateFloats (const NamWeights&) noexcept;
/** Human-readable description, e.g. "WaveNet (A2, 8 ch, 23 layers)". */
juce::String namArchitecture (const NamWeights&);

/** Per-instance state of a model. prepare() allocates (message thread); bind(), reset() and
    process() are lock- and allocation-free (audio thread). Runs in chunks of up to kNamBlock samples with no lookahead, so
    it adds no latency and works with any block size. */
class NamRunner
{
public:
    void prepare (size_t capacityFloats);
    /** Binds `model` and resets to its silent steady state. False (and unbound) when the
        model is null or needs more than the prepared capacity. */
    bool bind (const NamWeights* model) noexcept;
    void reset() noexcept;
    bool bound() const noexcept { return model != nullptr; }
    const NamWeights* current() const noexcept { return model; }
    size_t capacity() const noexcept { return state.size(); }
    /** The raw state (history rings, LSTM h/c, scratch); used to settle LSTM models. */
    const float* stateData() const noexcept { return state.data(); }
    /** `in` may equal `out`. Unbound: writes silence. */
    void process (const float* in, float* out, int n) noexcept;

private:
    float step (float x) noexcept;
    void processWaveNet (const float* in, float* out, int n) noexcept;   // n <= kNamBlock
    float stepLstm (float x) noexcept;

    const NamWeights* model = nullptr;
    std::vector<float> state;
    uint32_t t = 0;
};

/** The .nam files of the models folder (Documents/LoopMind/Models), each identified by a
    24-bit id of its file name, which an Amp slot stores (AmpParam::Model). Loaded models are
    never freed before shutdown, so find() is lock-free and safe on the audio thread. */
class NamLibrary
{
public:
    static constexpr int kMaxEntries = 128;

    static NamLibrary& instance();

    juce::File folder() const;
    void setFolder (const juce::File&);
    /** Message thread: loads every *.nam of the folder that is new or changed (by file
        name and modification time). Cheap when nothing changed. */
    void scan();

    const NamWeights* find (uint32_t id) const noexcept;
    struct Item { uint32_t id; juce::String name; };
    std::vector<Item> list() const;
    juce::String nameFor (uint32_t id) const;
    /** Load errors of the last scan (file name: reason). */
    juce::StringArray errors() const;
    static uint32_t idForName (const juce::String& fileName) noexcept;
    /** The largest namStateFloats of the loaded models (0 when none). */
    size_t maxStateFloats() const noexcept { return maxState.load (std::memory_order_acquire); }

private:
    NamLibrary() = default;

    struct Entry
    {
        uint32_t id = 0;
        juce::String name;
        juce::Time modified;
        std::shared_ptr<const NamWeights> weights;
    };

    mutable std::mutex lock;
    juce::File customFolder;
    std::vector<Entry> entries;
    juce::StringArray loadErrors;
    std::vector<std::shared_ptr<const NamWeights>> owned;
    static constexpr size_t kPublished = 512;
    std::array<std::atomic<uint32_t>, kPublished> publishedIds {};
    std::array<std::atomic<const NamWeights*>, kPublished> publishedWeights {};
    std::atomic<size_t> publishedCount { 0 };
    std::atomic<size_t> maxState { 0 };
};
} // namespace lm
