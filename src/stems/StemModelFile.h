#pragma once

#include "StemPost.h"

#include <juce_core/juce_core.h>

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

namespace lm
{
/** The Demucs model the SONG view's "Split stems" runs (htdemucs, 4 sources, f16 weights): where
    it lives, whether a good copy is installed, and a cancellable download of it. */
namespace StemModelFile
{
    constexpr const char* kFileName = "ggml-model-htdemucs-4s-f16.bin";
    constexpr juce::int64 kSize = 83994361;
    constexpr const char* kSha256 = "72b17c42d308982ddb5069bc3bf48b81a5aac4cb6516e4366c0fa7cef6df0064";

    /** The download sources, tried in order. */
    std::vector<juce::String> defaultUrls();
    /** `<application data>/LoopMind/models/<file>`, or the file named by the environment variable
        LOOPMIND_STEM_MODEL (tests, development). */
    juce::File path();
    /** Is a good copy at path()? The size must match; the SHA-256 is checked once per session
        (the first call, per file, size and modification time) and the answer remembered. */
    bool isInstalled();
    /** The same check for any file against any size and hash (the cache is shared). */
    bool verify (const juce::File& file, juce::int64 size, const juce::String& sha256);
    /** SHA-256 of a file as lower-case hex (empty on a read error). */
    juce::String hashOf (const juce::File& file);

    /** Downloads the model on its own thread into `<target>.part`, checks size and hash, and moves
        it into place. Callbacks arrive on the message thread; nothing is called after the object
        is destroyed or cancel() was called. */
    class Download : private juce::Thread
    {
    public:
        struct Spec
        {
            std::vector<juce::String> urls = defaultUrls();
            juce::File target = path();
            juce::int64 size = kSize;
            juce::String sha256 = kSha256;
            StemPoster post = defaultStemPoster();   // tests: their own queue
        };

        /** `onProgress`: bytes done / total (0..1) and the bytes. `onDone`: ok, or the reason in plain words. */
        Download (Spec, std::function<void (double fraction, juce::int64 bytes, juce::int64 total)> onProgress,
                  std::function<void (bool ok, const juce::String& error)> onDone);
        ~Download() override;

        void start();
        void cancel();

    private:
        struct Shared;
        void run() override;
        bool tryUrl (const juce::String& url, juce::String& error);

        Spec spec;
        std::shared_ptr<Shared> shared;
    };
}
} // namespace lm
