#include "ui/MainComponent.h"
#include "plugins/PluginScanner.h"

#include <juce_gui_basics/juce_gui_basics.h>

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
            const auto panel = args.indexOf ("--panel");
            const auto image = panel >= 0 && panel + 1 < args.size()
                                   ? preview.snapshotPanel (args[panel + 1])
                                   : preview.createComponentSnapshot (preview.getLocalBounds());
            const juce::File target (args[index + 1].unquoted());
            juce::MemoryOutputStream png;
            if (! juce::PNGImageFormat().writeImageToStream (image, png)
                || ! target.replaceWithData (png.getData(), png.getDataSize()))
                setApplicationReturnValue (1);
            quit();
            return;
        }

        mainWindow = std::make_unique<MainWindow> (getApplicationName());
    }

    void shutdown() override
    {
        mainWindow = nullptr;
    }

    void systemRequestedQuit() override
    {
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
            setContentOwned (new lm::MainComponent(), true);
            setResizable (true, true);
            setResizeLimits (1000, 640, 10000, 10000);
            centreWithSize (getWidth(), getHeight());
            setVisible (true);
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
