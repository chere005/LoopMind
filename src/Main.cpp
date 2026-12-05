#include "ui/MainComponent.h"

#include <juce_gui_basics/juce_gui_basics.h>

class LoopMindApplication : public juce::JUCEApplication
{
public:
    const juce::String getApplicationName() override    { return JUCE_APPLICATION_NAME_STRING; }
    const juce::String getApplicationVersion() override { return JUCE_APPLICATION_VERSION_STRING; }
    bool moreThanOneInstanceAllowed() override          { return false; }

    void initialise (const juce::String& commandLine) override
    {
        mainWindow = std::make_unique<MainWindow> (getApplicationName());

        // Developer aid: "--snapshot <file.png>" renders the main window to a PNG and quits.
        const auto args = juce::StringArray::fromTokens (commandLine, true);
        const auto idx = args.indexOf ("--snapshot");
        if (idx >= 0 && idx + 1 < args.size())
        {
            const juce::File target (args[idx + 1].unquoted());
            juce::Timer::callAfterDelay (2500, [this, target, args]
            {
                if (auto* content = mainWindow->getContentComponent())
                {
                    const auto panelIdx = args.indexOf ("--panel");
                    auto* main = dynamic_cast<lm::MainComponent*> (content);
                    const auto image = (panelIdx >= 0 && panelIdx + 1 < args.size() && main != nullptr)
                                           ? main->snapshotPanel (args[panelIdx + 1])
                                           : content->createComponentSnapshot (content->getLocalBounds());
                    target.deleteFile();
                    juce::FileOutputStream out (target);
                    juce::PNGImageFormat().writeImageToStream (image, out);
                }
                quit();
            });
        }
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
            : DocumentWindow (name, juce::Colour (0xff121418), DocumentWindow::allButtons)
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
