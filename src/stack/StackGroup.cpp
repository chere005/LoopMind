#include "StackGroup.h"

#include <algorithm>
#include <cmath>

namespace lm
{
namespace
{
constexpr auto relaxed = std::memory_order_relaxed;

float clampDb (float db, float lo, float hi) noexcept
{
    return std::isfinite (db) ? std::clamp (db, lo, hi) : std::clamp (0.0f, lo, hi);
}

int clampRole (int role) noexcept { return std::clamp (role, 0, kStackRoles - 1); }
} // namespace

float StackGroup::trimDbFor (StackRole role) const noexcept
{
    switch (role)
    {
        case StackRole::Loop: return loopTrimDb();
        case StackRole::Live: return liveTrimDb();
        case StackRole::Bus:  return busTrimDb();
    }
    return 0.0f;
}

StackValues StackGroup::values() const noexcept
{
    return { loopTrimDb(), liveTrimDb(), busTrimDb(), ceilingDb(), limiterOn() };
}

void StackGroup::changed() noexcept
{
    seeded.store (true);
    rev.fetch_add (1);
}

void StackGroup::setLoopTrimDb (float db) noexcept { loopTrim.store (clampDb (db, -12.0f, 6.0f), relaxed); changed(); }
void StackGroup::setLiveTrimDb (float db) noexcept { liveTrim.store (clampDb (db, -12.0f, 6.0f), relaxed); changed(); }
void StackGroup::setBusTrimDb (float db) noexcept { busTrim.store (clampDb (db, -12.0f, 6.0f), relaxed); changed(); }
void StackGroup::setCeilingDb (float db) noexcept { ceiling.store (clampDb (db, -6.0f, 0.0f), relaxed); changed(); }
void StackGroup::setLimiterOn (bool on) noexcept { limiter.store (on, relaxed); changed(); }

bool StackGroup::seed (const StackValues& saved) noexcept
{
    if (seeded.exchange (true))
        return false;
    loopTrim.store (clampDb (saved.loopTrimDb, -12.0f, 6.0f), relaxed);
    liveTrim.store (clampDb (saved.liveTrimDb, -12.0f, 6.0f), relaxed);
    busTrim.store (clampDb (saved.busTrimDb, -12.0f, 6.0f), relaxed);
    ceiling.store (clampDb (saved.ceilingDb, -6.0f, 0.0f), relaxed);
    limiter.store (saved.limiterOn, relaxed);
    rev.fetch_add (1);
    return true;
}

int StackGroup::addInstance (StackRole role) noexcept
{
    for (int i = 0; i < kSlots; ++i)
    {
        int expected = -1;
        if (slots[(size_t) i].role.compare_exchange_strong (expected, (int) role))
        {
            slots[(size_t) i].peak.store (0.0f, relaxed);
            slots[(size_t) i].reduction.store (0.0f, relaxed);
            rev.fetch_add (1);
            return i;
        }
    }
    return -1;
}

void StackGroup::removeInstance (int slot) noexcept
{
    if (slot < 0 || slot >= kSlots)
        return;
    slots[(size_t) slot].role.store (-1);
    if (totalCount() == 0)
        seeded.store (false);   // the project closed: the next one's saved values seed it again
    rev.fetch_add (1);
}

void StackGroup::setInstanceRole (int slot, StackRole role) noexcept
{
    if (slot < 0 || slot >= kSlots)
        return;
    slots[(size_t) slot].role.store ((int) role);
    rev.fetch_add (1);
}

void StackGroup::publishPeak (int slot, float peak) noexcept
{
    if (slot >= 0 && slot < kSlots)
        slots[(size_t) slot].peak.store (peak, relaxed);
}

void StackGroup::publishReduction (int slot, float reductionDb) noexcept
{
    if (slot >= 0 && slot < kSlots)
        slots[(size_t) slot].reduction.store (reductionDb, relaxed);
}

int StackGroup::count (StackRole role) const noexcept
{
    int n = 0;
    for (const auto& s : slots)
        n += s.role.load() == (int) role ? 1 : 0;
    return n;
}

int StackGroup::totalCount() const noexcept
{
    int n = 0;
    for (const auto& s : slots)
        n += s.role.load() >= 0 ? 1 : 0;
    return n;
}

float StackGroup::maxPeak (StackRole role) const noexcept
{
    float peak = 0.0f;
    for (const auto& s : slots)
        if (s.role.load() == (int) role)
            peak = std::max (peak, s.peak.load (relaxed));
    return peak;
}

float StackGroup::busReductionDb() const noexcept
{
    float reduction = 0.0f;
    for (const auto& s : slots)
        if (s.role.load() == (int) StackRole::Bus)
            reduction = std::max (reduction, s.reduction.load (relaxed));
    return reduction;
}

void StackGroup::reset() noexcept
{
    const StackValues defaults;
    loopTrim.store (defaults.loopTrimDb);
    liveTrim.store (defaults.liveTrimDb);
    busTrim.store (defaults.busTrimDb);
    ceiling.store (defaults.ceilingDb);
    limiter.store (defaults.limiterOn);
    seeded.store (false);
    for (auto& s : slots)
        s.role.store (-1);
    rev.fetch_add (1);
}

StackGroup& StackGroups::get (int index) noexcept
{
    static std::array<StackGroup, kStackGroups> groups;
    return groups[(size_t) std::clamp (index, 0, kStackGroups - 1)];
}

std::unique_ptr<juce::XmlElement> stackSettingsToXml (const StackSettings& settings)
{
    auto xml = std::make_unique<juce::XmlElement> ("LoopMindStack");
    xml->setAttribute ("version", 1);
    xml->setAttribute ("group", settings.group);
    xml->setAttribute ("role", (int) settings.role);
    xml->setAttribute ("loopTrimDb", (double) settings.values.loopTrimDb);
    xml->setAttribute ("liveTrimDb", (double) settings.values.liveTrimDb);
    xml->setAttribute ("busTrimDb", (double) settings.values.busTrimDb);
    xml->setAttribute ("ceilingDb", (double) settings.values.ceilingDb);
    xml->setAttribute ("limiterOn", settings.values.limiterOn);
    return xml;
}

bool stackSettingsFromXml (const juce::XmlElement& xml, StackSettings& settings)
{
    if (! xml.hasTagName ("LoopMindStack"))
        return false;
    const StackValues defaults;
    settings.group = std::clamp (xml.getIntAttribute ("group", 0), 0, kStackGroups - 1);
    settings.role = (StackRole) clampRole (xml.getIntAttribute ("role", 0));
    settings.values.loopTrimDb = (float) xml.getDoubleAttribute ("loopTrimDb", defaults.loopTrimDb);
    settings.values.liveTrimDb = (float) xml.getDoubleAttribute ("liveTrimDb", defaults.liveTrimDb);
    settings.values.busTrimDb = (float) xml.getDoubleAttribute ("busTrimDb", defaults.busTrimDb);
    settings.values.ceilingDb = (float) xml.getDoubleAttribute ("ceilingDb", defaults.ceilingDb);
    settings.values.limiterOn = xml.getBoolAttribute ("limiterOn", defaults.limiterOn);
    return true;
}
} // namespace lm
