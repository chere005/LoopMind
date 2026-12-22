#include "AppUpdates.h"
#include "../ui/LoopMindLookAndFeel.h"

namespace lm::update
{
namespace
{
juce::MessageBoxOptions box (juce::Component& owner, const juce::String& title, const juce::String& message)
{
    return juce::MessageBoxOptions()
        .withIconType (juce::MessageBoxIconType::InfoIcon)
        .withTitle (title)
        .withMessage (message)
        .withAssociatedComponent (&owner);
}

juce::String shortNotes (const juce::String& notes)
{
    const auto trimmed = notes.trim();
    if (trimmed.isEmpty())
        return {};
    return "\n\n" + (trimmed.length() > 700 ? trimmed.substring (0, 700) + "..." : trimmed);
}
} // namespace

AppUpdates::AppUpdates (juce::Component& o, Hooks hooks) : owner (o)
{
    badgeButton.setColour (juce::TextButton::buttonColourId, Palette::accent.withAlpha (0.22f));
    badgeButton.setColour (juce::TextButton::textColourOffId, Palette::text);
    badgeButton.setTooltip ("LoopMind update");
    badgeButton.setVisible (false);
    badgeButton.onClick = [this] { if (controller != nullptr) controller->badgeClicked(); };

    auto service = std::make_shared<UpdateService> (UpdateService::appOptions (JUCE_APPLICATION_VERSION_STRING));
    std::shared_ptr<PlatformInstaller> installer = makePlatformInstaller (*service);
    const bool testFeed = service->usesTestFeed();

    UpdateHost host;
    host.session = std::move (hooks.session);
    host.saveProject = std::move (hooks.saveProject);
    host.skippedVersion = std::move (hooks.skippedVersion);
    host.setSkippedVersion = std::move (hooks.setSkippedVersion);
    host.automaticChecks = std::move (hooks.automaticChecks);
    host.eligibility = [testFeed] { return currentEligibility (testFeed); };
    host.quit = [] { juce::JUCEApplicationBase::quit(); };   // shutdown closes the audio device and saves settings
    controller = std::make_unique<UpdateController> (std::move (service), std::move (installer),
                                                    static_cast<UpdateUi&> (*this), std::move (host));
}

AppUpdates::~AppUpdates()
{
    controller.reset();
}

void AppUpdates::start()
{
    controller->start (juce::Time::currentTimeMillis());
}

void AppUpdates::tick()
{
    // The clock, not a counter: counters stop while the computer sleeps.
    controller->tick (juce::Time::currentTimeMillis());
}

void AppUpdates::checkNow()
{
    controller->checkNow();
}

void AppUpdates::offerUpdate (const FeedEntry& entry, const juce::String& running, std::function<void (OfferChoice)> done)
{
    const auto options = box (owner, "LoopMind " + entry.version + " is available",
                              "You have " + running + ". Download the update now? It installs only when you choose "
                              "\"Restart to update\", never while you play or record." + shortNotes (entry.notes))
                             .withButton ("Download")
                             .withButton ("Skip this version")
                             .withButton ("Later");
    juce::AlertWindow::showAsync (options, [done = std::move (done)] (int result)
    {
        done (result == 1 ? OfferChoice::Download : result == 2 ? OfferChoice::Skip : OfferChoice::Later);
    });
}

void AppUpdates::offerRestart (const juce::String& version, std::function<void (bool)> done)
{
    const auto options = box (owner, "LoopMind " + version + " is ready",
                              "Restart to finish updating. LoopMind closes the audio device, installs the update and "
                              "opens again. Choose Later to keep playing; the update waits behind the badge.")
                             .withButton ("Restart to update")
                             .withButton ("Later");
    juce::AlertWindow::showAsync (options, [done = std::move (done)] (int result) { done (result == 1); });
}

void AppUpdates::askToSave (std::function<void (SaveChoice)> done)
{
    const auto options = box (owner, "Save the project first?",
                              "The session has changes that are not saved. LoopMind restarts to install the update.")
                             .withIconType (juce::MessageBoxIconType::QuestionIcon)
                             .withButton ("Save")
                             .withButton ("Don't save")
                             .withButton ("Cancel");
    juce::AlertWindow::showAsync (options, [done = std::move (done)] (int result)
    {
        done (result == 1 ? SaveChoice::Save : result == 2 ? SaveChoice::DontSave : SaveChoice::Cancel);
    });
}

void AppUpdates::showMessage (const juce::String& title, const juce::String& text)
{
    juce::AlertWindow::showAsync (box (owner, title, text).withButton ("OK"), nullptr);
}

void AppUpdates::setBadge (const juce::String& text)
{
    badgeButton.setButtonText (text);
    badgeButton.setVisible (text.isNotEmpty());
    if (text.isNotEmpty())
        badgeButton.toFront (false);
    if (onBadgeChanged)
        onBadgeChanged();
}
} // namespace lm::update
