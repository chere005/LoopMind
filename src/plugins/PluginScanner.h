#pragma once

#include "PluginCatalog.h"

#include <atomic>
#include <functional>
#include <memory>

namespace lm
{
/** Finds plugins without ever blocking the app or the audio: a background thread walks the
    standard folders (and the user's) and scans each new or changed file in a child process
    (`<exe> --plugin-scan <format> <file> <result.xml>`), so a plugin that crashes or hangs
    while loading takes down only that child. A crash (no result, non-zero exit) or a
    timeout blacklists the file; the blacklist is kept until the user retries it.

    Standard folders: VST3 in C:\Program Files\Common Files\VST3 and
    %LOCALAPPDATA%\Programs\Common\VST3 on Windows, /Library/Audio/Plug-Ins/VST3 and
    ~/Library/Audio/Plug-Ins/VST3 on macOS, where Audio Units come from the system. */
class PluginScanner : private juce::Thread
{
public:
    struct Options
    {
        /** false: scan in this process (tests with the fake format; trivial formats always). */
        bool outOfProcess = true;
        juce::File childExecutable = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
        int timeoutMs = 30000;
    };

    PluginScanner (juce::AudioPluginFormatManager&, PluginCatalog&, Options);
    ~PluginScanner() override;

    /** Background scan. `full` rescans every file (the Rescan button), otherwise only new or
        changed ones (startup). No-op while a scan runs. */
    void start (bool full);
    void cancel();
    bool isScanning() const noexcept { return isThreadRunning(); }
    /** "Scanning Foo.vst3 (3 of 12)", "42 plugins (2 blacklisted)"... Any thread. */
    juce::String getStatus() const;

    /** Synchronous scan on the calling thread (tests). */
    void scanNow (bool full);

    /** Called on the message thread when a background scan finished. */
    std::function<void()> onFinished;

    /** The child side: args = { format, fileOrIdentifier, resultFile }. Returns the exit code. */
    static int runChild (juce::AudioPluginFormatManager&, const juce::StringArray& args);
    static constexpr const char* kChildFlag = "--plugin-scan";

    /** The folders a format is searched in: its defaults plus the user's folders. */
    static juce::FileSearchPath searchPath (juce::AudioPluginFormat&, const PluginCatalog&);

private:
    void run() override;
    void scanAll (bool full);
    void scanFile (juce::AudioPluginFormat&, const juce::String& fileOrId, juce::int64 modTime);
    bool scanInChild (juce::AudioPluginFormat&, const juce::String& fileOrId, juce::Array<juce::PluginDescription>& found,
                      juce::String& failure);
    void setStatus (const juce::String&);

    juce::AudioPluginFormatManager& formats;
    PluginCatalog& catalog;
    Options options;
    std::atomic<bool> fullScan { false };
    mutable juce::CriticalSection statusLock;
    juce::String status;
    std::shared_ptr<bool> alive = std::make_shared<bool> (true);   // message thread
};
} // namespace lm
