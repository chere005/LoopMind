#pragma once

#include <juce_audio_processors_headless/juce_audio_processors_headless.h>

#include <vector>

namespace lm
{
/** The plugins LoopMind knows: what the scanner found, which files crashed or hung the
    scan (the blacklist), which files were scanned and when (so the startup scan only looks
    at new or changed files) and the user's extra folders. Saved as plugins.xml in the app
    settings folder. Thread-safe: the scanner thread adds, the UI reads copies. */
class PluginCatalog
{
public:
    struct Blocked
    {
        juce::String format, file, reason;
    };

    PluginCatalog() = default;
    explicit PluginCatalog (juce::File storage) : file (std::move (storage)) {}

    static juce::File defaultFile();

    bool load();
    bool save() const;
    void setStorage (juce::File f) { file = std::move (f); }

    juce::Array<juce::PluginDescription> getTypes() const;
    juce::Array<juce::PluginDescription> getEffects() const;
    juce::Array<juce::PluginDescription> getInstruments() const;
    juce::Array<Blocked> getBlacklist() const;
    juce::StringArray getUserFolders() const;
    void setUserFolders (const juce::StringArray&);

    /** By uid (PluginDescription::createIdentifierString), else by format + name. */
    bool find (const juce::String& uid, const juce::String& format, const juce::String& name,
               juce::PluginDescription& out) const;

    /** Has `fileOrIdentifier` been scanned at this modification time (or is it blacklisted)? */
    bool isUpToDate (const juce::String& format, const juce::String& fileOrIdentifier, juce::int64 modTime) const;
    bool isBlacklisted (const juce::String& format, const juce::String& fileOrIdentifier) const;

    /** Replaces what a file provides (empty = no plugins in it) and clears its blacklist. */
    void setScanResult (const juce::String& format, const juce::String& fileOrIdentifier, juce::int64 modTime,
                        const juce::Array<juce::PluginDescription>& found);
    void blacklist (const juce::String& format, const juce::String& fileOrIdentifier, const juce::String& reason);
    /** Removes the entry so the next scan tries the file again. */
    void unblacklist (const juce::String& fileOrIdentifier);
    /** Forget files that are gone (keeps the blacklist). */
    void removeMissing (const juce::String& format, const juce::StringArray& stillThere);
    void clearScanned();

private:
    struct Scanned
    {
        juce::String format, file;
        juce::int64 modTime = 0;
    };

    juce::File file;
    mutable juce::CriticalSection lock;
    juce::Array<juce::PluginDescription> types;
    juce::Array<Blocked> blocked;
    std::vector<Scanned> scanned;
    juce::StringArray userFolders;
};
} // namespace lm
