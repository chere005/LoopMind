#pragma once

#include "../engine/Engine.h"
#include "../engine/MixerFx.h"

#include <juce_audio_formats/juce_audio_formats.h>
#include <array>
#include <vector>

namespace lm
{
enum class MixerStripKind { Track, Bus, Output, Master };

/** Names and other non-audio project data owned by the message thread. */
struct ProjectInfo
{
    ProjectInfo();
    void applyFxStack (Engine&, MixerStripKind, int index, int scene = -1) const;
    const FxStackConfig& trackFxForScene (int track, int scene) const;

    std::array<juce::String, kMaxTracks> trackNames;
    std::array<juce::String, kMaxScenes> sceneNames;
    std::array<std::array<juce::String, kMaxScenes>, kMaxTracks> clipNames;
    std::array<juce::String, kMixerBusCount> busNames;
    std::array<FxStackConfig, kMaxTracks> trackFx;
    std::array<std::array<std::optional<FxStackConfig>, kMaxScenes>, kMaxTracks> sceneTrackFx;
    std::array<FxStackConfig, kMixerBusCount> busFx;
    std::array<FxStackConfig, kMixerOutputCount> outputFx;
    juce::File folder;   // empty until saved / loaded

    /** Clip entries of the loaded project whose audio could not be imported (locked or
        cloud-only file, unreadable...). Saving keeps them (and never deletes their WAVs) so
        a failed open can never turn into lost recordings. */
    juce::Array<juce::var> unloadedClips;
};

/** A project folder contains project.loopmind (JSON) and 32-bit float WAVs under audio. */
namespace ProjectIO
{
    constexpr const char* kProjectFileName = "project.loopmind";
    constexpr int kFormatVersion = 1;

    /** Saves without ever damaging the previous save: every clip is written to a new,
        uniquely named WAV and verified, the JSON is written to a temporary file and then
        swapped in, and only after that are the WAVs the old JSON used (and the new one does
        not) deleted. If anything fails, the files written so far are removed and the
        existing project is left exactly as it was. */
    bool save (const Engine& engine, const ProjectInfo& info, const juce::File& folder, juce::String& error);

    /** Posts commands to the engine (ResetAll, settings, clip installs). The engine applies
        them at its next block. Clips are resampled to the engine's rate when the project
        was saved at another rate, keeping whole multiples of the master loop. */
    bool load (Engine& engine, ProjectInfo& info, const juce::File& folder, juce::String& error);

    /** Clear the mixer state that belongs to the previous project. Message thread only. */
    void resetMixer (Engine&);

    /** Writes `file` (never deletes first) and verifies it by reading the header back. */
    bool writeWav (const juce::File& file, const float* const* data, int numChannels,
                   int64_t length, double sampleRate, juce::String& error);

    struct ReadOptions
    {
        int64_t maxLength = 0;     // > 0: truncate the result to this many samples
        int64_t exactLength = 0;   // > 0: resample to exactly this many samples
        bool cyclic = false;       // the file is one loop period (seamless resampling)
        bool* truncated = nullptr; // set when maxLength cut the file
    };

    /** Read WAV/AIFF/FLAC/Ogg (max 2 channels), resampled to targetSampleRate with a
        band-limited (anti-aliased) windowed-sinc resampler. Thread-safe: imports run it on
        a background thread. */
    bool readAudio (const juce::File& file, double targetSampleRate,
                    std::vector<std::vector<float>>& out, juce::String& error,
                    const ReadOptions& options = {});

    bool exportClip (const Engine& engine, int track, int scene, const juce::File& file, juce::String& error);
    /** Synchronous import, capped at the engine's max clip length. */
    bool importClip (Engine& engine, int track, int scene, const juce::File& file, juce::String& error,
                     bool* truncated = nullptr);

    /** After the device sample rate changed from oldRate to the engine's current rate:
        resample every clip (message thread) and reinstall it, rescaling the master loop
        and keeping whole-multiple clip lengths. The transport must be stopped. */
    bool resampleSession (Engine& engine, double oldRate, juce::String& error);

    /** Target length of a clip when moving it from one rate to another. */
    int64_t rescaledLength (int64_t length, double exactLength, int64_t oldMaster, int64_t newMaster,
                            double ratio, double& newExactLength);

    bool isSupportedAudioFile (const juce::File& f);
}
} // namespace lm
