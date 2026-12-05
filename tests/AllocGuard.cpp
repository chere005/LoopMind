#include "AllocGuard.h"

#include <atomic>
#include <cstdlib>
#include <new>

#if defined(_WIN32)
 #include <malloc.h>
#endif

namespace
{
thread_local bool tlGuard = false;
std::atomic<long long> gCount { 0 };

inline void note() noexcept
{
    if (tlGuard)
        gCount.fetch_add (1, std::memory_order_relaxed);
}

void* allocate (std::size_t n)
{
    note();
    if (auto* p = std::malloc (n != 0 ? n : 1))
        return p;
    throw std::bad_alloc();
}

void* allocateAligned (std::size_t n, std::align_val_t al)
{
    note();
    const auto a = (std::size_t) al;
    void* p = nullptr;
   #if defined(_WIN32)
    p = _aligned_malloc (n != 0 ? n : 1, a);
   #else
    if (posix_memalign (&p, a < sizeof (void*) ? sizeof (void*) : a, n != 0 ? n : 1) != 0)
        p = nullptr;
   #endif
    if (p == nullptr)
        throw std::bad_alloc();
    return p;
}

void release (void* p) noexcept
{
    if (p == nullptr)
        return;
    note();
    std::free (p);
}

void releaseAligned (void* p) noexcept
{
    if (p == nullptr)
        return;
    note();
   #if defined(_WIN32)
    _aligned_free (p);
   #else
    std::free (p);
   #endif
}
} // namespace

namespace allocguard
{
void setEnabled (bool e) noexcept  { tlGuard = e; }
bool isEnabled() noexcept          { return tlGuard; }
long long count() noexcept         { return gCount.load(); }
void reset() noexcept              { gCount.store (0); }
} // namespace allocguard

void* operator new (std::size_t n)                                   { return allocate (n); }
void* operator new[] (std::size_t n)                                 { return allocate (n); }
void* operator new (std::size_t n, const std::nothrow_t&) noexcept   { try { return allocate (n); } catch (...) { return nullptr; } }
void* operator new[] (std::size_t n, const std::nothrow_t&) noexcept { try { return allocate (n); } catch (...) { return nullptr; } }
void* operator new (std::size_t n, std::align_val_t a)               { return allocateAligned (n, a); }
void* operator new[] (std::size_t n, std::align_val_t a)             { return allocateAligned (n, a); }

void operator delete (void* p) noexcept                              { release (p); }
void operator delete[] (void* p) noexcept                            { release (p); }
void operator delete (void* p, std::size_t) noexcept                 { release (p); }
void operator delete[] (void* p, std::size_t) noexcept               { release (p); }
void operator delete (void* p, const std::nothrow_t&) noexcept       { release (p); }
void operator delete[] (void* p, const std::nothrow_t&) noexcept     { release (p); }
void operator delete (void* p, std::align_val_t) noexcept            { releaseAligned (p); }
void operator delete[] (void* p, std::align_val_t) noexcept          { releaseAligned (p); }
void operator delete (void* p, std::size_t, std::align_val_t) noexcept   { releaseAligned (p); }
void operator delete[] (void* p, std::size_t, std::align_val_t) noexcept { releaseAligned (p); }
