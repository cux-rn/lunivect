/*
 * Lunivect Core - threads and synchronization (Win32 / POSIX).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"
#include "os.h"

#include <string.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <process.h>
#elif defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
#  include <sys/syscall.h>
#endif

/* ==== Mutex / condition variable ===================================================== */
#if defined(LNV_PLATFORM_WINDOWS)

LNV_STATIC_ASSERT(sizeof(SRWLOCK) <= sizeof(LnvMutex), "LnvMutex storage too small");
LNV_STATIC_ASSERT(sizeof(CONDITION_VARIABLE) <= sizeof(LnvCondVar), "LnvCondVar storage too small");

#define LNV_SRW_(m) ((SRWLOCK *)(void *)(m)->storage_)
#define LNV_CV_(c) ((CONDITION_VARIABLE *)(void *)(c)->storage_)

LnvResult lnv_mutex_init(LnvMutex *mutex) { InitializeSRWLock(LNV_SRW_(mutex)); return LNV_OK; }
void lnv_mutex_destroy(LnvMutex *mutex) { LNV_UNUSED(mutex); }
void lnv_mutex_lock(LnvMutex *mutex) { AcquireSRWLockExclusive(LNV_SRW_(mutex)); }
bool lnv_mutex_try_lock(LnvMutex *mutex) { return TryAcquireSRWLockExclusive(LNV_SRW_(mutex)) != 0; }
void lnv_mutex_unlock(LnvMutex *mutex) { ReleaseSRWLockExclusive(LNV_SRW_(mutex)); }

LnvResult lnv_cond_init(LnvCondVar *cond) { InitializeConditionVariable(LNV_CV_(cond)); return LNV_OK; }
void lnv_cond_destroy(LnvCondVar *cond) { LNV_UNUSED(cond); }
void lnv_cond_wait(LnvCondVar *cond, LnvMutex *mutex)
{
    (void)SleepConditionVariableSRW(LNV_CV_(cond), LNV_SRW_(mutex), INFINITE, 0);
}
LnvResult lnv_cond_wait_timeout(LnvCondVar *cond, LnvMutex *mutex, int64_t timeout_ns)
{
    DWORD ms;
    if (timeout_ns <= 0) ms = 0;
    else if (timeout_ns >= (int64_t)0xFFFFFFFE * LNV_NS_PER_MS) ms = 0xFFFFFFFEu;
    else ms = (DWORD)((timeout_ns + LNV_NS_PER_MS - 1) / LNV_NS_PER_MS);
    if (SleepConditionVariableSRW(LNV_CV_(cond), LNV_SRW_(mutex), ms, 0)) return LNV_OK;
    return GetLastError() == ERROR_TIMEOUT ? LNV_ERR_TIMEOUT : LNV_OK;
}
void lnv_cond_signal(LnvCondVar *cond) { WakeConditionVariable(LNV_CV_(cond)); }
void lnv_cond_broadcast(LnvCondVar *cond) { WakeAllConditionVariable(LNV_CV_(cond)); }

#else /* POSIX */

LNV_STATIC_ASSERT(sizeof(pthread_mutex_t) <= sizeof(LnvMutex), "LnvMutex storage too small");
LNV_STATIC_ASSERT(sizeof(pthread_cond_t) <= sizeof(LnvCondVar), "LnvCondVar storage too small");

#define LNV_PM_(m) ((pthread_mutex_t *)(void *)(m)->storage_)
#define LNV_PC_(c) ((pthread_cond_t *)(void *)(c)->storage_)

LnvResult lnv_mutex_init(LnvMutex *mutex)
{
    return pthread_mutex_init(LNV_PM_(mutex), NULL) == 0 ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
}
void lnv_mutex_destroy(LnvMutex *mutex) { (void)pthread_mutex_destroy(LNV_PM_(mutex)); }
void lnv_mutex_lock(LnvMutex *mutex)
{
    if (pthread_mutex_lock(LNV_PM_(mutex)) != 0) LNV_PANIC("pthread_mutex_lock failed");
}
bool lnv_mutex_try_lock(LnvMutex *mutex) { return pthread_mutex_trylock(LNV_PM_(mutex)) == 0; }
void lnv_mutex_unlock(LnvMutex *mutex) { (void)pthread_mutex_unlock(LNV_PM_(mutex)); }

LnvResult lnv_cond_init(LnvCondVar *cond)
{
#if defined(LNV_PLATFORM_APPLE)
    return pthread_cond_init(LNV_PC_(cond), NULL) == 0 ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
#else
    pthread_condattr_t attr;
    int rc;
    if (pthread_condattr_init(&attr) != 0) return LNV_ERR_OUT_OF_MEMORY;
    (void)pthread_condattr_setclock(&attr, CLOCK_MONOTONIC);   /* timeouts immune to wall-clock changes */
    rc = pthread_cond_init(LNV_PC_(cond), &attr);
    (void)pthread_condattr_destroy(&attr);
    return rc == 0 ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
#endif
}
void lnv_cond_destroy(LnvCondVar *cond) { (void)pthread_cond_destroy(LNV_PC_(cond)); }
void lnv_cond_wait(LnvCondVar *cond, LnvMutex *mutex) { (void)pthread_cond_wait(LNV_PC_(cond), LNV_PM_(mutex)); }
LnvResult lnv_cond_wait_timeout(LnvCondVar *cond, LnvMutex *mutex, int64_t timeout_ns)
{
    struct timespec ts;
    int rc;
    if (timeout_ns < 0) timeout_ns = 0;
#if defined(LNV_PLATFORM_APPLE)
    ts.tv_sec = (time_t)(timeout_ns / LNV_NS_PER_SEC);
    ts.tv_nsec = (long)(timeout_ns % LNV_NS_PER_SEC);
    rc = pthread_cond_timedwait_relative_np(LNV_PC_(cond), LNV_PM_(mutex), &ts);
#else
    {
        int64_t ns;
        (void)clock_gettime(CLOCK_MONOTONIC, &ts);
        ns = (int64_t)ts.tv_nsec + timeout_ns % LNV_NS_PER_SEC;
        ts.tv_sec += (time_t)(timeout_ns / LNV_NS_PER_SEC + ns / LNV_NS_PER_SEC);
        ts.tv_nsec = (long)(ns % LNV_NS_PER_SEC);
    }
    rc = pthread_cond_timedwait(LNV_PC_(cond), LNV_PM_(mutex), &ts);
#endif
    return rc == ETIMEDOUT ? LNV_ERR_TIMEOUT : LNV_OK;
}
void lnv_cond_signal(LnvCondVar *cond) { (void)pthread_cond_signal(LNV_PC_(cond)); }
void lnv_cond_broadcast(LnvCondVar *cond) { (void)pthread_cond_broadcast(LNV_PC_(cond)); }

#endif

/* ==== Once ============================================================================ */

#define LNV_ONCE_NOT_STARTED 0u
#define LNV_ONCE_RUNNING 1u
#define LNV_ONCE_DONE 2u

void lnv_once(LnvOnce *once, void (*fn)(void *user), void *user)
{
    uint32_t expected = LNV_ONCE_NOT_STARTED;
    if (lnv_atomic_load_u32(&once->state_, LNV_ORDER_ACQUIRE) == LNV_ONCE_DONE) return;
    if (lnv_atomic_cas_u32(&once->state_, &expected, LNV_ONCE_RUNNING, LNV_ORDER_ACQ_REL)) {
        fn(user);
        lnv_atomic_store_u32(&once->state_, LNV_ONCE_DONE, LNV_ORDER_RELEASE);
        return;
    }
    /* Another thread runs fn: wait. Initializers are expected to be short. */
    while (lnv_atomic_load_u32(&once->state_, LNV_ORDER_ACQUIRE) != LNV_ONCE_DONE) lnv_thread_yield();
}

/* ==== Threads ========================================================================== */

#define LNV_THREAD_NAME_MAX 64u

struct LnvThread {
    const LnvAllocator *allocator;
    LnvThreadFn fn;
    void *user;
    char name[LNV_THREAD_NAME_MAX];
#if defined(LNV_PLATFORM_WINDOWS)
    HANDLE handle;
#else
    pthread_t handle;
#endif
};

#if defined(LNV_PLATFORM_WINDOWS)

typedef HRESULT(WINAPI *LnvSetThreadDescriptionFn_)(HANDLE, PCWSTR);

void lnv_thread_set_current_name(const char *name)
{
    /* SetThreadDescription exists on Windows 10 1607+; resolve dynamically to stay loadable elsewhere. */
    static LnvAtomicPtr fn_cache;
    static LnvAtomicU32 resolved;
    LnvSetThreadDescriptionFn_ fn;
    WCHAR wide[LNV_THREAD_NAME_MAX];
    int n;
    if (name == NULL) return;
    if (lnv_atomic_load_u32(&resolved, LNV_ORDER_ACQUIRE) == 0) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        FARPROC p = k32 != NULL ? GetProcAddress(k32, "SetThreadDescription") : NULL;
        void *as_ptr;
        memcpy(&as_ptr, &p, sizeof(as_ptr) < sizeof(p) ? sizeof(as_ptr) : sizeof(p));
        lnv_atomic_store_ptr(&fn_cache, as_ptr, LNV_ORDER_RELEASE);
        lnv_atomic_store_u32(&resolved, 1u, LNV_ORDER_RELEASE);
    }
    {
        void *as_ptr = lnv_atomic_load_ptr(&fn_cache, LNV_ORDER_ACQUIRE);
        if (as_ptr == NULL) return;
        memcpy(&fn, &as_ptr, sizeof(fn));
    }
    n = MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, (int)LNV_THREAD_NAME_MAX);
    if (n <= 0) return;
    wide[LNV_THREAD_NAME_MAX - 1u] = 0;
    (void)fn(GetCurrentThread(), wide);
}

static unsigned __stdcall lnv_thread_entry_(void *arg)
{
    LnvThread *t = (LnvThread *)arg;
    if (t->name[0] != '\0') lnv_thread_set_current_name(t->name);
    t->fn(t->user);
    return 0;
}

uint64_t lnv_thread_current_id(void)
{
    return (uint64_t)GetCurrentThreadId();
}

void lnv_thread_yield(void)
{
    (void)SwitchToThread();
}

#else

void lnv_thread_set_current_name(const char *name)
{
    char buf[16];   /* Linux limits names to 15 bytes + NUL */
    if (name == NULL) return;
#if defined(LNV_PLATFORM_APPLE)
    (void)pthread_setname_np(name);
    LNV_UNUSED(buf);
#elif defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
    {
        size_t n = strlen(name);
        if (n > sizeof(buf) - 1u) n = sizeof(buf) - 1u;
        memcpy(buf, name, n);
        buf[n] = '\0';
    }
    (void)pthread_setname_np(pthread_self(), buf);
#else
    LNV_UNUSED(buf);
#endif
}

static void *lnv_thread_entry_(void *arg)
{
    LnvThread *t = (LnvThread *)arg;
    if (t->name[0] != '\0') lnv_thread_set_current_name(t->name);
    t->fn(t->user);
    return NULL;
}

uint64_t lnv_thread_current_id(void)
{
#if defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
    return (uint64_t)syscall(SYS_gettid);
#elif defined(LNV_PLATFORM_APPLE)
    uint64_t tid = 0;
    (void)pthread_threadid_np(NULL, &tid);
    return tid;
#else
    static LnvAtomicU64 counter;
    static LNV_THREAD_LOCAL uint64_t id;
    if (id == 0) id = lnv_atomic_fetch_add_u64(&counter, 1u, LNV_ORDER_RELAXED) + 1u;
    return id;
#endif
}

void lnv_thread_yield(void)
{
    (void)sched_yield();
}

#endif

LnvResult lnv_thread_create(const LnvAllocator *allocator, LnvThreadFn fn, void *user, const char *name,
                            LnvThread **out_thread)
{
    LnvThread *t;
    LNV_VERIFY_ARG(fn != NULL && out_thread != NULL);
    *out_thread = NULL;
    if (allocator == NULL) allocator = lnv_default_allocator();
    t = (LnvThread *)lnv_alloc(allocator, sizeof(LnvThread), LNV_ALIGNOF(LnvThread));
    if (t == NULL) return LNV_ERR_OUT_OF_MEMORY;
    memset(t, 0, sizeof(*t));
    t->allocator = allocator;
    t->fn = fn;
    t->user = user;
    if (name != NULL) {
        size_t n = strlen(name);
        if (n >= LNV_THREAD_NAME_MAX) n = LNV_THREAD_NAME_MAX - 1u;
        memcpy(t->name, name, n);
        t->name[n] = '\0';
    }
#if defined(LNV_PLATFORM_WINDOWS)
    {
        uintptr_t h = _beginthreadex(NULL, 0, lnv_thread_entry_, t, 0, NULL);
        if (h == 0) {
            lnv_free(allocator, t, sizeof(LnvThread), LNV_ALIGNOF(LnvThread));
            return LNV_ERR_UNSUPPORTED;
        }
        t->handle = (HANDLE)h;
    }
#else
    if (pthread_create(&t->handle, NULL, lnv_thread_entry_, t) != 0) {
        lnv_free(allocator, t, sizeof(LnvThread), LNV_ALIGNOF(LnvThread));
        return LNV_ERR_UNSUPPORTED;
    }
#endif
    *out_thread = t;
    return LNV_OK;
}

void lnv_thread_join(LnvThread *thread)
{
    if (thread == NULL) return;
#if defined(LNV_PLATFORM_WINDOWS)
    (void)WaitForSingleObject(thread->handle, INFINITE);
    (void)CloseHandle(thread->handle);
#else
    (void)pthread_join(thread->handle, NULL);
#endif
    lnv_free(thread->allocator, thread, sizeof(LnvThread), LNV_ALIGNOF(LnvThread));
}
