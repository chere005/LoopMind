#pragma once

// The app's end of the updater: JUCE dialogs (async, never blocking audio), the small "update"
// badge, and the glue MainComponent needs (four calls: start, tick, checkNow, badge()).

#include "Updater.h"
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm::update
{
class AppUpdates final : private UpdateUi
{
public:
    struct Hooks
    {
        std::function<SessionState()> session;
        std::function<void (std::function<void (bool saved)>)> saveProject;
        std::function<juce::String()> skippedVersion;
        std::function<void (const juce::String&)> setSkippedVersion;
        std::function<bool()> automaticChecks;
    };

    AppUpdates (juce::Component& owner, Hooks hooks);
    ~AppUpdates() override;

    void start();
    void tick();
    void checkNow();
    /** The badge: hidden until there is something to say; the owner adds and positions it. */
    juce::TextButton& badge() noexcept { return badgeButton; }
    std::function<void()> onBadgeChanged;

private:
    void offerUpdate (const FeedEntry&, const juce::String&, std::function<void (OfferChoice)>) override;
    void offerRestart (const juce::String&, std::function<void (bool)>) override;
    void askToSave (std::function<void (SaveChoice)>) override;
    void showMessage (const juce::String&, const juce::String&) override;
    void setBadge (const juce::String&) override;

    juce::Component& owner;
    juce::TextButton badgeButton;
    std::unique_ptr<UpdateController> controller;
};
} // namespace lm::update
