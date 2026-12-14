// Console test runner. Usage: LoopMindTests [TestName ...]  (no args = all tests)

#include "model/FxPresetData.h"

#include <juce_core/juce_core.h>
#include <iostream>

namespace
{
struct ConsoleRunner final : juce::UnitTestRunner
{
    void logMessage (const juce::String& message) override
    {
        std::cout << message << std::endl;
    }
};
} // namespace

namespace lmtest { int runFakePluginScanChild (int argc, char* argv[]); }

int main (int argc, char* argv[])
{
    // the plugin scanner's child process (tests/PluginTests.cpp, PluginScanner)
    if (argc >= 2 && juce::String (argv[1]) == "--plugin-scan")
        return lmtest::runFakePluginScanChild (argc, argv);

    // tests leave nothing in the Recycle Bin / Trash: what they delete is deleted for good
    lm::FxPresets::trash() = [] (const juce::File& file) { return file.deleteFile(); };

    juce::StringArray wanted;
    for (int i = 1; i < argc; ++i)
        wanted.add (argv[i]);

    juce::Array<juce::UnitTest*> selected;
    for (auto* t : juce::UnitTest::getAllTests())
        if (wanted.isEmpty() || wanted.contains (t->getName()))
            selected.add (t);

    if (selected.isEmpty())
    {
        std::cerr << "No matching tests. Available:\n";
        for (auto* t : juce::UnitTest::getAllTests())
            std::cerr << "  " << t->getName() << "\n";
        return 2;
    }

    ConsoleRunner runner;
    runner.setAssertOnFailure (false);
    runner.runTests (selected);

    int failures = 0, passes = 0;
    for (int i = 0; i < runner.getNumResults(); ++i)
    {
        failures += runner.getResult (i)->failures;
        passes += runner.getResult (i)->passes;
    }

    std::cout << "\nLoopMind tests: " << passes << " checks passed, " << failures << " failed\n";
    return failures == 0 ? 0 : 1;
}
