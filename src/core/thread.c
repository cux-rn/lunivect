/*
 * Lunivect Core - threads and synchronization (Win32 / POSIX).
 * SPDX-License-Identifier: MIT
 */
#include "lunivect/core/thread.h"
#include "lunivect/core/time.h"
#include "thread_internal.h"
#include "os.h"

#include <string.h>

#include <stdio.h>

#if defined(LNV_PLATFORM_WINDOWS)
#  include <process.h>
#elif defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)
#  include <sys/resource.h>
#  include <sys/syscall.h>
#elif defined(LNV_PLATFORM_APPLE)
#  include <pthread/qos.h>
#  include <sys/sysctl.h>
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
void lnv_mutex_destroy(LnvMutex *mutex)
{
    if (mutex != NULL) (void)pthread_mutex_destroy(LNV_PM_(mutex));
}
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
    if (pthread_condattr_setclock(&attr, CLOCK_MONOTONIC) != 0) {
        (void)pthread_condattr_destroy(&attr);
        return LNV_ERR_UNSUPPORTED;
    }
    rc = pthread_cond_init(LNV_PC_(cond), &attr);
    (void)pthread_condattr_destroy(&attr);
    return rc == 0 ? LNV_OK : LNV_ERR_OUT_OF_MEMORY;
#endif
}
void lnv_cond_destroy(LnvCondVar *cond)
{
    if (cond != NULL) (void)pthread_cond_destroy(LNV_PC_(cond));
}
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

/* ==== Semaphore ========================================================================= */

LnvResult lnv_semaphore_init(LnvSemaphore *sem, uint32_t initial_count)
{
    LnvResult r;
    LNV_VERIFY_ARG(sem != NULL);
    r = lnv_mutex_init(&sem->mutex_);
    if (r != LNV_OK) return r;
    r = lnv_cond_init(&sem->cond_);
    if (r != LNV_OK) {
        lnv_mutex_destroy(&sem->mutex_);
        return r;
    }
    sem->count_ = initial_count;
    return LNV_OK;
}

void lnv_semaphore_destroy(LnvSemaphore *sem)
{
    if (sem == NULL) return;
    lnv_cond_destroy(&sem->cond_);
    lnv_mutex_destroy(&sem->mutex_);
}

void lnv_semaphore_post(LnvSemaphore *sem, uint32_t count)
{
    if (count == 0) return;
    lnv_mutex_lock(&sem->mutex_);
    sem->count_ = (UINT32_MAX - sem->count_ < count) ? UINT32_MAX : sem->count_ + count;
    if (count == 1u) lnv_cond_signal(&sem->cond_);
    else lnv_cond_broadcast(&sem->cond_);
    lnv_mutex_unlock(&sem->mutex_);
}

void lnv_semaphore_wait(LnvSemaphore *sem)
{
    lnv_mutex_lock(&sem->mutex_);
    while (sem->count_ == 0) lnv_cond_wait(&sem->cond_, &sem->mutex_);
    sem->count_--;
    lnv_mutex_unlock(&sem->mutex_);
}

bool lnv_semaphore_try_wait(LnvSemaphore *sem)
{
    bool ok;
    lnv_mutex_lock(&sem->mutex_);
    ok = sem->count_ != 0;
    if (ok) sem->count_--;
    lnv_mutex_unlock(&sem->mutex_);
    return ok;
}

LnvResult lnv_semaphore_wait_timeout(LnvSemaphore *sem, int64_t timeout_ns)
{
    int64_t now = lnv_time_now_ns(), deadline;
    if (timeout_ns < 0) timeout_ns = 0;
    deadline = (timeout_ns > INT64_MAX - now) ? INT64_MAX : now + timeout_ns;
    lnv_mutex_lock(&sem->mutex_);
    while (sem->count_ == 0) {
        now = lnv_time_now_ns();
        if (now >= deadline) {
            lnv_mutex_unlock(&sem->mutex_);
            return LNV_ERR_TIMEOUT;
        }
        (void)lnv_cond_wait_timeout(&sem->cond_, &sem->mutex_, deadline - now);
    }
    sem->count_--;
    lnv_mutex_unlock(&sem->mutex_);
    return LNV_OK;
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

static void lnv_thread_mmcss_revert_current_(void);

static unsigned __stdcall lnv_thread_entry_(void *arg)
{
    LnvThread *t = (LnvThread *)arg;
    if (t->name[0] != '\0') lnv_thread_set_current_name(t->name);
    t->fn(t->user);
    /* KI-013: explicitly revert any MMCSS task registered by this thread before exiting. */
    lnv_thread_mmcss_revert_current_();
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

/* MMCSS lives in avrt.dll; load it from System32 only, and only when AUDIO priority is requested. */
typedef HANDLE(WINAPI *LnvAvSetMmThreadFn_)(LPCWSTR, LPDWORD);
typedef BOOL(WINAPI *LnvAvRevertMmThreadFn_)(HANDLE);
static LnvOnce lnv_thread_avrt_once_ = LNV_ONCE_INIT;
static LnvAvSetMmThreadFn_ lnv_thread_avrt_set_;
static LnvAvRevertMmThreadFn_ lnv_thread_avrt_revert_;
static DWORD lnv_thread_mmcss_fls_ = FLS_OUT_OF_INDEXES;
static LNV_THREAD_LOCAL void *lnv_thread_mmcss_task_;

static VOID WINAPI lnv_thread_mmcss_fls_cleanup_(PVOID data)
{
    /* Fallback cleanup for host-created threads that set AUDIO priority and exit without reverting. */
    if (data != NULL && lnv_thread_avrt_revert_ != NULL) {
        (void)lnv_thread_avrt_revert_((HANDLE)data);
    }
}

static void lnv_thread_avrt_load_(void *user)
{
    HMODULE m = LoadLibraryExW(L"avrt.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    LNV_UNUSED(user);
    if (m != NULL) {
        FARPROC set = GetProcAddress(m, "AvSetMmThreadCharacteristicsW");
        FARPROC revert = GetProcAddress(m, "AvRevertMmThreadCharacteristics");
        if (set != NULL && revert != NULL) {
            memcpy(&lnv_thread_avrt_set_, &set, sizeof(lnv_thread_avrt_set_));
            memcpy(&lnv_thread_avrt_revert_, &revert, sizeof(lnv_thread_avrt_revert_));
            lnv_thread_mmcss_fls_ = FlsAlloc(lnv_thread_mmcss_fls_cleanup_);
        }
    }
}

static void lnv_thread_mmcss_revert_current_(void)
{
    if (lnv_thread_mmcss_task_ != NULL) {
        HANDLE task = (HANDLE)lnv_thread_mmcss_task_;
        lnv_thread_mmcss_task_ = NULL;
        if (lnv_thread_mmcss_fls_ != FLS_OUT_OF_INDEXES) {
            (void)FlsSetValue(lnv_thread_mmcss_fls_, NULL);
        }
        if (lnv_thread_avrt_revert_ != NULL) {
            (void)lnv_thread_avrt_revert_(task);
        }
    }
}

LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority)
{
    int level;
    LNV_VERIFY_ARG(priority <= LNV_THREAD_PRIORITY_AUDIO);
    if (priority == LNV_THREAD_PRIORITY_AUDIO) {
        DWORD task_index = 0;
        HANDLE task;
        if (lnv_thread_mmcss_task_ != NULL) return LNV_OK;
        lnv_once(&lnv_thread_avrt_once_, lnv_thread_avrt_load_, NULL);
        if (lnv_thread_avrt_set_ == NULL) return LNV_ERR_UNSUPPORTED;
        task = lnv_thread_avrt_set_(L"Pro Audio", &task_index);
        if (task == NULL) return GetLastError() == ERROR_ACCESS_DENIED ? LNV_ERR_ACCESS_DENIED : LNV_ERR_UNSUPPORTED;
        lnv_thread_mmcss_task_ = task;
        if (lnv_thread_mmcss_fls_ != FLS_OUT_OF_INDEXES) {
            (void)FlsSetValue(lnv_thread_mmcss_fls_, (PVOID)task);
        }
        return LNV_OK;
    }
    lnv_thread_mmcss_revert_current_();
    level = priority == LNV_THREAD_PRIORITY_LOW    ? THREAD_PRIORITY_BELOW_NORMAL
          : priority == LNV_THREAD_PRIORITY_HIGH   ? THREAD_PRIORITY_ABOVE_NORMAL
                                                   : THREAD_PRIORITY_NORMAL;
    return SetThreadPriority(GetCurrentThread(), level) ? LNV_OK : LNV_ERR_ACCESS_DENIED;
}

LnvCpuInfo lnv_cpu_info(void)
{
    LnvCpuInfo info;
    DWORD len = 0;
    info.logical_cores = (uint32_t)GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    if (info.logical_cores == 0) info.logical_cores = 1;
    info.physical_cores = 0;
    if (!GetLogicalProcessorInformationEx(RelationProcessorCore, NULL, &len) &&
        GetLastError() == ERROR_INSUFFICIENT_BUFFER && len != 0) {
        const LnvAllocator *a = lnv_default_allocator();
        unsigned char *buf = (unsigned char *)lnv_alloc(a, len, LNV_ALIGNOF(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX));
        if (buf != NULL) {
            if (GetLogicalProcessorInformationEx(RelationProcessorCore,
                                                 (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(void *)buf, &len)) {
                DWORD off = 0;
                while (off + sizeof(DWORD) * 2u <= len) {
                    const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *e =
                        (const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX *)(const void *)(buf + off);
                    if (e->Size == 0) break;
                    if (e->Relationship == RelationProcessorCore) info.physical_cores++;
                    off += e->Size;
                }
            }
            lnv_free(a, buf, len, LNV_ALIGNOF(SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX));
        }
    }
    return info;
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

#if defined(LNV_PLATFORM_LINUX) || defined(LNV_PLATFORM_ANDROID)

/* Linux nice values are per thread (each thread is a task), which is what we want here. */
static LnvResult lnv_thread_set_nice_(int nice_value)
{
    pid_t tid = (pid_t)syscall(SYS_gettid);
    if (setpriority(PRIO_PROCESS, (id_t)tid, nice_value) == 0) return LNV_OK;
    return (errno == EACCES || errno == EPERM) ? LNV_ERR_ACCESS_DENIED : LNV_ERR_UNSUPPORTED;
}

LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority)
{
    LNV_VERIFY_ARG(priority <= LNV_THREAD_PRIORITY_AUDIO);
#if defined(LNV_PLATFORM_ANDROID)
    /* Values follow android.os.Process: THREAD_PRIORITY_BACKGROUND 10, DISPLAY -4, AUDIO -16. */
    return lnv_thread_set_nice_(priority == LNV_THREAD_PRIORITY_LOW    ? 10
                              : priority == LNV_THREAD_PRIORITY_HIGH   ? -4
                              : priority == LNV_THREAD_PRIORITY_AUDIO  ? -16
                                                                       : 0);
#else
    {
        struct sched_param sp;
        int policy = SCHED_OTHER;
        memset(&sp, 0, sizeof(sp));
        if (priority == LNV_THREAD_PRIORITY_AUDIO) {
            int lo = sched_get_priority_min(SCHED_FIFO), hi = sched_get_priority_max(SCHED_FIFO), rc;
            sp.sched_priority = lo + (hi - lo) / 2;
            rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
            if (rc == 0) return LNV_OK;
            return rc == EPERM ? LNV_ERR_ACCESS_DENIED : LNV_ERR_UNSUPPORTED;
        }
        /* Leaving real-time scheduling needs no privilege. */
        if (pthread_getschedparam(pthread_self(), &policy, &sp) == 0 && policy != SCHED_OTHER) {
            memset(&sp, 0, sizeof(sp));
            (void)pthread_setschedparam(pthread_self(), SCHED_OTHER, &sp);
        }
        return lnv_thread_set_nice_(priority == LNV_THREAD_PRIORITY_LOW    ? 10
                                  : priority == LNV_THREAD_PRIORITY_HIGH   ? -5
                                                                           : 0);
    }
#endif
}

/* Count cores as the CPUs that are first in their own SMT sibling list. */
static uint32_t lnv_cpu_physical_from_sysfs_(void)
{
    long configured = sysconf(_SC_NPROCESSORS_CONF);
    uint32_t cores = 0;
    long cpu;
    if (configured <= 0 || configured > 4096) return 0;
    for (cpu = 0; cpu < configured; ++cpu) {
        char path[96], line[64];
        FILE *f;
        long first = -1;
        (void)snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%ld/topology/thread_siblings_list", cpu);
        f = fopen(path, "r");
        if (f == NULL) continue;   /* offline or not exposed */
        if (fgets(line, (int)sizeof(line), f) != NULL) {
            const char *p = line;
            first = 0;
            if (*p < '0' || *p > '9') first = -1;
            while (*p >= '0' && *p <= '9' && first < 100000) first = first * 10 + (*p++ - '0');
        }
        (void)fclose(f);
        if (first == cpu) cores++;
    }
    return cores;
}

#if defined(LNV_PLATFORM_LINUX)
static bool lnv_cpu_read_small_file_(const char *path, char *buf, size_t cap)
{
    FILE *f;
    size_t n;
    if (cap == 0u) return false;
    buf[0] = '\0';
    f = fopen(path, "r");
    if (f == NULL) return false;
    n = fread(buf, 1u, cap - 1u, f);
    buf[n] = '\0';
    (void)fclose(f);
    return n > 0u;
}

static bool lnv_cpu_parent_cgroup_path_(char *path)
{
    char *slash;
    if (path[0] != '/' || path[1] == '\0') return false;
    slash = strrchr(path, '/');
    if (slash == NULL || slash == path) {
        path[0] = '/';
        path[1] = '\0';
        return true;
    }
    *slash = '\0';
    return true;
}

/* KI-011: read effective cgroup v2/v1 CPU quota limit (0 = unlimited / unavailable). */
static uint32_t lnv_cpu_cgroup_quota_cores_(void)
{
    char proc_buf[4096];
    char v2_rel[256], v1_rel[256];
    uint32_t best = 0u;
    if (!lnv_cpu_read_small_file_("/proc/self/cgroup", proc_buf, sizeof(proc_buf))) return 0u;
    if (!lnv_cpu_parse_proc_self_cgroup_(proc_buf, v2_rel, sizeof(v2_rel), v1_rel, sizeof(v1_rel))) return 0u;

    if (v2_rel[0] == '/') {
        char cur[256];
        memcpy(cur, v2_rel, sizeof(cur));
        for (;;) {
            char path[512], line[128];
            const char *suffix = (cur[0] == '/' && cur[1] == '\0') ? "" : cur;
            (void)snprintf(path, sizeof(path), "/sys/fs/cgroup%s/cpu.max", suffix);
            if (lnv_cpu_read_small_file_(path, line, sizeof(line))) {
                uint32_t lim = lnv_cpu_parse_cgroup_v2_max_(line);
                if (lim > 0u && (best == 0u || lim < best)) best = lim;
            }
            if (!lnv_cpu_parent_cgroup_path_(cur)) break;
        }
    }

    if (v1_rel[0] == '/') {
        static const char *const mounts[] = {"/sys/fs/cgroup/cpu,cpuacct", "/sys/fs/cgroup/cpu"};
        size_t m;
        for (m = 0; m < LNV_ARRAY_COUNT(mounts); ++m) {
            char cur[256];
            memcpy(cur, v1_rel, sizeof(cur));
            for (;;) {
                char qpath[512], ppath[512], qbuf[64], pbuf[64];
                const char *suffix = (cur[0] == '/' && cur[1] == '\0') ? "" : cur;
                (void)snprintf(qpath, sizeof(qpath), "%s%s/cpu.cfs_quota_us", mounts[m], suffix);
                (void)snprintf(ppath, sizeof(ppath), "%s%s/cpu.cfs_period_us", mounts[m], suffix);
                if (lnv_cpu_read_small_file_(qpath, qbuf, sizeof(qbuf)) &&
                    lnv_cpu_read_small_file_(ppath, pbuf, sizeof(pbuf))) {
                    uint32_t lim = lnv_cpu_parse_cgroup_v1_quota_(qbuf, pbuf);
                    if (lim > 0u && (best == 0u || lim < best)) best = lim;
                }
                if (!lnv_cpu_parent_cgroup_path_(cur)) break;
            }
        }
    }
    return best;
}
#endif

LnvCpuInfo lnv_cpu_info(void)
{
    LnvCpuInfo info;
    cpu_set_t set;
    long n = 0;
    CPU_ZERO(&set);
    if (sched_getaffinity(0, sizeof(set), &set) == 0) n = CPU_COUNT(&set);
    if (n <= 0) n = sysconf(_SC_NPROCESSORS_ONLN);
    info.logical_cores = n > 0 ? (uint32_t)n : 1u;
    info.physical_cores = lnv_cpu_physical_from_sysfs_();
#if defined(LNV_PLATFORM_LINUX)
    {
        uint32_t quota_cores = lnv_cpu_cgroup_quota_cores_();
        if (quota_cores > 0u && quota_cores < info.logical_cores) {
            info.logical_cores = quota_cores;
        }
        if (info.physical_cores > info.logical_cores) {
            info.physical_cores = info.logical_cores;
        }
    }
#endif
    return info;
}

#elif defined(LNV_PLATFORM_APPLE)

LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority)
{
    qos_class_t qos;
    int rc;
    LNV_VERIFY_ARG(priority <= LNV_THREAD_PRIORITY_AUDIO);
    switch (priority) {
    case LNV_THREAD_PRIORITY_LOW:    qos = QOS_CLASS_UTILITY; break;
    case LNV_THREAD_PRIORITY_NORMAL: qos = QOS_CLASS_DEFAULT; break;
    case LNV_THREAD_PRIORITY_HIGH:   qos = QOS_CLASS_USER_INITIATED; break;
    case LNV_THREAD_PRIORITY_AUDIO:  qos = QOS_CLASS_USER_INTERACTIVE; break;
    default: return LNV_ERR_INVALID_ARGUMENT;
    }
    rc = pthread_set_qos_class_self_np(qos, 0);
    if (rc == 0) return LNV_OK;
    return rc == EPERM ? LNV_ERR_ACCESS_DENIED : LNV_ERR_UNSUPPORTED;
}

LnvCpuInfo lnv_cpu_info(void)
{
    LnvCpuInfo info;
    int v = 0;
    size_t len = sizeof(v);
    info.logical_cores = (sysctlbyname("hw.logicalcpu", &v, &len, NULL, 0) == 0 && v > 0) ? (uint32_t)v : 1u;
    len = sizeof(v);
    v = 0;
    info.physical_cores = (sysctlbyname("hw.physicalcpu", &v, &len, NULL, 0) == 0 && v > 0) ? (uint32_t)v : 0u;
    return info;
}

#else

LnvResult lnv_thread_set_current_priority(LnvThreadPriority priority)
{
    LNV_VERIFY_ARG(priority <= LNV_THREAD_PRIORITY_AUDIO);
    return LNV_ERR_UNSUPPORTED;
}

LnvCpuInfo lnv_cpu_info(void)
{
    LnvCpuInfo info;
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    info.logical_cores = n > 0 ? (uint32_t)n : 1u;
    info.physical_cores = 0;
    return info;
}

#endif

#endif

LnvResult lnv_thread_create(const LnvAllocator *allocator, LnvThreadFn fn, void *user, const char *name,
                            LnvThread **out_thread)
{
    LnvThread *t;
    if (out_thread != NULL) *out_thread = NULL;
    LNV_VERIFY_ARG(fn != NULL && out_thread != NULL);
    LNV_VERIFY_ARG(allocator == NULL || (allocator->size >= LNV_ALLOCATOR_SIZE_1_0
                                         && allocator->alloc != NULL && allocator->free != NULL));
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

/* ==== cgroup CPU quota parsers (KI-011; compiled on all platforms for unit testing) ==== */

static bool lnv_cpu_is_space_(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static bool lnv_cpu_parse_u64_dec_(const char **pp, uint64_t *out)
{
    const char *p = *pp;
    uint64_t v = 0u;
    bool any = false;
    while (*p == ' ' || *p == '\t') ++p;
    while (*p >= '0' && *p <= '9') {
        uint64_t d = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - d) / 10u) return false;
        v = v * 10u + d;
        any = true;
        ++p;
    }
    if (!any) return false;
    *pp = p;
    *out = v;
    return true;
}

static bool lnv_cpu_at_end_ws_(const char *p)
{
    while (lnv_cpu_is_space_(*p)) ++p;
    return *p == '\0';
}

static uint32_t lnv_cpu_quota_to_cores_(uint64_t quota, uint64_t period)
{
    uint64_t cores;
    if (quota == 0u || period == 0u) return 0u;
    cores = (quota - 1u) / period + 1u;   /* ceil(quota / period), >= 1, overflow-free */
    if (cores > 4096u) cores = 4096u;
    return (uint32_t)cores;
}

uint32_t lnv_cpu_parse_cgroup_v2_max_(const char *text)
{
    const char *p = text;
    uint64_t quota = 0u, period = 0u;
    if (p == NULL) return 0u;
    while (*p == ' ' || *p == '\t') ++p;
    if (strncmp(p, "max", 3u) == 0 && (p[3] == '\0' || lnv_cpu_is_space_(p[3]))) return 0u;
    if (!lnv_cpu_parse_u64_dec_(&p, &quota)) return 0u;
    if (*p != ' ' && *p != '\t') return 0u;
    if (!lnv_cpu_parse_u64_dec_(&p, &period)) return 0u;
    if (!lnv_cpu_at_end_ws_(p)) return 0u;
    return lnv_cpu_quota_to_cores_(quota, period);
}

uint32_t lnv_cpu_parse_cgroup_v1_quota_(const char *quota_text, const char *period_text)
{
    const char *qp = quota_text;
    const char *pp = period_text;
    uint64_t quota = 0u, period = 0u;
    if (qp == NULL || pp == NULL) return 0u;
    while (*qp == ' ' || *qp == '\t') ++qp;
    if (*qp == '-') return 0u;   /* "-1" means unlimited */
    if (!lnv_cpu_parse_u64_dec_(&qp, &quota) || !lnv_cpu_at_end_ws_(qp)) return 0u;
    if (!lnv_cpu_parse_u64_dec_(&pp, &period) || !lnv_cpu_at_end_ws_(pp)) return 0u;
    return lnv_cpu_quota_to_cores_(quota, period);
}

static bool lnv_cpu_cgroup_path_safe_(const char *path, size_t len)
{
    size_t i;
    if (len == 0u || path[0] != '/') return false;
    for (i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)path[i];
        if (c < 0x20u || c == 0x7Fu) return false;
        if (path[i] == '.' && i + 1u < len && path[i + 1u] == '.') {
            bool prev_sep = (i == 0u || path[i - 1u] == '/');
            bool next_sep = (i + 2u == len || path[i + 2u] == '/');
            if (prev_sep && next_sep) return false;
        }
    }
    return true;
}

static bool lnv_cpu_ctrls_has_cpu_(const char *ctrls, size_t len)
{
    size_t i = 0u;
    while (i < len) {
        size_t start = i;
        while (i < len && ctrls[i] != ',') ++i;
        if (i - start == 3u && memcmp(ctrls + start, "cpu", 3u) == 0) return true;
        if (i < len) ++i;
    }
    return false;
}

bool lnv_cpu_parse_proc_self_cgroup_(const char *text, char *out_v2_rel, size_t v2_cap,
                                     char *out_v1_rel, size_t v1_cap)
{
    const char *p = text;
    bool found_v2 = false, found_v1 = false;
    if (out_v2_rel != NULL && v2_cap > 0u) out_v2_rel[0] = '\0';
    if (out_v1_rel != NULL && v1_cap > 0u) out_v1_rel[0] = '\0';
    if (p == NULL) return false;

    while (*p != '\0') {
        const char *line = p;
        const char *eol = p;
        const char *c1, *c2;
        size_t id_len, ctrl_len, path_len;
        while (*eol != '\0' && *eol != '\n') ++eol;
        p = (*eol == '\n') ? (eol + 1) : eol;
        if (eol > line && eol[-1] == '\r') --eol;
        c1 = (const char *)memchr(line, ':', (size_t)(eol - line));
        if (c1 == NULL) continue;
        c2 = (const char *)memchr(c1 + 1, ':', (size_t)(eol - (c1 + 1)));
        if (c2 == NULL) continue;
        id_len = (size_t)(c1 - line);
        ctrl_len = (size_t)(c2 - (c1 + 1));
        path_len = (size_t)(eol - (c2 + 1));
        if (!lnv_cpu_cgroup_path_safe_(c2 + 1, path_len)) continue;

        if (id_len == 1u && line[0] == '0' && ctrl_len == 0u) {
            if (out_v2_rel != NULL && path_len + 1u <= v2_cap) {
                memcpy(out_v2_rel, c2 + 1, path_len);
                out_v2_rel[path_len] = '\0';
                found_v2 = true;
            }
        } else if (lnv_cpu_ctrls_has_cpu_(c1 + 1, ctrl_len)) {
            if (out_v1_rel != NULL && path_len + 1u <= v1_cap) {
                memcpy(out_v1_rel, c2 + 1, path_len);
                out_v1_rel[path_len] = '\0';
                found_v1 = true;
            }
        }
    }
    return found_v2 || found_v1;
}
