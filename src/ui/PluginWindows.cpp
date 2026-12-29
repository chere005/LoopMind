#include "PluginWindows.h"
#include "InstrumentPanel.h"
#include "LoopMindLookAndFeel.h"
#include "../model/InstrumentTracks.h"

namespace lm
{
namespace
{
constexpr auto quiet = juce::dontSendNotification;

juce::String ellipsis (const char* text) { return juce::String::fromUTF8 (text) + juce::String::fromUTF8 ("\xe2\x80\xa6"); }

void styleLabel (juce::Label& label, juce::Colour colour = Palette::textDim, float size = Type::small)
{
    label.setColour (juce::Label::textColourId, colour);
    label.setFont (uiFont (size));
    label.setMinimumHorizontalScale (Type::minimumScale);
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
        g.setFont (uiFont (Type::small));
        drawFitted (g, text ? text (row) : juce::String(), 8, 0, width - 12, height, juce::Justification::centredLeft, 1);
    }
};

//==============================================================================
/** The "Plugins..." window: formats, scan status and Rescan, the found plugins, the user's
    folders and the blacklist with Retry. */
class PluginManagerPanel final : public juce::Component, private juce::Timer
{
public:
    explicit PluginManagerPanel (PluginLibrary& lib) : library (lib)
    {
        styleLabel (title, Palette::text, Type::label);
        title.setText ("Plugins", quiet);
        styleLabel (formats);
        formats.setText ("Formats: " + library.formatNames().joinIntoString (", ")
                         + ". Each new or changed plugin is checked in a separate process, so one that crashes"
                           " or hangs is blacklisted instead of taking LoopMind down.", quiet);
        styleLabel (status, Palette::text);
        for (auto* l : { &pluginsHeading, &foldersHeading, &blacklistHeading })
            styleLabel (*l, Palette::textQuiet, Type::caption);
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
/** The selected strip's inserts and an inline browser for the scanned effects. */
class PluginStripPanel final : public PluginStripView, private juce::Timer, private juce::ListBoxModel
{
public:
    PluginStripPanel (PluginHost& h) : host (h)
    {
        styleLabel (heading, Palette::textDim);
        styleLabel (empty, Palette::textDim);
        empty.setJustificationType (juce::Justification::centred);
        styleLabel (resultCount);
        for (auto* button : { &add, &manage, &insert })
            button->setComponentID ("compact-control");
        add.setColour (juce::TextButton::buttonColourId, Palette::accent.darker (0.42f));
        insert.setColour (juce::TextButton::buttonColourId, Palette::accent.darker (0.42f));
        add.setTitle ("Browse plugins");
        add.onClick = [this] { showBrowser (! browsing); };
        manage.onClick = [this] { host.showManager(); };
        manage.setTooltip ("Scan for plugins, add folders or retry a blocked plugin");
        search.setFont (uiFont (Type::body));
        search.setTitle ("Find an effect");
        search.setJustification (juce::Justification::centredLeft);
        search.setIndents (9, 0);
        search.setColour (juce::TextEditor::backgroundColourId, Palette::background);
        search.setColour (juce::TextEditor::focusedOutlineColourId, Palette::accent);
        search.onTextChange = [this] { if (browsing && search.getText() != query) filterEffects(); };
        results.setTitle ("Effect plugins list");
        results.setColour (juce::ListBox::backgroundColourId, Palette::panelLight);
        results.setRowHeight (resultHeight);
        results.getViewport()->setScrollBarThickness (9);
        results.setModel (this);
        insert.onClick = [this] { insertEffect (results.getSelectedRow()); };
        insert.setTooltip ("Insert the selected effect at the end of the chain");
        for (juce::Component* c : std::initializer_list<juce::Component*> { &heading, &add, &manage, &empty })
            addAndMakeVisible (c);
        for (juce::Component* c : std::initializer_list<juce::Component*> { &search, &results, &resultCount, &insert })
            addChildComponent (c);
        for (int i = 0; i < PluginRack::kMaxSlots; ++i)
        {
            rows.push_back (std::make_unique<Row> (*this, i));
            addChildComponent (*rows.back());
        }
        startTimerHz (4);
    }

    ~PluginStripPanel() override { results.setModel (nullptr); }

    void showStrip (MixerStripKind k, int i) override
    {
        if (kind != k || index != i)
        {
            browsing = false;
            for (auto& row : rows)
                row->dismissMenu();
        }
        kind = k;
        index = i;
        refresh();
    }

    int preferredHeight() const override
    {
        if (browsing)
            return headerHeight + 40 + resultHeight * 4 + 38;
        const auto count = host.getRack().slotCount (kind, index);
        return headerHeight + (count == 0 ? 64 : count * Row::height (PluginRack::hasInsertPoints (kind)));
    }

    void resized() override
    {
        auto area = getLocalBounds();
        auto top = area.removeFromTop (headerHeight).withTrimmedBottom (7);
        add.setBounds (top.removeFromRight (108));
        top.removeFromRight (4);
        manage.setBounds (top.removeFromRight (84));
        heading.setBounds (top);
        if (browsing)
        {
            search.setBounds (area.removeFromTop (40).withTrimmedBottom (6));
            auto bottom = area.removeFromBottom (38).withTrimmedTop (6);
            insert.setBounds (bottom.removeFromRight (108));
            resultCount.setBounds (bottom);
            results.setBounds (area);
        }
        empty.setBounds (area.reduced (10, 0));
        for (auto& row : rows)
            if (row->isVisible())
                row->setBounds (area.removeFromTop (Row::height (PluginRack::hasInsertPoints (kind))));
    }

    void paint (juce::Graphics& g) override
    {
        if (empty.isVisible())
        {
            g.setColour (Palette::panelLight);
            g.fillRoundedRectangle (empty.getBounds().expanded (10, 0).toFloat(), 6.0f);
        }
    }

    bool keyPressed (const juce::KeyPress& key) override
    {
        if (! browsing || ! key.isKeyCode (juce::KeyPress::escapeKey))
            return false;
        showBrowser (false);
        return true;
    }

private:
    static constexpr int headerHeight = 38, resultHeight = 44;

    // Navigate the list while the editor keeps focus, so typing can refine the search.
    struct Search final : juce::TextEditor
    {
        explicit Search (PluginStripPanel& p) : panel (p) {}

        void paintOverChildren (juce::Graphics& g) override
        {
            juce::TextEditor::paintOverChildren (g);
            // The default placeholder disappears when the browser focuses this field.
            if (isEmpty())
            {
                g.setFont (uiFont (Type::body));
                g.setColour (Palette::textQuiet);
                drawFitted (g, ellipsis ("Search by name or maker"), getLocalBounds().reduced (13, 0),
                            juce::Justification::centredLeft);
            }
        }

        bool keyPressed (const juce::KeyPress& key) override
        {
            if (key.isKeyCode (juce::KeyPress::escapeKey))
                return panel.keyPressed (key);
            // A fast Return or Down may precede the editor's asynchronous change callback.
            if (panel.query != getText())
                panel.filterEffects();
            if (key.isKeyCode (juce::KeyPress::returnKey))
            {
                panel.insertEffect (panel.results.getSelectedRow());
                return true;
            }
            if (key.isKeyCode (juce::KeyPress::upKey) || key.isKeyCode (juce::KeyPress::downKey)
                || key.isKeyCode (juce::KeyPress::pageUpKey) || key.isKeyCode (juce::KeyPress::pageDownKey))
                return panel.results.keyPressed (key);
            return juce::TextEditor::keyPressed (key);
        }
        PluginStripPanel& panel;
    };

    class Row final : public juce::Component
    {
    public:
        static int height (bool hasPoint) { return hasPoint ? 116 : 84; }

        Row (PluginStripPanel& p, int s) : panel (p), slot (s)
        {
            styleLabel (name, Palette::text, Type::body);
            name.setFont (uiFont (Type::body, true));
            styleLabel (info, Palette::textDim, Type::caption);
            styleLabel (pointLabel, Palette::textDim, Type::caption);
            pointLabel.setText ("Insert at", quiet);
            for (auto* button : { &on, &edit, &remove })
            {
                button->setComponentID ("compact-control");
                button->setColour (juce::TextButton::buttonColourId, Palette::line);
            }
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
                if (! point.isShowing() || point.getSelectedId() == 0)
                    return;
                rack().setInsertPoint (panel.kind, panel.index, slot, (InsertPoint) (point.getSelectedId() - 1));
                panel.changed();
            };
            point.setTitle ("Insert position");
            point.setTooltip ("Where the plugin sits in the effects chain");
            point.setColour (juce::ComboBox::backgroundColourId, Palette::panel);
            for (juce::Component* c : std::initializer_list<juce::Component*> { &name, &on, &edit, &remove, &pointLabel, &point, &info })
                addAndMakeVisible (c);
        }

        void dismissMenu() { point.hidePopup(); }

        void update()
        {
            const auto view = rack().slot (panel.kind, panel.index, slot);
            const auto hasPoint = PluginRack::hasInsertPoints (panel.kind);
            name.setText (juce::String (slot + 1) + "   " + view.name, quiet);
            name.setTooltip (view.name);
            name.setColour (juce::Label::textColourId, view.missing ? Palette::recording
                                                      : view.bypassed || view.faulted ? Palette::textDim : Palette::text);
            const auto stateColour = view.missing ? Palette::textQuiet : Palette::playing;
            on.setColour (juce::TextButton::buttonOnColourId, stateColour.withAlpha (0.14f));
            on.setColour (juce::TextButton::textColourOnId, stateColour);
            on.setToggleState (! view.bypassed && ! view.faulted, quiet);
            on.setButtonText (view.faulted ? "Retry" : on.getToggleState() ? "On" : "Off");
            edit.setEnabled (! view.missing);
            edit.setTooltip ("Open the editor for " + view.name);
            remove.setTooltip ("Remove " + view.name + " from this strip");
            point.setVisible (hasPoint);
            pointLabel.setVisible (hasPoint);
            point.setSelectedId ((int) view.point + 1, quiet);
            auto text = view.format;
            if (view.latency > 0)
            {
                const auto rate = std::max (1.0, panel.sampleRate());
                text << "   " << juce::String (1000.0 * view.latency / rate, 1) << " ms";
            }
            if (view.load > 0.05f)
                text << "   " << juce::roundToInt (view.load * 100.0f) << "% load";
            const auto status = view.missing ? juce::String ("Missing plugin") : view.status;
            info.setText (status.isNotEmpty() ? status : text, quiet);
            info.setColour (juce::Label::textColourId, status.isNotEmpty() ? Palette::overdubbing : Palette::textDim);
            if (view.latency > 0)
                text << "   " << view.latency << " samples of compensated latency";
            info.setTooltip (view.status.isEmpty() ? text : view.status + "\n" + text);
        }

        void resized() override
        {
            auto area = getLocalBounds().withTrimmedBottom (8).reduced (8, 7);
            auto top = area.removeFromTop (28);
            on.setBounds (top.removeFromRight (58));
            name.setBounds (top.withTrimmedRight (4));
            area.removeFromTop (4);
            auto middle = area.removeFromTop (30);
            remove.setBounds (middle.removeFromRight (76));
            middle.removeFromRight (3);
            edit.setBounds (middle.removeFromRight (52));
            info.setBounds (middle);
            if (point.isVisible())
            {
                area.removeFromTop (4);
                pointLabel.setBounds (area.removeFromLeft (68));
                point.setBounds (area);
            }
        }

        void paint (juce::Graphics& g) override
        {
            g.setColour (Palette::panelLight);
            g.fillRoundedRectangle (getLocalBounds().withTrimmedBottom (8).toFloat(), 6.0f);
        }

    private:
        PluginRack& rack() { return panel.host.getRack(); }

        PluginStripPanel& panel;
        const int slot;
        juce::Label name, info, pointLabel;
        juce::TextButton on { "On" }, edit { "Edit" }, remove { "Remove" };
        juce::ComboBox point;
    };

    double sampleRate() const { return rateSource ? rateSource() : 48000.0; }

    void refresh()
    {
        const auto count = host.getRack().slotCount (kind, index);
        const bool full = count >= PluginRack::kMaxSlots;
        if (full)
            browsing = false;
        heading.setText (juce::String (count) + " of " + juce::String (PluginRack::kMaxSlots) + " slots", quiet);
        add.setEnabled (! full);
        add.setButtonText (browsing ? "Cancel" : full ? "Slots full" : "Add plugin");
        add.setTooltip (browsing ? "Back to the inserts (Escape)" : full ? "Remove a plugin to free a slot"
                                                                      : "Browse installed effect plugins");
        search.setVisible (browsing);
        resultCount.setVisible (browsing);
        insert.setVisible (browsing);
        if (browsing)
        {
            if (shownVersion != host.getVersion())
                loadEffects();
        }
        else
        {
            results.setVisible (false);
            empty.setText ("No plugins on this strip.", quiet);
            empty.setVisible (count == 0);
        }
        for (int i = 0; i < (int) rows.size(); ++i)
        {
            rows[(size_t) i]->setVisible (! browsing && i < count);
            if (! browsing && i < count)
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
        else if (! browsing)
            for (int i = 0; i < host.getRack().slotCount (kind, index); ++i)
                rows[(size_t) i]->update();
    }

    void showBrowser (bool show)
    {
        browsing = show;
        if (show)
        {
            search.setText ({}, false);
            results.deselectAllRows();
            loadEffects();
        }
        refresh();
        if (isShowing())
        {
            if (browsing) search.grabKeyboardFocus();
            else if (add.isEnabled()) add.grabKeyboardFocus();
            else manage.grabKeyboardFocus();
        }
    }

    void loadEffects()
    {
        const auto* previous = effectAt (results.getSelectedRow());
        const auto keep = previous != nullptr ? previous->createIdentifierString() : juce::String();
        effects = host.getLibrary().catalog.getEffects();
        std::sort (effects.begin(), effects.end(), [] (const auto& a, const auto& b)
        {
            const auto nameOrder = a.name.compareIgnoreCase (b.name);
            if (nameOrder != 0) return nameOrder < 0;
            const auto makerOrder = a.manufacturerName.compareIgnoreCase (b.manufacturerName);
            return makerOrder != 0 ? makerOrder < 0 : a.pluginFormatName < b.pluginFormatName;
        });
        filterEffects (keep);
    }

    void filterEffects (const juce::String& keep = {})
    {
        juce::StringArray words;
        query = search.getText();
        words.addTokens (query, false);
        words.removeEmptyStrings();
        matches.clearQuick();
        int selected = 0;
        for (int i = 0; i < effects.size(); ++i)
        {
            const auto& d = effects.getReference (i);
            if (! std::all_of (words.begin(), words.end(), [&d] (const auto& word)
                {
                    return d.name.containsIgnoreCase (word) || d.manufacturerName.containsIgnoreCase (word)
                           || d.pluginFormatName.containsIgnoreCase (word);
                }))
                continue;
            if (keep.isNotEmpty() && d.createIdentifierString() == keep)
                selected = matches.size();
            matches.add (i);
        }
        results.updateContent();
        results.setVisible (! matches.isEmpty());
        if (! matches.isEmpty())
        {
            results.selectRow (selected);
            results.scrollToEnsureRowIsOnscreen (selected);
        }
        results.repaint();
        insert.setEnabled (! matches.isEmpty());
        resultCount.setText (juce::String (matches.size()) + (matches.size() == 1 ? " effect" : " effects"), quiet);
        empty.setVisible (matches.isEmpty());
        empty.setText (effects.isEmpty() ? "No effects found. Open Manage to scan your plugin folders."
                                         : "No matches. Try another name or maker.", quiet);
    }

    const juce::PluginDescription* effectAt (int row) const
    {
        return juce::isPositiveAndBelow (row, matches.size()) ? &effects.getReference (matches[row]) : nullptr;
    }

    int getNumRows() override { return matches.size(); }

    void selectedRowsChanged (int) override { insert.setEnabled (effectAt (results.getSelectedRow()) != nullptr); }

    juce::String getNameForRow (int row) override
    {
        if (const auto* d = effectAt (row))
            return d->name + "   " + d->manufacturerName + "   " + d->pluginFormatName;
        return {};
    }

    juce::String getTooltipForRow (int row) override { return getNameForRow (row); }

    void paintListBoxItem (int row, juce::Graphics& g, int width, int height, bool selected) override
    {
        const auto* d = effectAt (row);
        if (d == nullptr) return;
        g.setColour (selected ? Palette::accent.withAlpha (0.23f) : Palette::panelLight);
        g.fillRect (0, 0, width, height);
        if (selected)
        {
            g.setColour (Palette::accent);
            g.fillRect (0, 0, 3, height);
        }
        g.setColour (Palette::line);
        g.drawHorizontalLine (height - 1, 0.0f, (float) width);
        auto area = juce::Rectangle<int> (width, height).reduced (11, 4);
        auto format = area.removeFromRight (70);
        g.setColour (Palette::textDim);
        g.setFont (uiFont (Type::caption));
        drawFitted (g, d->pluginFormatName, format, juce::Justification::centredRight);
        if (d->manufacturerName.isNotEmpty())
            drawFitted (g, d->manufacturerName, area.removeFromBottom (16), juce::Justification::centredLeft);
        g.setFont (uiFont (Type::body, true));
        g.setColour (Palette::text);
        drawFitted (g, d->name, area, juce::Justification::centredLeft);
    }

    void listBoxItemDoubleClicked (int row, const juce::MouseEvent&) override { insertEffect (row); }
    void returnKeyPressed (int row) override { insertEffect (row); }

    void insertEffect (int row)
    {
        const auto* effect = effectAt (row);
        if (! browsing || ! isShowing() || effect == nullptr)
            return;
        // A plugin can run its own event loop while it loads.
        const juce::Component::SafePointer<PluginStripPanel> safe (this);
        const auto description = *effect;
        const auto targetKind = kind;
        const auto targetIndex = index;
        juce::String error;
        const bool added = host.getRack().addPlugin (targetKind, targetIndex, description, InsertPoint::End, error);
        if (safe == nullptr)
            return;
        if (! added)
        {
            if (host.onMessage) host.onMessage (error);
            return;
        }
        if (kind == targetKind && index == targetIndex)
            showBrowser (false);
        if (host.onEdited) host.onEdited();
    }

    PluginHost& host;
    MixerStripKind kind = MixerStripKind::Track;
    int index = 0;
    juce::Label heading, empty, resultCount;
    juce::TextButton add { "Add plugin" }, manage { ellipsis ("Manage") }, insert { "Insert" };
    Search search { *this };
    juce::String query;
    juce::Array<juce::PluginDescription> effects;
    juce::Array<int> matches;
    juce::ListBox results;
    std::vector<std::unique_ptr<Row>> rows;
    uint32_t shownVersion = 0;
    bool browsing = false;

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
PluginLibrary::PluginLibrary (juce::File catalogFile) : catalog (catalogFile)
{
    juce::addDefaultFormatsToManager (formats);
    if (catalogFile != juce::File())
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
        // an audio track becomes an instrument track: the instrument FX chain first
        if (wasAudio)
            InstrumentTracks::chooseSlot (eng, info, track, InstrumentPresets::defaultIndex());
        juce::String error;
        if (! rack.choosePluginInstrument (track, instrumentChoices.getReference (choice), error))
        {
            if (wasAudio)
                InstrumentTracks::chooseSlot (eng, info, track, InstrumentTracks::kNoInstrument);
            if (onMessage) onMessage (error);
            return false;
        }
        if (info.trackNames[(size_t) track].isEmpty() || wasAudio)
            info.trackNames[(size_t) track] = instrumentChoices.getReference (choice).name;
        if (onEdited) onEdited();
        return true;
    };
    InstrumentUi::openPluginEditor = [this] (int track) { openInstrumentEditor (track); };
    InstrumentUi::playingPlugin = [this] (int track)
    {
        if (const auto* playing = dynamic_cast<const PluginInstrument*> (engine.getTrackInstrument (track)))
            for (int i = 0; i < instrumentChoices.size(); ++i)
            {
                const auto listed = PluginIdentity::from (instrumentChoices.getReference (i));
                if (listed.format == playing->identity().format && listed.uid == playing->identity().uid)
                    return i;
            }
        return -1;
    };

    board.onPluginSwitched = [this] (const Engine::UiRequest& request)
    {
        // the board plays the input chain's plugins
        const auto view = rack.slot (MixerStripKind::Input, 0, request.instance);
        if (onMessage)
            onMessage (view.name + (request.bypassed ? " OFF" : " ON") + " on the Input FX");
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
    InstrumentUi::playingPlugin = nullptr;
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
    rack.own (kind, index);   // what the editor changes is this scene's alone
    auto plugin = rack.editorPlugin (kind, index, slot);
    for (auto& w : editors)
        if (w->shows (kind, index, slot) && w->getPlugin() == plugin)
        {
            w->toFront (true);
            return;
        }
    if (plugin == nullptr)
        return;
    const auto view = rack.slot (kind, index, slot);
    juce::String where = kind == MixerStripKind::Input ? juce::String ("Input FX")
                       : kind == MixerStripKind::Track ? "Track " + juce::String (index + 1)
                       : kind == MixerStripKind::Bus ? "Bus " + juce::String (index + 1)
                                                     : "Output " + juce::String (index * 2 + 1) + "/" + juce::String (index * 2 + 2);
    editors.push_back (std::make_unique<EditorWindow> (*this, plugin, kind, index, slot, view.name + " - " + where));
}

void PluginHost::openInstrumentEditor (int track)
{
    rack.ownInstrument (track);   // what the editor changes is this scene's alone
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
                rack.syncReplay (window->getPlugin().get());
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
