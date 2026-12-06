#include "PluginScanner.h"

namespace lm
{
namespace
{
juce::int64 modificationTime (const juce::String& fileOrId)
{
    if (! juce::File::isAbsolutePath (fileOrId))
        return 0;   // an Audio Unit identifier
    const juce::File f (fileOrId);
    return f.exists() ? f.getLastModificationTime().toMilliseconds() : 0;
}

juce::String shortName (const juce::String& fileOrId)
{
    return juce::File::isAbsolutePath (fileOrId) ? juce::File (fileOrId).getFileName() : fileOrId;
}
} // namespace

PluginScanner::PluginScanner (juce::AudioPluginFormatManager& f, PluginCatalog& c, Options o)
    : juce::Thread ("LoopMind plugin scan"), formats (f), catalog (c), options (std::move (o))
{
}

PluginScanner::~PluginScanner()
{
    *alive = false;
    cancel();
}

void PluginScanner::start (bool full)
{
    if (isThreadRunning())
        return;
    fullScan.store (full);
    startThread (juce::Thread::Priority::background);
}

void PluginScanner::cancel()
{
    stopThread (options.timeoutMs + 2000);
}

juce::String PluginScanner::getStatus() const
{
    const juce::ScopedLock sl (statusLock);
    return status;
}

void PluginScanner::setStatus (const juce::String& text)
{
    const juce::ScopedLock sl (statusLock);
    status = text;
}

juce::FileSearchPath PluginScanner::searchPath (juce::AudioPluginFormat& format, const PluginCatalog& catalog)
{
    auto path = format.getDefaultLocationsToSearch();
   #if JUCE_WINDOWS
    if (format.getName() == "VST3")
    {
        // per-user installs (no admin rights needed) land here
        const auto local = juce::File::getSpecialLocation (juce::File::windowsLocalAppData)
                               .getChildFile ("Programs").getChildFile ("Common").getChildFile ("VST3");
        path.addIfNotAlreadyThere (local);
    }
   #endif
    if (format.getName() != "AudioUnit")   // AUs come from the system, not from folders
        for (const auto& folder : catalog.getUserFolders())
            if (juce::File::isAbsolutePath (folder))
                path.addIfNotAlreadyThere (juce::File (folder));
    path.removeNonExistentPaths();
    return path;
}

void PluginScanner::run()
{
    scanAll (fullScan.load());
    if (threadShouldExit())
        return;
    juce::MessageManager::callAsync ([this, alive = alive]
    {
        if (*alive && onFinished)
            onFinished();
    });
}

void PluginScanner::scanNow (bool full)
{
    scanAll (full);
}

void PluginScanner::scanAll (bool full)
{
    if (full)
        catalog.clearScanned();

    struct Job { juce::AudioPluginFormat* format; juce::String file; };
    std::vector<Job> jobs;
    for (auto* format : formats.getFormats())
    {
        if (! format->canScanForPlugins())
            continue;
        const auto files = format->searchPathsForPlugins (searchPath (*format, catalog), true, false);
        catalog.removeMissing (format->getName(), files);
        for (const auto& file : files)
            if (full || ! catalog.isUpToDate (format->getName(), file, modificationTime (file)))
                if (! catalog.isBlacklisted (format->getName(), file))
                    jobs.push_back ({ format, file });
    }

    for (size_t i = 0; i < jobs.size() && ! threadShouldExit(); ++i)
    {
        setStatus ("Scanning " + shortName (jobs[i].file) + " (" + juce::String ((int) i + 1) + " of "
                   + juce::String ((int) jobs.size()) + ")");
        scanFile (*jobs[i].format, jobs[i].file, modificationTime (jobs[i].file));
    }

    const auto found = catalog.getTypes().size();
    const auto blocked = catalog.getBlacklist().size();
    setStatus (juce::String (found) + (found == 1 ? " plugin" : " plugins")
               + (blocked > 0 ? " (" + juce::String (blocked) + " blacklisted)" : juce::String()));
    catalog.save();
}

void PluginScanner::scanFile (juce::AudioPluginFormat& format, const juce::String& fileOrId, juce::int64 modTime)
{
    juce::Array<juce::PluginDescription> found;
    if (options.outOfProcess && ! format.isTrivialToScan())
    {
        juce::String failure;
        if (! scanInChild (format, fileOrId, found, failure))
        {
            if (! threadShouldExit())
                catalog.blacklist (format.getName(), fileOrId, failure);
            return;
        }
    }
    else
    {
        juce::OwnedArray<juce::PluginDescription> results;
        format.findAllTypesForFile (results, fileOrId);
        for (auto* d : results)
            found.add (*d);
    }
    catalog.setScanResult (format.getName(), fileOrId, modTime, found);
}

bool PluginScanner::scanInChild (juce::AudioPluginFormat& format, const juce::String& fileOrId,
                                 juce::Array<juce::PluginDescription>& found, juce::String& failure)
{
    const auto result = juce::File::createTempFile (".xml");
    juce::ChildProcess child;
    const juce::StringArray args { options.childExecutable.getFullPathName(), kChildFlag, format.getName(), fileOrId,
                                   result.getFullPathName() };
    if (! child.start (args, 0))
    {
        failure = "Could not start the scanner";
        return false;
    }

    const auto started = juce::Time::getMillisecondCounter();
    while (child.isRunning())
    {
        if (threadShouldExit() || juce::Time::getMillisecondCounter() - started > (juce::uint32) options.timeoutMs)
        {
            child.kill();
            result.deleteFile();
            failure = threadShouldExit() ? "Scan cancelled" : "Timed out while loading";
            return false;
        }
        child.waitForProcessToFinish (50);
    }

    const auto exitCode = child.getExitCode();
    auto xml = juce::parseXML (result);
    result.deleteFile();
    if (exitCode != 0 || xml == nullptr || ! xml->hasTagName ("LoopMindScan"))
    {
        failure = "Crashed while loading (exit code " + juce::String ((int) exitCode) + ")";
        return false;
    }
    for (auto* e : xml->getChildIterator())
    {
        juce::PluginDescription d;
        if (d.loadFromXml (*e))
            found.add (d);
    }
    return true;
}

int PluginScanner::runChild (juce::AudioPluginFormatManager& manager, const juce::StringArray& args)
{
    if (args.size() < 3)
        return 2;
    juce::AudioPluginFormat* format = nullptr;
    for (auto* f : manager.getFormats())
        if (f->getName() == args[0])
            format = f;
    if (format == nullptr)
        return 2;

    juce::OwnedArray<juce::PluginDescription> results;
    format->findAllTypesForFile (results, args[1]);
    juce::XmlElement root ("LoopMindScan");
    for (auto* d : results)
        root.addChildElement (d->createXml().release());
    return root.writeTo (juce::File (args[2])) ? 0 : 3;
}
} // namespace lm
