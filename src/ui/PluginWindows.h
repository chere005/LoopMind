#pragma once

#include "MixerPanel.h"
#include "../model/BoardController.h"
#include "../plugins/PluginRack.h"
#include "../plugins/PluginScanner.h"

#include <juce_audio_processors/juce_audio_processors.h>
#include <juce_gui_basics/juce_gui_basics.h>

namespace lm
{
/** The plugin formats (VST3; AU on macOS), the scanned catalog and the background scanner.
    MainComponent declares it before the engine so it outlives every plugin instance the
    engine still holds while shutting down. */
struct PluginLibrary
{
    explicit PluginLibrary (juce::File catalogFile = PluginCatalog::defaultFile());
    ~PluginLibrary();
    juce::StringArray formatNames() const;

    juce::AudioPluginFormatManager formats;
    PluginCatalog catalog;
    std::unique_ptr<PluginScanner> scanner;
};

/** The app side of plugin hosting: owns the PluginRack, installs its project / preset /
    instrument hooks, the mixer's plugin section, the "Plugins..." manager window and the
    plugin editor windows, and reports faults and overloads (onMessage). */
class PluginHost : private juce::Timer
{
public:
    PluginHost (Engine&, ProjectInfo&, PluginLibrary&, BoardController&);
    ~PluginHost() override;

    PluginRack& getRack() noexcept { return rack; }
    PluginLibrary& getLibrary() noexcept { return library; }

    void showManager();
    void openEditor (MixerStripKind, int index, int slot);
    void openInstrumentEditor (int track);
    /** Bumped on every rack change (the mixer's plugin section re-reads the slots). */
    uint32_t getVersion() const noexcept { return version; }

    std::function<void (const juce::String&)> onMessage;   // status bar
    std::function<void()> onEdited;                         // the project changed

private:
    class EditorWindow;
    void timerCallback() override;
    void closeStaleEditors();
    void closeEditor (EditorWindow*);
    void bump();

    Engine& engine;
    ProjectInfo& project;
    PluginLibrary& library;
    BoardController& board;
    PluginRack rack;
    std::vector<std::unique_ptr<EditorWindow>> editors;
    juce::Component::SafePointer<juce::DialogWindow> managerWindow;
    juce::Array<juce::PluginDescription> instrumentChoices;   // InstrumentUi menu order
    uint32_t version = 1;
    int ticks = 0;
};
} // namespace lm
