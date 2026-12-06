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
/** One impulse response at one sample rate: trimmed, faded and normalised. Immutable. */
struct CabIr
{
    uint32_t id = 0;
    double sampleRate = 0.0;
    std::vector<float> taps;
};

/** User cabinet IRs (WAV/AIFF/FLAC files the user loads). Files are copied into the IR
    folder (%APPDATA%\LoopMind\IRs) and identified by a 24-bit id derived from the file
    name, which is what a Cab slot stores (as a float parameter) in projects and presets.

    Threading: import/prepareRate/registerImpulse run on the message thread (file reads and
    resampling happen there, never on the audio thread). find() is lock-free and safe on
    the audio thread; published IRs are never freed before shutdown. */
class CabIrLibrary
{
public:
    static constexpr int kMaxTaps = 2048;
    static constexpr int kMaxEntries = 64;
    /** Built-in cabinets use ids above the 24-bit range of file ids. */
    static constexpr uint32_t kBuiltInIdBase = 0x1000000u;

    static CabIrLibrary& instance();

    juce::File folder() const;
    /** Documents/LoopMind/IRs: also scanned (in place, not copied) unless setFolder() was used. */
    static juce::File documentsFolder();
    /** Tests point the library at a temporary folder. */
    void setFolder (const juce::File&);

    /** Copy `file` into the IR folder (unless it is already there), load it at every
        prepared rate and return its id (0 on failure). */
    uint32_t import (const juce::File& file, juce::String& error);
    /** Register an in-memory IR (tests, or a generated response). */
    uint32_t registerImpulse (const juce::String& name, const float* samples, int length, double sourceRate);
    /** Load every IR of the folder at `rate`. Cheap after the first call for a rate. */
    void prepareRate (double rate);

    const CabIr* find (uint32_t id, double rate) const noexcept;

    /** Prepares the built-in cabinets at `rate` once: designs the procedural ones
        (designBuiltInCabinet) and resamples, pre-delay trims, caps and levels the embedded
        AK-SPKRS IRs (kAkCabinetFiles, decoded once and cached). Message thread. */
    void prepareBuiltIns (double rate);
    /** Lock-free; nullptr until prepareBuiltIns ran for `rate`. `model` is a kCabinetNames
        index: a designed cabinet or an AK cabinet. */
    const CabIr* builtIn (int model, double rate) const noexcept { return find (kBuiltInIdBase + (uint32_t) model, rate); }
    juce::String nameFor (uint32_t id) const;
    struct Item { uint32_t id; juce::String name; };
    std::vector<Item> list() const;

    static uint32_t idForName (const juce::String& fileName) noexcept;

private:
    CabIrLibrary() = default;

    struct Source
    {
        uint32_t id = 0;
        juce::String name;
        std::vector<float> samples;
        double rate = 0.0;
    };

    void scanFolderLocked();
    bool readFileLocked (const juce::File&, Source&, juce::String& error) const;
    uint32_t addSourceLocked (Source&&);
    void buildLocked (const Source&, double rate);
    void publishLocked (std::unique_ptr<CabIr>);

    mutable std::mutex lock;
    juce::File customFolder;
    bool scanned = false;
    std::vector<Source> sources;
    std::vector<Source> embedded;    // decoded AK-SPKRS IRs (built-in, not listed as user IRs)
    std::vector<double> rates, builtInRates;
    std::vector<std::unique_ptr<CabIr>> owned;
    static constexpr size_t kPublished = 512;
    std::array<std::atomic<const CabIr*>, kPublished> published {};
    std::atomic<size_t> publishedCount { 0 };
};
} // namespace lm
