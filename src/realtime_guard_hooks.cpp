// Original Cell Framework implementation; see LICENSE.
// Real-time guard hooks. Linked only into checking builds of a product
// (cell_enable_realtime_guard). They observe calls made by code inside that
// binary; the host process and other plug-ins are never intercepted.
//
//  * operator new/delete (every form) report allocation and release.
//  * Linux and macOS: pthread mutex/rwlock locking, condition-variable and
//    semaphore waits and sleeps are reported, then forwarded to the system.
//    These definitions have hidden visibility, so only this binary binds to
//    them. Linux also reports C malloc/calloc/realloc/free and aligned
//    allocation through the linker's --wrap.
//  * Windows: the binary's own import table is patched at load for Win32
//    locks, waits and sleeps, the MSVC STL's mutex/condition/sleep entry
//    points and winpthreads. Only this module's imports change. Delay-loaded
//    imports and direct malloc are not observed.
#include <cell/realtime_guard.hpp>
#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <new>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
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

#if defined(__linux__)
// Linux: the target links with --wrap for the C allocator (set on
// Cell::RealtimeGuard), so references inside this binary reach the
// __wrap_ functions below and __real_ names reach the system allocator.
// Nothing is exported, so the host's allocations are never seen.
extern "C" {
void* __real_malloc(std::size_t);
void __real_free(void*);
void* __real_calloc(std::size_t, std::size_t);
void* __real_realloc(void*, std::size_t);
int __real_posix_memalign(void**, std::size_t, std::size_t);
void* __real_aligned_alloc(std::size_t, std::size_t);
}
namespace {
void* rawAllocate(std::size_t size) noexcept { return __real_malloc(size ? size : 1); }
void rawFree(void* p) noexcept { __real_free(p); }
int rawAlign(void** out, std::size_t alignment, std::size_t size) noexcept { return __real_posix_memalign(out, alignment, size ? size : 1); }
} // namespace
#elif !defined(_WIN32)
namespace {
void* rawAllocate(std::size_t size) noexcept { return std::malloc(size ? size : 1); }
void rawFree(void* p) noexcept { std::free(p); }
int rawAlign(void** out, std::size_t alignment, std::size_t size) noexcept { return posix_memalign(out, alignment, size ? size : 1); }
} // namespace
#endif

#if defined(_WIN32)
namespace {
// Each wrapper reports, then calls the function the import table held.
template <class F> struct Original { static inline F function{}; };
#define CELL_GUARD_WRAP(tag, kind, result, convention, parameters, arguments)                      \
    using tag##Type = result(convention*) parameters;                                              \
    result convention tag##Wrapper parameters {                                                    \
        cell::realtime::note(Violation::kind);                                                     \
        return Original<tag##Type>::function arguments;                                            \
    }
CELL_GUARD_WRAP(EnterCritical, lock, void, WINAPI, (LPCRITICAL_SECTION c), (c))
CELL_GUARD_WRAP(SrwExclusive, lock, void, WINAPI, (PSRWLOCK l), (l))
CELL_GUARD_WRAP(SrwShared, lock, void, WINAPI, (PSRWLOCK l), (l))
CELL_GUARD_WRAP(WaitSingle, wait, DWORD, WINAPI, (HANDLE h, DWORD t), (h, t))
CELL_GUARD_WRAP(WaitSingleEx, wait, DWORD, WINAPI, (HANDLE h, DWORD t, BOOL a), (h, t, a))
CELL_GUARD_WRAP(WaitMultiple, wait, DWORD, WINAPI, (DWORD n, const HANDLE* h, BOOL all, DWORD t), (n, h, all, t))
CELL_GUARD_WRAP(WaitMultipleEx, wait, DWORD, WINAPI, (DWORD n, const HANDLE* h, BOOL all, DWORD t, BOOL a), (n, h, all, t, a))
CELL_GUARD_WRAP(ConditionSrw, wait, BOOL, WINAPI, (PCONDITION_VARIABLE c, PSRWLOCK l, DWORD t, ULONG f), (c, l, t, f))
CELL_GUARD_WRAP(ConditionCs, wait, BOOL, WINAPI, (PCONDITION_VARIABLE c, PCRITICAL_SECTION s, DWORD t), (c, s, t))
CELL_GUARD_WRAP(SleepPlain, sleep, void, WINAPI, (DWORD t), (t))
CELL_GUARD_WRAP(SleepAlertable, sleep, DWORD, WINAPI, (DWORD t, BOOL a), (t, a))
// MSVC STL (msvcp140): std::mutex, std::condition_variable, this_thread::sleep_*.
CELL_GUARD_WRAP(StlMutexLock, lock, int, __cdecl, (void* m), (m))
CELL_GUARD_WRAP(StlConditionWait, wait, int, __cdecl, (void* c, void* m), (c, m))
CELL_GUARD_WRAP(StlConditionTimed, wait, int, __cdecl, (void* c, void* m, const void* t), (c, m, t))
CELL_GUARD_WRAP(StlSleep, sleep, void, __cdecl, (const void* t), (t))
CELL_GUARD_WRAP(StlSleepFor, sleep, void, __cdecl, (unsigned long ms), (ms))
// winpthreads (MinGW libstdc++).
CELL_GUARD_WRAP(PthreadLock, lock, int, __cdecl, (void* m), (m))
CELL_GUARD_WRAP(PthreadWait, wait, int, __cdecl, (void* c, void* m), (c, m))
CELL_GUARD_WRAP(PthreadTimed, wait, int, __cdecl, (void* c, void* m, const void* t), (c, m, t))
CELL_GUARD_WRAP(PthreadSleep, sleep, int, __cdecl, (const void* a, void* b), (a, b))
#undef CELL_GUARD_WRAP

struct Hook { const char* name; void* wrapper; void** original; };
#define CELL_GUARD_HOOK(name, tag) {name, reinterpret_cast<void*>(&tag##Wrapper), reinterpret_cast<void**>(&Original<tag##Type>::function)}
const Hook hooks[]{
    CELL_GUARD_HOOK("EnterCriticalSection", EnterCritical), CELL_GUARD_HOOK("AcquireSRWLockExclusive", SrwExclusive),
    CELL_GUARD_HOOK("AcquireSRWLockShared", SrwShared), CELL_GUARD_HOOK("WaitForSingleObject", WaitSingle),
    CELL_GUARD_HOOK("WaitForSingleObjectEx", WaitSingleEx), CELL_GUARD_HOOK("WaitForMultipleObjects", WaitMultiple),
    CELL_GUARD_HOOK("WaitForMultipleObjectsEx", WaitMultipleEx), CELL_GUARD_HOOK("SleepConditionVariableSRW", ConditionSrw),
    CELL_GUARD_HOOK("SleepConditionVariableCS", ConditionCs), CELL_GUARD_HOOK("Sleep", SleepPlain), CELL_GUARD_HOOK("SleepEx", SleepAlertable),
    CELL_GUARD_HOOK("_Mtx_lock", StlMutexLock), CELL_GUARD_HOOK("_Cnd_wait", StlConditionWait), CELL_GUARD_HOOK("_Cnd_timedwait", StlConditionTimed),
    CELL_GUARD_HOOK("_Thrd_sleep", StlSleep), CELL_GUARD_HOOK("_Thrd_sleep_for", StlSleepFor),
    CELL_GUARD_HOOK("pthread_mutex_lock", PthreadLock), CELL_GUARD_HOOK("pthread_cond_wait", PthreadWait),
    CELL_GUARD_HOOK("pthread_cond_timedwait", PthreadTimed), CELL_GUARD_HOOK("nanosleep", PthreadSleep),
};
#undef CELL_GUARD_HOOK

// Rewrites matching entries in this module's import address table.
void patchImports() noexcept {
    HMODULE self{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&patchImports), &self)) return;
    auto* base = reinterpret_cast<unsigned char*>(self);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    const auto& directory = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (!directory.VirtualAddress) return;
    for (auto* import = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + directory.VirtualAddress); import->Name; ++import) {
        if (!import->OriginalFirstThunk) continue;  // names are needed to match
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA*>(base + import->OriginalFirstThunk);
        auto* addresses = reinterpret_cast<IMAGE_THUNK_DATA*>(base + import->FirstThunk);
        for (; names->u1.AddressOfData; ++names, ++addresses) {
            if (IMAGE_SNAP_BY_ORDINAL(names->u1.Ordinal)) continue;
            const auto* byName = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
            for (const auto& hook : hooks) {
                if (std::strcmp(reinterpret_cast<const char*>(byName->Name), hook.name)) continue;
                auto* slot = reinterpret_cast<void**>(&addresses->u1.Function);
                if (*slot == hook.wrapper) break;
                DWORD previous{};
                if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous)) break;
                *hook.original = *slot;
                *slot = hook.wrapper;
                VirtualProtect(slot, sizeof(void*), previous, &previous);
                break;
            }
        }
    }
    FlushInstructionCache(GetCurrentProcess(), nullptr, 0);
}
} // namespace
#endif

namespace {
struct Install {
    Install() noexcept {
#if defined(_WIN32)
        patchImports();
#endif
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
#if defined(_WIN32)
    if (void* p = std::malloc(size ? size : 1)) return p;
#else
    if (void* p = rawAllocate(size)) return p;  // counted once, here
#endif
    throw std::bad_alloc();
}
void* allocateAligned(std::size_t size, std::align_val_t alignment) {
    cell::realtime::note(Violation::allocation, size);
    void* p{};
#if defined(_WIN32)
    p = _aligned_malloc(size ? size : 1, std::size_t(alignment));
#else
    if (rawAlign(&p, std::max(sizeof(void*), std::size_t(alignment)), size) != 0) p = nullptr;
#endif
    if (p) return p;
    throw std::bad_alloc();
}
void release(void* p) noexcept {
    if (!p) return;
    cell::realtime::note(Violation::deallocation);
#if defined(_WIN32)
    std::free(p);
#else
    rawFree(p);
#endif
}
void releaseAligned(void* p) noexcept {
    if (!p) return;
    cell::realtime::note(Violation::deallocation);
#if defined(_WIN32)
    _aligned_free(p);
#else
    rawFree(p);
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

#if defined(__linux__)
// C allocation from code in this binary (via --wrap).
extern "C" {
void* __wrap_malloc(std::size_t size) {
    cell::realtime::note(Violation::allocation, size);
    return __real_malloc(size);
}
void __wrap_free(void* p) {
    if (p) cell::realtime::note(Violation::deallocation);
    __real_free(p);
}
void* __wrap_calloc(std::size_t count, std::size_t size) {
    cell::realtime::note(Violation::allocation, count * size);
    return __real_calloc(count, size);
}
void* __wrap_realloc(void* p, std::size_t size) {
    if (p) cell::realtime::note(Violation::deallocation);
    if (size) cell::realtime::note(Violation::allocation, size);
    return __real_realloc(p, size);
}
int __wrap_posix_memalign(void** out, std::size_t alignment, std::size_t size) {
    cell::realtime::note(Violation::allocation, size);
    return __real_posix_memalign(out, alignment, size);
}
void* __wrap_aligned_alloc(std::size_t alignment, std::size_t size) {
    cell::realtime::note(Violation::allocation, size);
    return __real_aligned_alloc(alignment, size);
}
}
#endif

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
