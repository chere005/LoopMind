#include "ui/CpuLoad.h"

#include <juce_core/juce_core.h>

namespace
{
class CpuLoadTest final : public juce::UnitTest
{
public:
    CpuLoadTest() : juce::UnitTest ("CpuLoad", "UI") {}

    void runTest() override
    {
        using Level = lm::CpuLoad::Level;
        lm::CpuLoad load;

        beginTest ("either average or peak load warns and retriggers a steady hold");
        expect (load.update (0.79, 0.79f, 0, 0) == Level::Normal);
        expect (load.update (0.10, 0.80f, 0, 10) == Level::High);
        expect (load.update (0.10, 0.79f, 0, 1500) == Level::High);
        expect (load.update (0.80, 0.20f, 0, 1501) == Level::High);
        expect (load.update (0.10, 0.20f, 0, 3000) == Level::High);
        expect (load.update (0.10, 0.20f, 0, 3001) == Level::Normal);

        beginTest ("overloads take priority, refresh on a new dropout and recover to the current load");
        expect (load.update (0.10, 1.0f, 0, 3100) == Level::Overload);
        expect (load.update (0.10, 0.20f, 1, 6000) == Level::Overload);
        expect (load.update (0.10, 0.93f, 1, 8999) == Level::Overload);
        expect (load.update (0.10, 0.30f, 1, 9000) == Level::High);
        expect (load.update (0.10, 0.30f, 1, 11000) == Level::Normal);

        beginTest ("restarting the device clears old warnings but still catches a new overrun");
        expect (load.update (0.10, 1.30f, 2, 12000) == Level::Overload);
        expect (load.update (0.10, 0.30f, 0, 12010) == Level::Normal);
        expect (load.update (0.10, 0.30f, 1, 12020) == Level::Overload);
    }
};

CpuLoadTest cpuLoadTest;
} // namespace
