// macOS side of the updater: what codesign, spctl and the bundle say, gathered with the system tools,
// then judged by the pure rules in UpdateCore (checkMacBundle, macEligibility), which are unit tested
// on every platform. Mirrors MindSuite's Desktop/update-guard.cjs: the app inside the download must
// be LoopMind (bundle id), from the same Developer ID team as the running copy, hardened, notarized,
// and exactly the announced, newer version. Nothing is installed until "Restart to update".

#include "Updater.h"

#if JUCE_MAC
 #include <unistd.h>
#endif

namespace lm::update
{
#if JUCE_MAC
namespace
{
struct Ran
{
    int exitCode = -1;
    juce::String output;
};

juce::StringArray command (std::initializer_list<juce::String> parts)
{
    juce::StringArray args;
    for (const auto& part : parts)
        args.add (part);
    return args;
}

Ran run (std::initializer_list<juce::String> parts, int timeoutMs = 120000)
{
    const auto args = command (parts);
    Ran result;
    juce::ChildProcess process;
    if (! process.start (args, juce::ChildProcess::wantStdOut | juce::ChildProcess::wantStdErr))
        return result;
    result.output = process.readAllProcessOutput();
    if (! process.waitForProcessToFinish (timeoutMs))
    {
        process.kill();
        return result;
    }
    result.exitCode = (int) process.getExitCode();
    return result;
}

juce::File runningBundle()
{
    return juce::File::getSpecialLocation (juce::File::currentApplicationFile);
}

CodeSignature signatureOf (const juce::File& app)
{
    // codesign -dvv writes its facts to stderr; both streams are read
    return parseCodesign (run ({ "/usr/bin/codesign", "-dvv", app.getFullPathName() }).output);
}
} // namespace

Eligibility macCurrentEligibility (bool feedOverride)
{
    const auto app = runningBundle();
    MacInstallFacts facts;
    facts.bundlePath = app.getFullPathName();
    facts.parentWritable = app.getParentDirectory().hasWriteAccess();
    if (! feedOverride)
        facts.signature = signatureOf (app);
    return macEligibility (facts, feedOverride);
}

MacInstaller::MacInstaller (juce::String version, bool notarizedRequired)
    : runningVersion (std::move (version)), requireNotarized (notarizedRequired)
{
}

juce::String MacInstaller::prepare (const juce::File& zip, const FeedEntry& entry)
{
    if (! zip.hasFileExtension ("zip"))
        return "The macOS update must be a zip of LoopMind.app.";

    const auto stage = zip.getParentDirectory().getChildFile ("stage-" + entry.version);
    stage.deleteRecursively();
    if (! stage.createDirectory())
        return "LoopMind cannot unpack the update in " + stage.getParentDirectory().getFullPathName() + ".";
    // ditto keeps the code signature, symlinks and extended attributes intact
    if (run ({ "/usr/bin/ditto", "-x", "-k", zip.getFullPathName(), stage.getFullPathName() }).exitCode != 0)
    {
        stage.deleteRecursively();
        return "LoopMind could not unpack the update.";
    }

    MacBundleFacts facts;
    for (const auto& item : juce::RangedDirectoryIterator (stage, false, "*", juce::File::findFilesAndDirectories))
    {
        const auto name = item.getFile().getFileName();
        if (name.startsWithChar ('.') || name == "__MACOSX")
            continue;
        ++facts.topLevelItems;
        facts.topLevelName = name;
    }
    const auto app = stage.getChildFile ("LoopMind.app");
    if (facts.topLevelItems == 1 && app.isDirectory())
    {
        const auto verified = run ({ "/usr/bin/codesign", "--verify", "--deep", "--strict", app.getFullPathName() });
        facts.deepVerifyOk = verified.exitCode == 0;
        facts.verifyError = verified.output.trim();
        facts.signature = signatureOf (app);
        facts.shortVersion = run ({ "/usr/libexec/PlistBuddy", "-c", "Print :CFBundleShortVersionString",
                                    app.getChildFile ("Contents/Info.plist").getFullPathName() })
                                 .output.trim();
        const auto assessed = run ({ "/usr/sbin/spctl", "--assess", "--type", "execute", "--verbose=4", app.getFullPathName() });
        facts.notarized = assessed.exitCode == 0 && spctlSaysNotarized (assessed.output);
    }

    const auto running = signatureOf (runningBundle());
    if (const auto error = checkMacBundle (facts, entry.version, runningVersion, running.team, requireNotarized); error.isNotEmpty())
    {
        stage.deleteRecursively();
        return error;
    }
    stagedApp = app;
    return {};
}

juce::String MacInstaller::launch()
{
    if (! stagedApp.isDirectory())
        return "The verified update is missing.";
    const auto folder = stagedApp.getParentDirectory().getParentDirectory();
    const auto script = folder.getChildFile ("update-helper.sh");
    const auto log = folder.getChildFile ("update-helper.log");
    if (! script.replaceWithText (macSwapScript ((int) getpid(), runningBundle().getFullPathName(), stagedApp.getFullPathName())))
        return "LoopMind could not write the update helper.";

    // detached: the helper outlives LoopMind, waits for it to quit, swaps and reopens the app
    const auto shellCommand = "/usr/bin/nohup /bin/sh " + shellQuote (script.getFullPathName()) + " > "
                         + shellQuote (log.getFullPathName()) + " 2>&1 &";
    juce::ChildProcess shell;
    if (! shell.start (lm::update::command ({ "/bin/sh", "-c", shellCommand }), 0))
        return "LoopMind could not start the update helper.";
    shell.waitForProcessToFinish (5000);
    return {};
}

#else

Eligibility macCurrentEligibility (bool)
{
    return { false, "LoopMind does not update itself on this system." };
}

MacInstaller::MacInstaller (juce::String version, bool notarizedRequired)
    : runningVersion (std::move (version)), requireNotarized (notarizedRequired)
{
}

juce::String MacInstaller::prepare (const juce::File&, const FeedEntry&)
{
    return "The macOS installer runs on macOS only.";
}

juce::String MacInstaller::launch()
{
    return "The macOS installer runs on macOS only.";
}

#endif
} // namespace lm::update
