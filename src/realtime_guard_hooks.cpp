// Original Cell Framework implementation; see LICENSE.
// Real-time guard hooks. Linked only into checking builds of a product
// (cell_enable_realtime_guard). They observe calls made by code inside that
// binary; the host process and other plug-ins are never intercepted.
//
//  * operator new/delete (every form) report allocation and release.
//  * Linux and macOS: pthread mutex/rwlock locking, condition-variable and
//    semaphore waits and sleeps are reported, then forwarded to the system.
//    These definitions have hidden visibility, so only this binary binds to
//    them. Direct malloc/free from C code is not observed.
#include <cell/realtime_guard.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#if defined(_WIN32)
#include <malloc.h>
#else
#include <dlfcn.h>
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#include <unistd.h>
#include <atomic>
#endif

using cell::realtime::Violation;

namespace {
struct Install {
    Install() noexcept {
        const char* mode = std::getenv("CELL_REALTIME_GUARD");
        unsigned checks = 0;
        if (const char* extra = std::getenv("CELL_REALTIME_CHECKS")) {
            if (std::strstr(extra, "timing")) checks |= cell::realtime::checkTiming;
            if (std::strstr(extra, "audio")) checks |= cell::realtime::checkAudio;
        }
        cell::realtime::detail::installHooks(mode && !std::strcmp(mode, "trap"), mode && !std::strcmp(mode, "off"), checks);
    }
} install;

void* allocate(std::size_t size) {
    cell::realtime::note(Violation::allocation, size);
    if (void* p = std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void* allocateAligned(std::size_t size, std::align_val_t alignment) {
    cell::realtime::note(Violation::allocation, size);
    void* p{};
#if defined(_WIN32)
    p = _aligned_malloc(size ? size : 1, std::size_t(alignment));
#else
    if (posix_memalign(&p, std::max(sizeof(void*), std::size_t(alignment)), size ? size : 1) != 0) p = nullptr;
#endif
    if (p) return p;
    throw std::bad_alloc();
}
void release(void* p) noexcept {
    if (!p) return;
    cell::realtime::note(Violation::deallocation);
    std::free(p);
}
void releaseAligned(void* p) noexcept {
    if (!p) return;
    cell::realtime::note(Violation::deallocation);
#if defined(_WIN32)
    _aligned_free(p);
#else
    std::free(p);
#endif
}
} // namespace

void* operator new(std::size_t n) { return allocate(n); }
void* operator new[](std::size_t n) { return allocate(n); }
void* operator new(std::size_t n, const std::nothrow_t&) noexcept { try { return allocate(n); } catch (...) { return nullptr; } }
void* operator new[](std::size_t n, const std::nothrow_t&) noexcept { try { return allocate(n); } catch (...) { return nullptr; } }
void* operator new(std::size_t n, std::align_val_t a) { return allocateAligned(n, a); }
void* operator new[](std::size_t n, std::align_val_t a) { return allocateAligned(n, a); }
void* operator new(std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { try { return allocateAligned(n, a); } catch (...) { return nullptr; } }
void* operator new[](std::size_t n, std::align_val_t a, const std::nothrow_t&) noexcept { try { return allocateAligned(n, a); } catch (...) { return nullptr; } }
void operator delete(void* p) noexcept { release(p); }
void operator delete[](void* p) noexcept { release(p); }
void operator delete(void* p, std::size_t) noexcept { release(p); }
void operator delete[](void* p, std::size_t) noexcept { release(p); }
void operator delete(void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete[](void* p, const std::nothrow_t&) noexcept { release(p); }
void operator delete(void* p, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete[](void* p, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete(void* p, std::size_t, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete[](void* p, std::size_t, std::align_val_t) noexcept { releaseAligned(p); }
void operator delete(void* p, std::align_val_t, const std::nothrow_t&) noexcept { releaseAligned(p); }
void operator delete[](void* p, std::align_val_t, const std::nothrow_t&) noexcept { releaseAligned(p); }

#if !defined(_WIN32)
namespace {
// The next definition after this binary's: the system's own. Looked up once;
// dlsym does not call back into these wrappers.
template <class F> F system(const char* name, std::atomic<F>& cache) noexcept {
    F function = cache.load(std::memory_order_acquire);
    if (!function) {
        function = reinterpret_cast<F>(dlsym(RTLD_NEXT, name));
        cache.store(function, std::memory_order_release);
    }
    return function;
}
} // namespace

#define CELL_GUARD_HIDDEN __attribute__((visibility("hidden")))
#define CELL_GUARD_FORWARD(result, name, kind, parameters, arguments)                        \
    extern "C" CELL_GUARD_HIDDEN result name parameters {                                      \
        static std::atomic<result(*) parameters> real{};                                       \
        cell::realtime::note(Violation::kind);                                                 \
        return system(#name, real) arguments;                                                  \
    }

CELL_GUARD_FORWARD(int, pthread_mutex_lock, lock, (pthread_mutex_t* m), (m))
CELL_GUARD_FORWARD(int, pthread_rwlock_rdlock, lock, (pthread_rwlock_t* l), (l))
CELL_GUARD_FORWARD(int, pthread_rwlock_wrlock, lock, (pthread_rwlock_t* l), (l))
CELL_GUARD_FORWARD(int, pthread_cond_wait, wait, (pthread_cond_t* c, pthread_mutex_t* m), (c, m))
CELL_GUARD_FORWARD(int, pthread_cond_timedwait, wait, (pthread_cond_t* c, pthread_mutex_t* m, const struct timespec* t), (c, m, t))
CELL_GUARD_FORWARD(int, sem_wait, wait, (sem_t* s), (s))
CELL_GUARD_FORWARD(int, nanosleep, sleep, (const struct timespec* a, struct timespec* b), (a, b))
CELL_GUARD_FORWARD(int, usleep, sleep, (useconds_t u), (u))
CELL_GUARD_FORWARD(unsigned, sleep, sleep, (unsigned s), (s))
#if defined(__GLIBC__) && (__GLIBC__ > 2 || (__GLIBC__ == 2 && __GLIBC_MINOR__ >= 30))
// libstdc++ uses these for timed waits and sleep_for/sleep_until.
CELL_GUARD_FORWARD(int, pthread_cond_clockwait, wait, (pthread_cond_t* c, pthread_mutex_t* m, clockid_t k, const struct timespec* t), (c, m, k, t))
CELL_GUARD_FORWARD(int, pthread_mutex_clocklock, lock, (pthread_mutex_t* m, clockid_t k, const struct timespec* t), (m, k, t))
CELL_GUARD_FORWARD(int, clock_nanosleep, sleep, (clockid_t k, int f, const struct timespec* a, struct timespec* b), (k, f, a, b))
#endif
#undef CELL_GUARD_FORWARD
#undef CELL_GUARD_HIDDEN
#endif
