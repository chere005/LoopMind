#include "Updater.h"
#include "UpdateKey.h"

namespace lm::update
{
PublicKey trustedPublicKey()
{
    const auto key = parsePublicKey (kUpdatePublicKey);
    jassert (key.has_value());   // UpdateKey.h must hold a valid minisign public key
    return key.value_or (PublicKey {});
}

//==============================================================================
namespace
{
std::unique_ptr<juce::InputStream> openUrl (const juce::String& url, int timeoutMs, int& status)
{
    status = 0;
    auto options = juce::URL::InputStreamOptions (juce::URL::ParameterHandling::inAddress)
                       .withConnectionTimeoutMs (timeoutMs)
                       .withNumRedirectsToFollow (5)
                       .withExtraHeaders ("Cache-Control: no-cache\r\nAccept: */*")
                       .withStatusCode (&status);
    return juce::URL (url).createInputStream (options);
}

juce::String firstLine (const juce::String& text)
{
    return text.upToFirstOccurrenceOf ("\n", false, false).substring (0, 300);
}
} // namespace

UpdateService::Options UpdateService::appOptions (const juce::String& runningVersion)
{
    Options o;
    o.runningVersion = runningVersion;
    o.publicKey = trustedPublicKey();
    o.downloadFolder = defaultDownloadFolder();
    if (const auto test = loopbackFeed (juce::SystemStats::getEnvironmentVariable (kFeedEnvVar, {})); test.isNotEmpty())
    {
        o.feedUrl = test;
        o.allowLoopback = true;
    }
    return o;
}

juce::File UpdateService::defaultDownloadFolder()
{
   #if JUCE_WINDOWS
    return juce::File::getSpecialLocation (juce::File::windowsLocalAppData).getChildFile ("LoopMind").getChildFile ("Updates");
   #elif JUCE_MAC
    return juce::File::getSpecialLocation (juce::File::userHomeDirectory)
        .getChildFile ("Library/Caches/LoopMind/Updates");
   #else
    return juce::File::getSpecialLocation (juce::File::tempDirectory).getChildFile ("LoopMind-updates");
   #endif
}

UpdateService::UpdateService (Options o) : opts (std::move (o)) {}

CheckOutcome UpdateService::check() const
{
    CheckOutcome out;
    int status = 0;
    auto stream = openUrl (opts.feedUrl, opts.timeoutMs, status);
    if (stream == nullptr || status == 404 || status == 403)
    {
        out.kind = CheckOutcome::Kind::NoInfo;
        out.message = stream == nullptr ? "LoopMind could not reach the update server." : "No update information is published yet.";
        return out;
    }
    if (status != 200)
    {
        out.kind = CheckOutcome::Kind::NoInfo;
        out.message = "The update server answered " + juce::String (status) + ".";
        return out;
    }
    juce::MemoryOutputStream body;
    body.writeFromInputStream (*stream, kMaxFeedBytes + 1);
    if ((juce::int64) body.getDataSize() > kMaxFeedBytes)
    {
        out.kind = CheckOutcome::Kind::Error;
        out.message = "The update information is too large.";
        return out;
    }
    const auto feed = parseFeed (body.toUTF8(), opts.platformKey, opts.allowLoopback);
    if (! feed.ok)
    {
        out.kind = feed.error.startsWith ("There is no update for this system") ? CheckOutcome::Kind::NoInfo : CheckOutcome::Kind::Error;
        out.message = feed.error;
        return out;
    }
    out.entry = feed.entry;
    out.kind = isNewer (feed.entry.version, opts.runningVersion) ? CheckOutcome::Kind::Available : CheckOutcome::Kind::UpToDate;
    return out;
}

juce::String UpdateService::verify (const juce::File& file, const FeedEntry& entry) const
{
    if (! isNewer (entry.version, opts.runningVersion))
        return "Version " + entry.version + " is not newer than " + opts.runningVersion + ".";
    if (! file.existsAsFile() || file.getSize() != entry.size)
        return "The download is incomplete.";
    if (sha512HexOfFile (file) != entry.sha512)
        return "The download does not match its SHA-512 checksum.";
    const auto signature = verifySignatureOfFile (entry.signature, opts.publicKey, file, entry.version);
    if (! signature.ok)
        return signature.error;
    return {};
}

UpdateService::Download UpdateService::download (const FeedEntry& entry, const std::function<bool (double)>& progress) const
{
    Download result;
    const auto name = assetFileName (entry.url);
    if (! isAllowedAssetUrl (entry.url, opts.allowLoopback) || name.isEmpty())
    {
        result.error = "The update's download address is not LoopMind's release page.";
        return result;
    }
    if (! opts.downloadFolder.createDirectory())
    {
        result.error = "LoopMind cannot write to " + opts.downloadFolder.getFullPathName() + ".";
        return result;
    }
    const auto target = opts.downloadFolder.getChildFile (name);
    const auto part = opts.downloadFolder.getChildFile (name + ".part");
    part.deleteFile();

    int status = 0;
    auto stream = openUrl (entry.url, opts.timeoutMs, status);
    if (stream == nullptr || status != 200)
    {
        result.error = stream == nullptr ? "LoopMind could not reach the download server."
                                         : "The download server answered " + juce::String (status) + ".";
        return result;
    }

    {
        juce::FileOutputStream out (part);
        if (! out.openedOk())
        {
            result.error = "LoopMind cannot write " + part.getFullPathName() + ".";
            return result;
        }
        juce::HeapBlock<char> buffer (1 << 16);
        juce::int64 written = 0;
        for (;;)
        {
            const auto n = stream->read (buffer.get(), 1 << 16);
            if (n < 0)
            {
                result.error = "The download was interrupted.";
                break;
            }
            if (n == 0)
                break;
            if (written + n > entry.size)
            {
                result.error = "The download is larger than announced.";
                break;
            }
            if (! out.write (buffer.get(), (size_t) n))
            {
                result.error = "LoopMind could not save the download (disk full?).";
                break;
            }
            written += n;
            if (progress && ! progress ((double) written / (double) entry.size))
            {
                result.error = "The download was cancelled.";
                break;
            }
        }
        out.flush();
        if (result.error.isEmpty() && (out.getStatus().failed() || written != entry.size))
            result.error = "The download is incomplete.";
    }
    if (result.error.isEmpty())
    {
        target.deleteFile();
        if (! part.moveFileTo (target))
            result.error = "LoopMind could not save the download.";
    }
    if (result.error.isEmpty())
        result.error = verify (target, entry);
    if (result.error.isNotEmpty())
    {
        part.deleteFile();
        target.deleteFile();
        return result;
    }
    result.ok = true;
    result.file = target;
    return result;
}

void UpdateService::cleanDownloadFolder (const juce::File& keep) const
{
    if (! opts.downloadFolder.isDirectory())
        return;
    for (const auto& entry : juce::RangedDirectoryIterator (opts.downloadFolder, false, "*", juce::File::findFilesAndDirectories))
    {
        const auto f = entry.getFile();
        if (f != keep)
            f.isDirectory() ? (void) f.deleteRecursively() : (void) f.deleteFile();
    }
}

//==============================================================================
WindowsInstaller::WindowsInstaller (Launcher l) : launcher (std::move (l))
{
    if (! launcher)
        launcher = [] (const juce::File& exe, const juce::StringArray& args)
        {
            return exe.startAsProcess (args.joinIntoString (" "));
        };
}

juce::StringArray WindowsInstaller::installerArguments()
{
    return { "/S", "/UPDATE", "/RELAUNCH" };
}

juce::String WindowsInstaller::prepare (const juce::File& download, const FeedEntry&)
{
    if (! download.hasFileExtension ("exe"))
        return "The Windows update must be the LoopMind installer (.exe).";
    installer = download;
    return {};
}

juce::String WindowsInstaller::launch()
{
    if (! installer.existsAsFile())
        return "The downloaded installer is missing.";
    return launcher (installer, installerArguments()) ? juce::String() : juce::String ("LoopMind could not start the installer.");
}

namespace
{
class RefusingInstaller final : public PlatformInstaller
{
public:
    juce::String prepare (const juce::File&, const FeedEntry&) override { return "LoopMind does not update itself on this system."; }
    juce::String launch() override { return "LoopMind does not update itself on this system."; }
};
} // namespace

std::unique_ptr<PlatformInstaller> makePlatformInstaller (const UpdateService& service)
{
   #if JUCE_WINDOWS
    juce::ignoreUnused (service);
    return std::make_unique<WindowsInstaller>();
   #elif JUCE_MAC
    return std::make_unique<MacInstaller> (service.options().runningVersion, ! service.usesTestFeed());
   #else
    juce::ignoreUnused (service);
    return std::make_unique<RefusingInstaller>();
   #endif
}

Eligibility macCurrentEligibility (bool feedOverride);   // MacUpdate.cpp

Eligibility currentEligibility (bool feedOverride)
{
   #if JUCE_WINDOWS
    WindowsInstallFacts facts;
    const auto exe = juce::File::getSpecialLocation (juce::File::currentExecutableFile);
    facts.exePath = exe.getFullPathName();
    facts.localAppData = juce::File::getSpecialLocation (juce::File::windowsLocalAppData).getFullPathName();
    facts.hasUninstaller = exe.getSiblingFile (kWindowsUninstaller).existsAsFile();
    facts.is64Bit = juce::SystemStats::isOperatingSystem64Bit() && sizeof (void*) == 8;
    return windowsEligibility (facts, feedOverride);
   #elif JUCE_MAC
    return macCurrentEligibility (feedOverride);
   #else
    juce::ignoreUnused (feedOverride);
    return { false, "LoopMind does not update itself on this system." };
   #endif
}

//==============================================================================
UpdateController::UpdateController (std::shared_ptr<UpdateService> s, std::shared_ptr<PlatformInstaller> i, UpdateUi& u,
                                    UpdateHost h)
    : service (std::move (s)), installer (std::move (i)), ui (u), host (std::move (h))
{
    if (! host.background)
        pool = std::make_unique<juce::ThreadPool> (juce::ThreadPoolOptions{}.withThreadName ("LoopMind updates").withNumberOfThreads (1));
}

UpdateController::~UpdateController()
{
    alive->store (false);
    if (pool != nullptr)
        pool->removeAllJobs (true, 10000);
}

void UpdateController::runInBackground (std::function<void()> work)
{
    if (host.background)
        host.background (std::move (work));
    else
        pool->addJob (std::move (work));
}

void UpdateController::Poster::operator() (std::function<void()> work) const
{
    // runs `work` on the message thread only while the controller is alive; `work` may capture
    // the controller, which is never touched off the message thread
    auto guarded = [token = token, work = std::move (work)]
    {
        if (token->load())
            work();
    };
    if (post)
        post (std::move (guarded));
    else
        juce::MessageManager::callAsync (std::move (guarded));
}

void UpdateController::setBadge (const juce::String& text)
{
    badge = text;
    ui.setBadge (text);
}

void UpdateController::start (juce::int64 nowMs)
{
    nextCheckMs = nowMs + kFirstCheckMs;
    service->cleanDownloadFolder();
}

void UpdateController::tick (juce::int64 nowMs)
{
    if (nextCheckMs < 0 || nowMs < nextCheckMs)
        return;
    nextCheckMs = nowMs + kCheckEveryMs;
    if (! host.automaticChecks || host.automaticChecks())
        check (false);
}

void UpdateController::checkNow()
{
    check (true);
}

void UpdateController::badgeClicked()
{
    if (currentPhase == Phase::Ready)
        offerRestart (true);
    else if (currentPhase == Phase::Idle && pendingError.isNotEmpty())
    {
        setBadge ({});
        ui.showMessage ("LoopMind could not download the update", std::exchange (pendingError, {}));
    }
    else if (currentPhase == Phase::Idle && available.version.isNotEmpty())
        showOffer();
}

void UpdateController::check (bool manual)
{
    if (currentPhase == Phase::Ready)
    {
        if (manual)
            offerRestart (true);
        return;
    }
    if (currentPhase == Phase::Downloading)
    {
        if (manual)
            ui.showMessage ("Downloading the update", "LoopMind will offer to restart when the download has finished.");
        return;
    }
    if (currentPhase != Phase::Idle)
        return;

    if (host.eligibility)
        if (const auto e = host.eligibility(); ! e.ok)
        {
            if (manual)
                ui.showMessage ("LoopMind cannot update itself", e.why);
            return;
        }

    currentPhase = Phase::Checking;
    auto svc = service;
    const Poster post { host.toMessageThread, alive };
    runInBackground ([this, svc, post, manual]
    {
        if (! post.token->load())
            return;
        auto outcome = svc->check();
        post ([this, outcome, manual] { handleCheck (outcome, manual); });
    });
}

void UpdateController::handleCheck (const CheckOutcome& outcome, bool manual)
{
    currentPhase = Phase::Idle;
    const auto running = service->options().runningVersion;
    switch (outcome.kind)
    {
        case CheckOutcome::Kind::UpToDate:
            if (manual)
                ui.showMessage ("LoopMind is up to date", "You have the latest version, " + running + ".");
            return;
        case CheckOutcome::Kind::NoInfo:
            if (manual)
                ui.showMessage ("No update information", "LoopMind found no update information right now. " + outcome.message);
            return;
        case CheckOutcome::Kind::Error:
            if (manual)
                ui.showMessage ("LoopMind could not check for updates", firstLine (outcome.message));
            return;
        case CheckOutcome::Kind::Available:
            break;
    }

    const auto& entry = outcome.entry;
    if (! manual && host.skippedVersion && host.skippedVersion() == entry.version)
        return;
    if (! manual && promptedThisLaunch.contains (entry.version))
        return;
    promptedThisLaunch.addIfNotAlreadyThere (entry.version);
    available = entry;

    if (! manual && host.session && offerStyle (host.session()) == OfferStyle::Badge)
    {
        setBadge ("Update " + entry.version + " available");
        return;
    }
    showOffer();
}

void UpdateController::showOffer()
{
    const auto entry = available;
    auto token = alive;
    ui.offerUpdate (entry, service->options().runningVersion, [this, token, entry] (UpdateUi::OfferChoice choice)
    {
        if (! token->load() || currentPhase != Phase::Idle)
            return;
        setBadge ({});
        if (choice == UpdateUi::OfferChoice::Download)
            startDownload();
        else if (choice == UpdateUi::OfferChoice::Skip && host.setSkippedVersion)
            host.setSkippedVersion (entry.version);
    });
}

void UpdateController::startDownload()
{
    currentPhase = Phase::Downloading;
    setBadge ("Downloading update " + available.version + "...");
    auto svc = service;
    auto inst = installer;
    const Poster post { host.toMessageThread, alive };
    const auto entry = available;
    runInBackground ([this, svc, inst, post, entry]
    {
        if (! post.token->load())
            return;
        int lastPercent = -1;
        auto result = svc->download (entry, [this, post, &lastPercent, entry] (double fraction)
        {
            const auto percent = (int) (fraction * 100.0);
            if (percent != lastPercent && percent % 5 == 0)
            {
                lastPercent = percent;
                post ([this, percent, entry]
                {
                    if (currentPhase == Phase::Downloading)
                        setBadge ("Downloading update " + entry.version + "... " + juce::String (percent) + "%");
                });
            }
            return post.token->load();
        });
        juce::String prepareError;
        if (result.ok && post.token->load())
            prepareError = inst->prepare (result.file, entry);
        post ([this, result, prepareError] { downloadFinished (result, prepareError); });
    });
}

void UpdateController::downloadFinished (const UpdateService::Download& result, const juce::String& prepareError)
{
    if (! result.ok || prepareError.isNotEmpty())
    {
        currentPhase = Phase::Idle;
        setBadge ({});
        if (result.file.existsAsFile())
            result.file.deleteFile();
        const auto error = result.ok ? prepareError : result.error;
        if (host.session && offerStyle (host.session()) == OfferStyle::Badge)
        {
            pendingError = error;   // no dialog while playing: the badge carries it
            setBadge ("Update failed - click for details");
        }
        else
            ui.showMessage ("LoopMind could not download the update", error);
        return;
    }
    currentPhase = Phase::Ready;
    readyFile = result.file;
    offerRestart (false);
}

void UpdateController::offerRestart (bool fromUser)
{
    const auto version = available.version;
    const auto readyBadge = "Update " + version + " ready - click to restart";
    if (! fromUser && host.session && offerStyle (host.session()) == OfferStyle::Badge)
    {
        setBadge (readyBadge);
        return;
    }
    auto token = alive;
    ui.offerRestart (version, [this, token, readyBadge] (bool restartNow)
    {
        if (! token->load() || currentPhase != Phase::Ready)
            return;
        if (restartNow)
            install();
        else
            setBadge (readyBadge);
    });
}

void UpdateController::install()
{
    const auto readyBadge = "Update " + available.version + " ready - click to restart";
    const auto state = host.session ? host.session() : SessionState {};
    switch (installGate (state))
    {
        case InstallGate::Blocked:
            setBadge (readyBadge);
            if (state.exporting && ! state.transportRunning && ! state.recording)
                ui.showMessage ("Export running", "LoopMind can install the update when the export is finished.");
            else
                ui.showMessage ("Stop first",
                                "LoopMind installs the update only while the transport is stopped and nothing is recording.");
            return;
        case InstallGate::AskToSave:
        {
            auto token = alive;
            ui.askToSave ([this, token, readyBadge] (UpdateUi::SaveChoice choice)
            {
                if (! token->load() || currentPhase != Phase::Ready)
                    return;
                if (choice == UpdateUi::SaveChoice::Cancel)
                {
                    setBadge (readyBadge);
                    return;
                }
                if (choice == UpdateUi::SaveChoice::DontSave)
                {
                    finishInstall();
                    return;
                }
                if (! host.saveProject)
                {
                    setBadge (readyBadge);
                    return;
                }
                host.saveProject ([this, token, readyBadge] (bool saved)
                {
                    if (! token->load() || currentPhase != Phase::Ready)
                        return;
                    const auto now = host.session ? host.session() : SessionState {};
                    if (saved && installGate (now) != InstallGate::Blocked)
                        finishInstall();
                    else
                        setBadge (readyBadge);
                });
            });
            return;
        }
        case InstallGate::Go:
            finishInstall();
            return;
    }
}

void UpdateController::finishInstall()
{
    // the file sat on disk since the download: check it once more right before it runs
    if (const auto error = service->verify (readyFile, available); error.isNotEmpty())
    {
        currentPhase = Phase::Idle;
        setBadge ({});
        readyFile.deleteFile();
        ui.showMessage ("LoopMind could not install the update", error);
        return;
    }
    if (const auto error = installer->launch(); error.isNotEmpty())
    {
        ui.showMessage ("LoopMind could not install the update", error);
        return;
    }
    currentPhase = Phase::Installing;
    setBadge ({});
    if (host.quit)
        host.quit();
}
} // namespace lm::update
