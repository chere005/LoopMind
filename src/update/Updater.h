#pragma once

// LoopMind's updater: the network side (UpdateService), the platform side (PlatformInstaller) and
// the conversation with the user (UpdateController). None of it touches JUCE's GUI: the app supplies
// an UpdateUi (UpdateUi.h) and an UpdateHost; the tests supply fakes and a loopback feed.
//
//   check    ~20 s after launch, then every 12 h (if automatic checks are on), or "Check for updates..."
//   offer    one prompt per version per launch; a badge instead of a dialog while playing/recording;
//            "Skip this version" is remembered
//   download only after "Download"; size, SHA-512 and the Ed25519 signature (bound to the version)
//            must match, and the version must be newer than the running one
//   install  only after "Restart to update", never while playing or recording, the project saved
//            (or explicitly not) first; Windows runs the per-user installer silently, macOS swaps
//            the verified .app with a helper; both relaunch LoopMind

#include "UpdateCore.h"
#include <juce_events/juce_events.h>
#include <atomic>
#include <functional>
#include <memory>

namespace lm::update
{
/** The public key every installed copy trusts (UpdateKey.h). */
PublicKey trustedPublicKey();

struct CheckOutcome
{
    enum class Kind { UpToDate, Available, NoInfo, Error };
    Kind kind = Kind::NoInfo;
    FeedEntry entry;
    juce::String message;
};

class UpdateService
{
public:
    struct Options
    {
        juce::String feedUrl = kFeedUrl;
        bool allowLoopback = false;       // true only with a loopback feed (tests / rehearsal)
        juce::String platformKey = currentPlatformKey();
        juce::String runningVersion;
        PublicKey publicKey;
        juce::File downloadFolder;
        int timeoutMs = 20000;
    };

    /** The app's options: the fixed feed, unless LOOPMIND_UPDATE_FEED names a loopback feed. */
    static Options appOptions (const juce::String& runningVersion);
    static juce::File defaultDownloadFolder();

    explicit UpdateService (Options);

    const Options& options() const noexcept { return opts; }
    bool usesTestFeed() const noexcept { return opts.allowLoopback; }

    /** Blocking: fetches and judges the feed. */
    CheckOutcome check() const;

    struct Download
    {
        bool ok = false;
        juce::String error;
        juce::File file;
    };
    /** Blocking: downloads the entry's asset into the download folder and verifies it.
        `progress` (0..1) returns false to cancel. */
    Download download (const FeedEntry& entry, const std::function<bool (double)>& progress = {}) const;

    /** "" when `file` is exactly the entry's asset: size, SHA-512, signature (with the version
        in its trusted comment) and a version newer than the running one. */
    juce::String verify (const juce::File& file, const FeedEntry& entry) const;

    /** Removes leftovers of earlier downloads (keeps `keep`). */
    void cleanDownloadFolder (const juce::File& keep = {}) const;

private:
    Options opts;
};

//==============================================================================
class PlatformInstaller
{
public:
    virtual ~PlatformInstaller() = default;
    /** After the download verified: get ready to install (macOS unpacks and checks the app).
        Runs on a background thread. Returns "" or the reason it cannot install. */
    virtual juce::String prepare (const juce::File& download, const FeedEntry& entry) = 0;
    /** Starts whatever finishes the update after LoopMind quits. Returns "" or an error. */
    virtual juce::String launch() = 0;
};

/** Runs "<installer> /S /UPDATE /RELAUNCH": the NSIS installer waits for LoopMind to quit, installs
    over %LOCALAPPDATA%\Programs\LoopMind and starts the new copy. */
class WindowsInstaller final : public PlatformInstaller
{
public:
    using Launcher = std::function<bool (const juce::File& exe, const juce::StringArray& args)>;
    explicit WindowsInstaller (Launcher launcher = {});
    juce::String prepare (const juce::File& download, const FeedEntry& entry) override;
    juce::String launch() override;
    static juce::StringArray installerArguments();

private:
    Launcher launcher;
    juce::File installer;
};

/** macOS: unzip with ditto, verify the app (MacUpdate.cpp), then a helper swaps it after quit. */
class MacInstaller final : public PlatformInstaller
{
public:
    MacInstaller (juce::String runningVersion, bool requireNotarized);
    juce::String prepare (const juce::File& download, const FeedEntry& entry) override;
    juce::String launch() override;

private:
    juce::String runningVersion;
    bool requireNotarized;
    juce::File stagedApp;
};

/** The installer for this platform (Windows / macOS; Linux gets one that refuses). */
std::unique_ptr<PlatformInstaller> makePlatformInstaller (const UpdateService& service);
/** Whether this running copy may replace itself. */
Eligibility currentEligibility (bool feedOverride);

//==============================================================================
class UpdateUi
{
public:
    enum class OfferChoice { Download, Later, Skip };
    enum class SaveChoice { Save, DontSave, Cancel };

    virtual ~UpdateUi() = default;
    virtual void offerUpdate (const FeedEntry& entry, const juce::String& runningVersion,
                              std::function<void (OfferChoice)> done) = 0;
    virtual void offerRestart (const juce::String& version, std::function<void (bool restartNow)> done) = 0;
    virtual void askToSave (std::function<void (SaveChoice)> done) = 0;
    virtual void showMessage (const juce::String& title, const juce::String& text) = 0;
    /** The small unobtrusive badge; "" hides it. */
    virtual void setBadge (const juce::String& text) = 0;
};

struct UpdateHost
{
    std::function<SessionState()> session;
    /** Save the project (Save As when it has no folder yet); calls back with true once saved. */
    std::function<void (std::function<void (bool saved)>)> saveProject;
    /** Quit cleanly: audio device closed, settings saved. */
    std::function<void()> quit;
    std::function<juce::String()> skippedVersion;
    std::function<void (const juce::String&)> setSkippedVersion;
    std::function<bool()> automaticChecks;
    std::function<Eligibility()> eligibility;
    /** Where blocking work runs; default: the controller's own worker thread. */
    std::function<void (std::function<void()>)> background;
    /** Back to the message thread; default: MessageManager::callAsync. */
    std::function<void (std::function<void()>)> toMessageThread;
};

class UpdateController
{
public:
    enum class Phase { Idle, Checking, Downloading, Ready, Installing };

    UpdateController (std::shared_ptr<UpdateService> service, std::shared_ptr<PlatformInstaller> installer,
                      UpdateUi& ui, UpdateHost host);
    ~UpdateController();

    /** Call once the app is up; the first automatic check is kFirstCheckMs later. */
    void start (juce::int64 nowMs);
    /** Call from a UI timer. */
    void tick (juce::int64 nowMs);
    /** "Check for updates..." */
    void checkNow();
    void badgeClicked();

    Phase phase() const noexcept { return currentPhase; }
    const FeedEntry& availableUpdate() const noexcept { return available; }
    juce::String badgeText() const { return badge; }

private:
    void check (bool manual);
    void handleCheck (const CheckOutcome& outcome, bool manual);
    void showOffer();
    void startDownload();
    void downloadFinished (const UpdateService::Download& result, const juce::String& prepareError);
    void offerRestart (bool fromUser);
    void install();
    void finishInstall();
    void setBadge (const juce::String& text);
    void runInBackground (std::function<void()> work);

    struct Poster
    {
        std::function<void (std::function<void()>)> post;
        std::shared_ptr<std::atomic<bool>> token;
        void operator() (std::function<void()> work) const;
    };

    std::shared_ptr<UpdateService> service;
    std::shared_ptr<PlatformInstaller> installer;
    UpdateUi& ui;
    UpdateHost host;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>> (true);
    std::unique_ptr<juce::ThreadPool> pool;

    Phase currentPhase = Phase::Idle;
    FeedEntry available;
    juce::File readyFile;
    juce::StringArray promptedThisLaunch;
    juce::String badge, pendingError;
    juce::int64 nextCheckMs = -1;

    JUCE_DECLARE_NON_COPYABLE (UpdateController)
};
} // namespace lm::update
