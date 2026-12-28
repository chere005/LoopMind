#include "ui/MainComponent.h"
#include "plugins/PluginScanner.h"

#include <juce_gui_basics/juce_gui_basics.h>

#include <cstdio>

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
            const auto panel = args.indexOf ("--panel");
            auto image = panel >= 0 && panel + 1 < args.size()
                             ? preview.snapshotPanel (args[panel + 1])
                             : preview.createComponentSnapshot (preview.getLocalBounds());
            if (const auto scale = args.indexOf ("--scale"); scale >= 0 && scale + 1 < args.size())
                image = preview.createComponentSnapshot (preview.getLocalBounds(), true, juce::jlimit (1.0f, 4.0f, args[scale + 1].getFloatValue()));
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
            and grows to it when it is smaller now. */
        void followMinimumSize()
        {
            const auto* main = dynamic_cast<lm::MainComponent*> (getContentComponent());
            const auto* display = juce::Desktop::getInstance().getDisplays().getDisplayForRect (getBounds());
            if (main == nullptr || display == nullptr || getConstrainer() == nullptr)
                return;
            auto screen = display->userBounds.toNearestInt();
            if (const auto* peer = getPeer())
                if (const auto frame = peer->getFrameSizeIfPresent())
                    screen = frame->subtractedFrom (screen);
            const auto wanted = main->minimumWindowSize();
            const auto width = juce::jmax (lm::MainComponent::kSmallestWidth, juce::jmin (wanted.x, screen.getWidth()));
            const auto height = juce::jmax (lm::MainComponent::kSmallestHeight, juce::jmin (wanted.y, screen.getHeight()));
            getConstrainer()->setMinimumSize (width, height);
            if (isFullScreen() || isMinimised() || (getWidth() >= width && getHeight() >= height))
                return;
            setBounds (getBounds().withSize (juce::jmax (width, getWidth()), juce::jmax (height, getHeight())).constrainedWithin (screen));
        }

        void closeButtonPressed() override
        {
            JUCEApplication::getInstance()->systemRequestedQuit();
        }

    private:
        JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR (MainWindow)
    };

private:
    std::unique_ptr<MainWindow> mainWindow;
};

START_JUCE_APPLICATION (LoopMindApplication)
