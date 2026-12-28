#include "ui/MainComponent.h"
#include "plugins/PluginScanner.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdio>
#include <utility>

class LoopMindApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override
    {
        const auto args = getCommandLineParameterArray();
        if (args.contains (lm::PluginScanner::kChildFlag))
            return true;   // the plugin scanner's child process
        const auto snapshot = args.indexOf ("--snapshot");
        return snapshot >= 0 && snapshot + 1 < args.size();
    }

    void initialise (const juce::String& commandLine) override
    {
        const auto args = juce::StringArray::fromTokens (commandLine, true);
        if (const auto scan = args.indexOf (lm::PluginScanner::kChildFlag); scan >= 0)
        {
            // LoopMind --plugin-scan <format> <file> <result.xml>: load one plugin file in this
            // throwaway process and report what it contains (PluginScanner)
            juce::StringArray scanArgs;
            for (int i = scan + 1; i < args.size(); ++i)
                scanArgs.add (args[i].unquoted());
            juce::AudioPluginFormatManager formats;
            juce::addDefaultFormatsToManager (formats);
            setApplicationReturnValue (lm::PluginScanner::runChild (formats, scanArgs));
            quit();
            return;
        }
        const auto index = args.indexOf ("--snapshot");
        if (index >= 0 && index + 1 < args.size())
        {
            lm::MainComponent preview (true);
            if (args.contains ("--compact"))
                preview.setSize (1000, 640);
            else if (args.contains ("--wide"))
                preview.setSize (2560, 1280);
            // --size 2048x1092: that window; --scale 1.25: the window's pixels at that display scaling
            else if (const auto size = args.indexOf ("--size"); size >= 0 && size + 1 < args.size())
                preview.setSize (juce::jlimit (1000, 8192, args[size + 1].upToFirstOccurrenceOf ("x", false, true).getIntValue()),
                                 juce::jlimit (640, 8192, args[size + 1].fromFirstOccurrenceOf ("x", false, true).getIntValue()));
            if (const auto scale = args.indexOf ("--scale"); scale >= 0 && scale + 1 < args.size())
                preview.snapshotScale = juce::jlimit (1.0f, 4.0f, args[scale + 1].getFloatValue());
            const auto panel = args.indexOf ("--panel");
            const auto image = panel >= 0 && panel + 1 < args.size()
                                   ? preview.snapshotPanel (args[panel + 1])
                                   : preview.createComponentSnapshot (preview.getLocalBounds(), true, preview.snapshotScale);
            const juce::File target (args[index + 1].unquoted());
            juce::MemoryOutputStream png;
            if (! juce::PNGImageFormat().writeImageToStream (image, png)
                || ! target.replaceWithData (png.getData(), png.getDataSize()))
                setApplicationReturnValue (1);
            if (const auto& problem = preview.snapshotProblem(); problem.isNotEmpty())
            {
                std::fprintf (stderr, "LoopMind --snapshot: %s\n", problem.toRawUTF8());
                setApplicationReturnValue (1);   // the panel's own layout check failed
            }
            quit();
            return;
        }

        mainWindow = std::make_unique<MainWindow> (getApplicationName());
        // --open <folder or project.loopmind>: open a project at launch (scripted checks)
        if (const auto open = args.indexOf ("--open"); open >= 0 && open + 1 < args.size())
        {
            auto target = juce::File (args[open + 1].unquoted());
            if (target.isDirectory())
                target = target.getChildFile (lm::ProjectIO::kProjectFileName);
            if (auto* main = dynamic_cast<lm::MainComponent*> (mainWindow->getContentComponent()))
                main->openProjectFile (target);
        }
    }

    void shutdown() override
    {
        mainWindow = nullptr;
    }

    void systemRequestedQuit() override
    {
        if (mainWindow != nullptr)
            if (auto* main = dynamic_cast<lm::MainComponent*> (mainWindow->getContentComponent()))
                return main->requestQuit();
        quit();
    }

    void anotherInstanceStarted (const juce::String&) override {}

    class MainWindow : public juce::DocumentWindow
    {
    public:
        explicit MainWindow (const juce::String& name)
            : DocumentWindow (name, lm::Palette::background, DocumentWindow::allButtons)
        {
            setUsingNativeTitleBar (true);
            auto* main = new lm::MainComponent();
            setContentOwned (main, true);
            setResizable (true, true);
            setResizeLimits (lm::MainComponent::kSmallestWidth, lm::MainComponent::kSmallestHeight, 10000, 10000);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
            main->onMinimumSizeChanged = [this] { followMinimumSize(); };
            followMinimumSize();
        }

        /** Other panes are up: the window goes no smaller than they need (as far as the screen allows),
            and grows to it when it is smaller now. Maximised, full screen or minimised it grows afterwards. */
        void followMinimumSize()
        {
            juce::Point<int> smallest;
            juce::Rectangle<int> screen;
            if (! updateMinimumSize (smallest, screen))
                return;
            const bool returned = std::exchange (growLater, isFullScreen() || isMinimised());
            if (growLater)
                return;
            // each axis on its own: one that is large enough stays as it is. (Back from full screen the system
            // may already have widened the window in place, past the edge of the screen.)
            const auto grow = [returned] (int& position, int& length, int least, juce::Range<int> room)
            {
                if (length > least || (length == least && ! returned))
                    return;
                length = least;
                position = juce::jlimit (room.getStart(), juce::jmax (room.getStart(), room.getEnd() - least), position);
            };
            auto x = getX(), y = getY(), width = getWidth(), height = getHeight();
            grow (x, width, smallest.x, screen.getHorizontalRange());
            grow (y, height, smallest.y, screen.getVerticalRange());
            setBounds (x, y, width, height);
        }

        void resized() override
        {
            juce::DocumentWindow::resized();
            growWhenBack();
        }
        void moved() override
        {
            juce::DocumentWindow::moved();
            screenChanged();
            growWhenBack();
        }
        void parentSizeChanged() override
        {
            juce::DocumentWindow::parentSizeChanged();
            screenChanged();
        }
        void minimisationStateChanged (bool minimised) override
        {
            juce::DocumentWindow::minimisationStateChanged (minimised);
            if (! minimised)
                screenChanged();   // a minimised window reports no frame, so its limit may be too small
            growWhenBack();
        }

        void closeButtonPressed() override
        {
            JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
        /** Limit resizing to what the panes need, or to this screen when it is smaller. */
        bool updateMinimumSize (juce::Point<int>& smallest, juce::Rectangle<int>& screen)
        {
            const auto* main = dynamic_cast<lm::MainComponent*> (getContentComponent());
            const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getBounds());
            if (main == nullptr || display == nullptr || getConstrainer() == nullptr)
                return false;
            juce::BorderSize<int> frame;   // the system's title bar and edges: outside getBounds(), inside the limits
            if (const auto* peer = getPeer())
                if (const auto border = peer->getFrameSizeIfPresent())
                    frame = *border;
            screen = frame.subtractedFrom (display->userBounds.toNearestInt());
            const auto wanted = main->minimumWindowSize();
            smallest = { juce::jmax (lm::MainComponent::kSmallestWidth, juce::jmin (wanted.x, screen.getWidth())),
                         juce::jmax (lm::MainComponent::kSmallestHeight, juce::jmin (wanted.y, screen.getHeight())) };
            getConstrainer()->setMinimumSize (smallest.x + frame.getLeftAndRight(), smallest.y + frame.getTopAndBottom());
            return true;
        }

        /** Perhaps another screen: only the limit follows, the size stays the user's. */
        void screenChanged()
        {
            juce::Point<int> smallest;
            juce::Rectangle<int> screen;
            updateMinimumSize (smallest, screen);
        }

        void growWhenBack()
        {
            if (! growLater || isFullScreen() || isMinimised())
                return;
            // once the system has finished restoring the window
            juce::MessageManager::callAsync ([safe = juce::Component::SafePointer<MainWindow> (this)]
            {
                if (safe != nullptr && safe->growLater)
                    safe->followMinimumSize();
            });
        }

        bool growLater = false;
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION (LoopMindApplication)
