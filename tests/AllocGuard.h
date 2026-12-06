#pragma once

/** Counting global operator new/delete for the test executable. While a guard is active on
    the current thread, every allocation and deallocation is counted. The engine's process()
    path must leave the count at zero. */
namespace allocguard
{
void setEnabled (bool enabled) noexcept;
bool isEnabled() noexcept;
long long count() noexcept;
void reset() noexcept;

struct Scope
{
    Scope() noexcept : previous (isEnabled()) { setEnabled (true); }
    ~Scope() { setEnabled (previous); }
    bool previous;
};
} // namespace allocguard
