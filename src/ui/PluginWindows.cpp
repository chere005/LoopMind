#include "PluginWindows.h"
#include "InstrumentPanel.h"
#include "LoopMindLookAndFeel.h"
#include "../model/InstrumentTracks.h"

#include <map>

namespace lm
{
namespace
{
constexpr auto quiet = juce::dontSendNotification;

juce::String ellipsis (const char* text) { return juce::String::fromUTF8 (text) + juce::String::fromUTF8 ("\xe2\x80\xa6"); }

void styleLabel (juce::Label& label, juce::Colour colour = Palette::textDim, float size = 13.0f)
{
    label.setColour (juce::Label::textColourId, colour);
    label.setFont (juce::FontOptions (size));
    label.setMinimumHorizontalScale (0.8f);
}

/** A list box over a function: rows are plain text lines. */
struct TextListModel final : juce::ListBoxModel
{
    std::function<int()> count;
    std::function<juce::String (int)> text;
    std::function<juce::Colour (int)> colour;

    int getNumRows() override { return count ? count() : 0; }
    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        if (selected)
            g.fillAll (Palette::accent.withAlpha (0.25f));
        g.setColour (colour ? colour (row) : Palette::text);
        g.setFont (juce::FontOptions (13.0f));
        g.drawFittedText (text ? text (row) : juce::String(), 8, 0, width - 12, height, juce::Justification::centredLeft, 1);
    }
};

juce::String switchLabel (int code)
{
    const auto bank = Engine::kFirstEffectsBank + code / 4;
    const auto slot = code % 4;
    return "FX bank " + juce::String (code / 4 + 1) + " switch " + juce::String::charToString ((juce::juce_wchar) ('A' + slot))
         + " (instead of " + BoardController::effectName (bank, slot) + ")";
}

//==============================================================================
/** The "Plugins..." window: formats, scan status and Rescan, the found plugins, the user's
    folders and the blacklist with Retry. */
class PluginManagerPanel final : public juce::Component, private juce::Timer
{
public:
    explicit PluginManagerPanel (PluginLibrary& lib) : library (lib)
    {
        styleLabel (title, Palette::text, 18.0f);
        title.setText ("Plugins", quiet);
        styleLabel (formats);
        formats.setText ("Formats: " + library.formatNames().joinIntoString (", ")
                         + ". Each new or changed plugin is checked in a separate process, so one that crashes"
                           " or hangs is blacklisted instead of taking LoopMind down.", quiet);
        styleLabel (status, Palette::text);
        for (auto* l : { &pluginsHeading, &foldersHeading, &blacklistHeading })
            styleLabel (*l, Palette::textQuiet, 12.0f);
        pluginsHeading.setText ("FOUND", quiet);
        foldersHeading.setText ("EXTRA FOLDERS (the standard VST3 folders are always searched)", quiet);
        blacklistHeading.setText ("BLACKLISTED (crashed or hung while loading)", quiet);

        pluginModel.count = [this] { return types.size(); };
        pluginModel.text = [this] (int row)
        {
            const auto& d = types.getReference (row);
            return d.name + "   " + d.manufacturerName + "   " + d.pluginFormatName + "   "
                 + (d.isInstrument ? "Instrument" : "Effect");
        };
        folderModel.count = [this] { return folders.size(); };
        folderModel.text = [this] (int row) { return folders[row]; };
        blacklistModel.count = [this] { return blocked.size(); };
        blacklistModel.text = [this] (int row)
        {
            const auto& b = blocked.getReference (row);
            return juce::File::isAbsolutePath (b.file) ? juce::File (b.file).getFileName() + "   " + b.reason : b.file + "   " + b.reason;
        };
        blacklistModel.colour = [] (int) { return Palette::overdubbing; };
        for (auto* list : { &pluginList, &folderList, &blacklistList })
        {
            list->setColour (juce::ListBox::backgroundColourId, Palette::panelLight);
            list->setRowHeight (24);
        }
        pluginList.setModel (&pluginModel);
        folderList.setModel (&folderModel);
        blacklistList.setModel (&blacklistModel);

        rescan.onClick = [this]
        {
            if (library.scanner != nullptr)
                library.scanner->start (true);
            refresh();
        };
        addFolder.onClick = [this] { chooseFolder(); };
        removeFolder.onClick = [this]
        {
            const auto row = folderList.getSelectedRow();
            if (row < 0) return;
            auto list = library.catalog.getUserFolders();
            list.remove (row);
            library.catalog.setUserFolders (list);
            library.catalog.save();
            startScan();
        };
        retry.onClick = [this]
        {
            const auto row = blacklistList.getSelectedRow();
            if (row < 0 || row >= blocked.size()) return;
            library.catalog.unblacklist (blocked.getReference (row).file);
            library.catalog.save();
            startScan();
        };
        rescan.setTooltip ("Check every plugin again (new, changed and already known)");
        retry.setTooltip ("Take the selected plugin off the blacklist and check it again");

        for (juce::Component* c : std::initializer_list<juce::Component*> {
                 &title, &formats, &status, &rescan, &pluginsHeading, &pluginList, &foldersHeading, &folderList,
                 &addFolder, &removeFolder, &blacklistHeading, &blacklistList, &retry })
            addAndMakeVisible (c);
        refresh();
        startTimerHz (4);
        setSize (720, 640);
    }

    void paint (juce::Graphics& g) override { g.fillAll (Palette::panel); }

    void resized() override
    {
        auto area = getLocalBounds().reduced (16, 12);
        auto top = area.removeFromTop (30);
        rescan.setBounds (top.removeFromRight (110).reduced (0, 2));
        title.setBounds (top);
        formats.setBounds (area.removeFromTop (40));
        status.setBounds (area.removeFromTop (24));
        area.removeFromTop (6);
        pluginsHeading.setBounds (area.removeFromTop (20));
        pluginList.setBounds (area.removeFromTop (std::max (120, area.getHeight() - 300)));
        area.removeFromTop (8);
        auto folderHead = area.removeFromTop (24);
        removeFolder.setBounds (folderHead.removeFromRight (90).reduced (0, 1));
        addFolder.setBounds (folderHead.removeFromRight (110).reduced (2, 1));
        foldersHeading.setBounds (folderHead);
        folderList.setBounds (area.removeFromTop (86));
        area.removeFromTop (8);
        auto blackHead = area.removeFromTop (24);
        retry.setBounds (blackHead.removeFromRight (90).reduced (0, 1));
        blacklistHeading.setBounds (blackHead);
        blacklistList.setBounds (area);
    }

    void refresh()
    {
        types = library.catalog.getTypes();
        std::sort (types.begin(), types.end(), [] (const juce::PluginDescription& a, const juce::PluginDescription& b)
                   { return a.name.compareIgnoreCase (b.name) < 0; });
        folders = library.catalog.getUserFolders();
        blocked = library.catalog.getBlacklist();
        const bool scanning = library.scanner != nullptr && library.scanner->isScanning();
        auto text = library.scanner != nullptr ? library.scanner->getStatus() : juce::String();
        if (text.isEmpty())
            text = juce::String (types.size()) + (types.size() == 1 ? " plugin" : " plugins");
        status.setText (scanning ? text : "Ready: " + text, quiet);
        rescan.setEnabled (! scanning);
        pluginList.updateContent();
        folderList.updateContent();
        blacklistList.updateContent();
        repaint();
    }

private:
    void timerCallback() override
    {
        const bool scanning = library.scanner != nullptr && library.scanner->isScanning();
        if (scanning || wasScanning)
            refresh();
        wasScanning = scanning;
    }

    void startScan()
    {
        if (library.scanner != nullptr)
            library.scanner->start (false);
        refresh();
    }

    void chooseFolder()
    {
        chooser = std::make_unique<juce::FileChooser> ("Add a plugin folder", juce::File(), "*", true);
        const juce::Component::SafePointer<PluginManagerPanel> safe (this);
        chooser->launchAsync (juce::FileBrowserComponent::openMode | juce::FileBrowserComponent::canSelectDirectories,
                              [safe] (const juce::FileChooser& fc)
        {
            if (safe == nullptr || fc.getResult() == juce::File())
                return;
            auto list = safe->library.catalog.getUserFolders();
            list.addIfNotAlreadyThere (fc.getResult().getFullPathName());
            safe->library.catalog.setUserFolders (list);
            safe->library.catalog.save();
            safe->startScan();
        });
    }

    PluginLibrary& library;
    juce::Label title, formats, status, pluginsHeading, foldersHeading, blacklistHeading;
    juce::TextButton rescan { "Rescan all" }, addFolder { ellipsis ("Add folder") }, removeFolder { "Remove" },
                     retry { "Retry" };
    TextListModel pluginModel, folderModel, blacklistModel;
    juce::ListBox pluginList, folderList, blacklistList;
    juce::Array<juce::PluginDescription> types;
    juce::StringArray folders;
    juce::Array<PluginCatalog::Blocked> blocked;
    std::unique_ptr<juce::FileChooser> chooser;
    bool wasScanning = true;
};

//==============================================================================
/** The selected strip's plugin slots in the mixer's effects panel: Add plugin, and per
    slot On/Off, Edit, Remove, its insert point (tracks), its FBV switch (tracks), latency
    and status. */
class PluginStripPanel final : public PluginStripView, private juce::Timer
{
public:
    PluginStripPanel (PluginHost& h) : host (h)
    {
        styleLabel (heading, Palette::text, 14.0f);
        heading.setText ("Plugins", quiet);
        styleLabel (empty, Palette::textQuiet, 12.0f);
        add.onClick = [this] { showAddMenu(); };
        add.setTooltip ("Insert one of your VST3 / AU effects (up to 4 per strip)");
        manage.onClick = [this] { host.showManager(); };
        for (juce::Component* c : std::initializer_list<juce::Component*> { &heading, &add, &manage, &empty })
            addAndMakeVisible (c);
        for (int i = 0; i < PluginRack::kMaxSlots; ++i)
        {
            rows.push_back (std::make_unique<Row> (*this, i));
            addChildComponent (*rows.back());
        }
        startTimerHz (4);
    }

    void showStrip (MixerStripKind k, int i) override
    {
        kind = k;
        index = i;
        refresh();
    }

    int preferredHeight() const override
    {
        const auto count = host.getRack().slotCount (kind, index);
        return 30 + (count == 0 ? 22 : count * Row::height (kind == MixerStripKind::Track));
    }

    void resized() override
    {
        auto area = getLocalBounds();
        auto top = area.removeFromTop (30);
        manage.setBounds (top.removeFromRight (82).reduced (0, 3));
        top.removeFromRight (4);
        add.setBounds (top.removeFromRight (108).reduced (0, 3));
        heading.setBounds (top);
        empty.setBounds (area.removeFromTop (22));
        for (auto& row : rows)
            if (row->isVisible())
                row->setBounds (area.removeFromTop (Row::height (kind == MixerStripKind::Track)));
    }

    void paint (juce::Graphics& g) override
    {
        g.setColour (Palette::line);
        g.drawHorizontalLine (getHeight() - 1, 0.0f, (float) getWidth());
    }

private:
    class Row final : public juce::Component
    {
    public:
        static int height (bool track) { return track ? 84 : 58; }

        Row (PluginStripPanel& p, int s) : panel (p), slot (s)
        {
            styleLabel (name, Palette::text, 13.0f);
            styleLabel (info, Palette::textQuiet, 12.0f);
            on.setClickingTogglesState (true);
            on.onClick = [this] { rack().setBypassed (panel.kind, panel.index, slot, ! on.getToggleState()); panel.changed(); };
            on.setTooltip ("Switch the plugin on or off (bypass keeps its latency, so loops stay in time)");
            edit.onClick = [this] { panel.host.openEditor (panel.kind, panel.index, slot); };
            remove.onClick = [this]
            {
                rack().removePlugin (panel.kind, panel.index, slot);
                panel.changed();
            };
            for (int ip = 0; ip < kInsertPointCount; ++ip)
                point.addItem (PluginRack::pointName ((InsertPoint) ip), ip + 1);
            point.onChange = [this]
            {
                rack().setInsertPoint (panel.kind, panel.index, slot, (InsertPoint) (point.getSelectedId() - 1));
                panel.changed();
            };
            point.setTooltip ("Where the plugin sits in the track's fixed chain");
            boardSwitch.addItem ("No FBV switch", 1);
            for (int code = 0; code < Engine::kNumEffectsBanks * 4; ++code)
                boardSwitch.addItem (switchLabel (code), 10 + code);
            boardSwitch.onChange = [this]
            {
                const auto id = boardSwitch.getSelectedId();
                rack().setBoardSwitch (panel.index, slot, id >= 10 ? id - 10 : -1);
                panel.changed();
            };
            boardSwitch.setTooltip ("An FBV effects-bank switch that turns this plugin on and off on the live track");
            for (juce::Component* c : std::initializer_list<juce::Component*> { &name, &on, &edit, &remove, &point, &boardSwitch, &info })
                addAndMakeVisible (c);
        }

        void update()
        {
            const auto view = rack().slot (panel.kind, panel.index, slot);
            const auto track = panel.kind == MixerStripKind::Track;
            name.setText (view.missing ? "Missing: " + view.name : view.name, quiet);
            name.setColour (juce::Label::textColourId, view.missing ? Palette::recording : Palette::text);
            on.setToggleState (! view.bypassed && ! view.faulted, quiet);
            on.setButtonText (on.getToggleState() ? "On" : "Off");
            edit.setEnabled (! view.missing);
            point.setVisible (track);
            boardSwitch.setVisible (track);
            point.setSelectedId ((int) view.point + 1, quiet);
            boardSwitch.setSelectedId (view.boardSwitch >= 0 ? 10 + view.boardSwitch : 1, quiet);
            juce::String text = view.format;
            if (view.latency > 0)
            {
                const auto rate = std::max (1.0, panel.host.getRack().slotCount (panel.kind, panel.index) > 0 ? sampleRate() : 48000.0);
                text << "   latency " << view.latency << " samples (" << juce::String (1000.0 * view.latency / rate, 1)
                     << " ms, compensated)";
            }
            if (view.load > 0.05f)
                text << "   load " << juce::roundToInt (view.load * 100.0f) << "%";
            if (view.status.isNotEmpty())
                text = view.status + "   " + text;
            info.setText (text, quiet);
            info.setColour (juce::Label::textColourId, view.status.isNotEmpty() ? Palette::overdubbing : Palette::textQuiet);
        }

        void resized() override
        {
            auto area = getLocalBounds().reduced (0, 3);
            auto top = area.removeFromTop (26);
            remove.setBounds (top.removeFromRight (70).reduced (1, 1));
            edit.setBounds (top.removeFromRight (56).reduced (1, 1));
            on.setBounds (top.removeFromRight (48).reduced (1, 1));
            name.setBounds (top);
            if (point.isVisible())
            {
                auto mid = area.removeFromTop (26);
                point.setBounds (mid.removeFromLeft (mid.getWidth() / 2).reduced (1, 1));
                boardSwitch.setBounds (mid.reduced (1, 1));
            }
            info.setBounds (area);
        }

        void paint (juce::Graphics& g) override
        {
            g.setColour (Palette::panelLight);
            g.fillRoundedRectangle (getLocalBounds().toFloat().reduced (0.0f, 1.5f), 4.0f);
        }

    private:
        PluginRack& rack() { return panel.host.getRack(); }
        double sampleRate() const { return panel.sampleRate(); }

        PluginStripPanel& panel;
        const int slot;
        juce::Label name, info;
        juce::TextButton on { "On" }, edit { "Edit" }, remove { "Remove" };
        juce::ComboBox point, boardSwitch;
    };

    double sampleRate() const { return rateSource ? rateSource() : 48000.0; }

    void refresh()
    {
        const auto count = host.getRack().slotCount (kind, index);
        empty.setText (kind == MixerStripKind::Track
                           ? "No plugins. They go before the amp, after the cab or at the end of the chain."
                           : "No plugins.", quiet);
        empty.setVisible (count == 0);
        add.setEnabled (count < PluginRack::kMaxSlots);
        for (int i = 0; i < (int) rows.size(); ++i)
        {
            rows[(size_t) i]->setVisible (i < count);
            if (i < count)
                rows[(size_t) i]->update();
        }
        shownVersion = host.getVersion();
        const auto height = preferredHeight();
        if (height != getHeight() && onHeightChanged)
            onHeightChanged();
        resized();
    }

    void changed()
    {
        refresh();
        if (host.onEdited) host.onEdited();
    }

    void timerCallback() override
    {
        if (! isShowing())
            return;
        if (shownVersion != host.getVersion())
            refresh();
        else
            for (int i = 0; i < host.getRack().slotCount (kind, index); ++i)
                rows[(size_t) i]->update();
    }

    void showAddMenu()
    {
        auto effects = host.getLibrary().catalog.getEffects();
        std::sort (effects.begin(), effects.end(), [] (const juce::PluginDescription& a, const juce::PluginDescription& b)
                   {
                       const auto m = a.manufacturerName.compareIgnoreCase (b.manufacturerName);
                       return m != 0 ? m < 0 : a.name.compareIgnoreCase (b.name) < 0;
                   });
        juce::PopupMenu menu;
        std::map<juce::String, juce::PopupMenu> byMaker;
        for (int i = 0; i < effects.size(); ++i)
        {
            const auto& d = effects.getReference (i);
            byMaker[d.manufacturerName.isEmpty() ? juce::String ("Other") : d.manufacturerName]
                .addItem (i + 1, d.name + (host.getLibrary().formatNames().size() > 1 ? "  (" + d.pluginFormatName + ")" : juce::String()));
        }
        for (auto& [maker, sub] : byMaker)
            menu.addSubMenu (maker, sub);
        if (effects.isEmpty())
            menu.addItem (-1, "No effect plugins found yet", false);
        menu.addSeparator();
        menu.addItem (9000, ellipsis ("Plugins"));

        const juce::Component::SafePointer<PluginStripPanel> safe (this);
        menu.showMenuAsync (juce::PopupMenu::Options().withTargetComponent (&add), [safe, effects] (int result)
        {
            if (safe == nullptr || result == 0)
                return;
            if (result == 9000)
                return safe->host.showManager();
            if (result < 1 || result > effects.size())
                return;
            juce::String error;
            if (! safe->host.getRack().addPlugin (safe->kind, safe->index, effects.getReference (result - 1), InsertPoint::End, error))
            {
                if (safe->host.onMessage) safe->host.onMessage (error);
                return;
            }
            safe->changed();
        });
    }

    PluginHost& host;
    MixerStripKind kind = MixerStripKind::Track;
    int index = 0;
    juce::Label heading, empty;
    juce::TextButton add { ellipsis ("Add plugin") }, manage { ellipsis ("Plugins") };
    std::vector<std::unique_ptr<Row>> rows;
    uint32_t shownVersion = 0;

public:
    std::function<double()> rateSource;
};
} // namespace

//==============================================================================
/** A plugin's own editor (or a generic one) in its own window. It keeps the instance alive
    while open; closing it hands the live state to the loop-playback instance. */
class PluginHost::EditorWindow final : public juce::DocumentWindow
{
public:
    EditorWindow (PluginHost& h, std::shared_ptr<HostedPlugin> p, MixerStripKind k, int i, int s, const juce::String& title)
        : juce::DocumentWindow (title, Palette::background, juce::DocumentWindow::closeButton),
          host (h), plugin (std::move (p)), kind (k), index (i), slot (s)
    {
        auto* instance = plugin->instance();
        juce::AudioProcessorEditor* editor = instance->hasEditor() ? instance->createEditorAndMakeActive() : nullptr;
        if (editor == nullptr)
            editor = new juce::GenericAudioProcessorEditor (*instance);
        setUsingNativeTitleBar (true);
        setContentOwned (editor, true);
        setResizable (editor->isResizable(), false);
        centreWithSize (getWidth(), getHeight());
        setVisible (true);
    }

    ~EditorWindow() override
    {
        clearContentComponent();   // the editor goes before the plugin it shows
    }

    void closeButtonPressed() override
    {
        juce::MessageManager::callAsync ([&h = host, self = this] { h.closeEditor (self); });
    }

    bool shows (MixerStripKind k, int i, int s) const noexcept { return kind == k && index == i && slot == s; }
    const std::shared_ptr<HostedPlugin>& getPlugin() const noexcept { return plugin; }

    PluginHost& host;
    std::shared_ptr<HostedPlugin> plugin;
    const MixerStripKind kind;   // Master = a plugin instrument (index = track)
    const int index, slot;
};

//==============================================================================
PluginLibrary::PluginLibrary()
{
    juce::addDefaultFormatsToManager (formats);
    catalog.load();
    scanner = std::make_unique<PluginScanner> (formats, catalog, PluginScanner::Options {});
}

PluginLibrary::~PluginLibrary()
{
    scanner.reset();
}

juce::StringArray PluginLibrary::formatNames() const
{
    juce::StringArray names;
    for (auto* f : formats.getFormats())
        names.add (f->getName() == "AudioUnit" ? juce::String ("Audio Unit") : f->getName());
    return names;
}

PluginHost::PluginHost (Engine& e, ProjectInfo& p, PluginLibrary& l, BoardController& b)
    : engine (e), project (p), library (l), board (b), rack (e, l.formats, l.catalog)
{
    rack.installHooks();
    rack.onChanged = [this] { bump(); };

    MixerPluginUi::create = [this]
    {
        auto panel = std::make_unique<PluginStripPanel> (*this);
        panel->rateSource = [this] { return engine.getSampleRate() > 0.0 ? engine.getSampleRate() : 48000.0; };
        return std::unique_ptr<PluginStripView> (std::move (panel));
    };

    InstrumentUi::pluginInstruments = [this]
    {
        instrumentChoices = library.catalog.getInstruments();
        std::sort (instrumentChoices.begin(), instrumentChoices.end(),
                   [] (const juce::PluginDescription& a, const juce::PluginDescription& c)
                   { return a.name.compareIgnoreCase (c.name) < 0; });
        juce::StringArray names;
        for (const auto& d : instrumentChoices)
            names.add (d.name + (d.manufacturerName.isNotEmpty() ? " (" + d.manufacturerName + ")" : juce::String()));
        return names;
    };
    InstrumentUi::choosePlugin = [this] (Engine& eng, ProjectInfo& info, int track, int choice)
    {
        if (choice < 0 || choice >= instrumentChoices.size())
            return false;
        const bool wasAudio = eng.getTrackInstrument (track) == nullptr;
        if (wasAudio)   // an audio track becomes an instrument track: the instrument FX chain first
            InstrumentTracks::setInstrument (eng, info, track, InstrumentPresets::defaultIndex(), nullptr, true);
        juce::String error;
        if (! rack.choosePluginInstrument (track, instrumentChoices.getReference (choice), error))
        {
            if (wasAudio)
                InstrumentTracks::clearInstrument (eng, track);
            if (onMessage) onMessage (error);
            return false;
        }
        if (info.trackNames[(size_t) track].isEmpty() || wasAudio)
            info.trackNames[(size_t) track] = instrumentChoices.getReference (choice).name;
        if (onEdited) onEdited();
        return true;
    };
    InstrumentUi::openPluginEditor = [this] (int track) { openInstrumentEditor (track); };

    board.onPluginSwitched = [this] (const Engine::UiRequest& request)
    {
        const auto view = rack.slot (MixerStripKind::Track, request.track, request.instance);
        if (onMessage)
            onMessage (view.name + (request.bypassed ? " OFF" : " ON") + " on Track " + juce::String (request.track + 1));
        bump();
    };

    library.scanner->onFinished = [this]
    {
        bump();
        if (managerWindow != nullptr)
            if (auto* panel = dynamic_cast<PluginManagerPanel*> (managerWindow->getContentComponent()))
                panel->refresh();
    };
    startTimerHz (10);
}

PluginHost::~PluginHost()
{
    stopTimer();
    library.scanner->onFinished = nullptr;
    board.onPluginSwitched = nullptr;
    MixerPluginUi::create = nullptr;
    InstrumentUi::pluginInstruments = nullptr;
    InstrumentUi::choosePlugin = nullptr;
    InstrumentUi::openPluginEditor = nullptr;
    editors.clear();
    if (managerWindow != nullptr)
        delete managerWindow.getComponent();
}

void PluginHost::bump()
{
    ++version;
    closeStaleEditors();
}

void PluginHost::showManager()
{
    if (managerWindow != nullptr)
    {
        managerWindow->toFront (true);
        return;
    }
    juce::DialogWindow::LaunchOptions options;
    options.content.setOwned (new PluginManagerPanel (library));
    options.dialogTitle = "Plugins";
    options.dialogBackgroundColour = Palette::background;
    options.escapeKeyTriggersCloseButton = true;
    options.useNativeTitleBar = true;
    options.resizable = true;
    managerWindow = options.launchAsync();
}

void PluginHost::openEditor (MixerStripKind kind, int index, int slot)
{
    for (auto& w : editors)
        if (w->shows (kind, index, slot))
        {
            w->toFront (true);
            return;
        }
    auto plugin = rack.editorPlugin (kind, index, slot);
    if (plugin == nullptr)
        return;
    const auto view = rack.slot (kind, index, slot);
    juce::String where = kind == MixerStripKind::Track ? "Track " + juce::String (index + 1)
                       : kind == MixerStripKind::Bus ? "Bus " + juce::String (index + 1)
                                                     : "Output " + juce::String (index * 2 + 1) + "/" + juce::String (index * 2 + 2);
    editors.push_back (std::make_unique<EditorWindow> (*this, plugin, kind, index, slot, view.name + " - " + where));
}

void PluginHost::openInstrumentEditor (int track)
{
    auto* instrument = dynamic_cast<PluginInstrument*> (engine.getTrackInstrument (track));
    if (instrument == nullptr || instrument->isMissing())
        return;
    instrument->hosted()->control().faulted.store (false);   // a silenced instrument plays again
    for (auto& w : editors)
        if (w->kind == MixerStripKind::Master && w->index == track && w->getPlugin() == instrument->hosted())
        {
            w->toFront (true);
            return;
        }
    editors.push_back (std::make_unique<EditorWindow> (*this, instrument->hosted(), MixerStripKind::Master, track, 0,
                                                       instrument->identity().name + " - Track " + juce::String (track + 1)));
}

void PluginHost::closeEditor (EditorWindow* window)
{
    for (auto it = editors.begin(); it != editors.end(); ++it)
        if (it->get() == window)
        {
            if (window->kind != MixerStripKind::Master)
                rack.syncReplay (window->kind, window->index, window->slot);
            editors.erase (it);
            return;
        }
}

void PluginHost::closeStaleEditors()
{
    editors.erase (std::remove_if (editors.begin(), editors.end(), [this] (const std::unique_ptr<EditorWindow>& w)
    {
        if (w->kind == MixerStripKind::Master)
        {
            auto* instrument = dynamic_cast<PluginInstrument*> (engine.getTrackInstrument (w->index));
            return instrument == nullptr || instrument->hosted() != w->getPlugin();
        }
        return rack.editorPlugin (w->kind, w->index, w->slot) != w->getPlugin();
    }), editors.end());
}

void PluginHost::timerCallback()
{
    for (const auto& notice : rack.poll())
        if (onMessage)
            onMessage (notice);
    // an instrument replaced from elsewhere (preset menu, project load) closes its editor
    if (++ticks % 5 == 0)
        closeStaleEditors();
}
} // namespace lm
