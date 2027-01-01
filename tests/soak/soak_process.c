/*
 * Lunivect soak test - what the system says of this process.
 * SPDX-License-Identifier: MIT
 */
#include "soak.h"

#include <stdio.h>
#include <string.h>

#if defined(_WIN32)
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <psapi.h>
#  include <tlhelp32.h>
#  include "bench_vram_win.h"

static double threads_now(void)
{
    const DWORD me = GetCurrentProcessId();
    HANDLE all = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0u);
    THREADENTRY32 e;
    double n = 0.0;
    if (all == INVALID_HANDLE_VALUE) return 0.0;
    memset(&e, 0, sizeof(e));
    e.dwSize = (DWORD)sizeof(e);
    if (Thread32First(all, &e)) {
        do {
            if (e.th32OwnerProcessID == me) n += 1.0;
        } while (Thread32Next(all, &e));
    }
    (void)CloseHandle(all);
    return n;
}

void soak_read_process(const char *adapter, bool software, double out[SOAK_WHAT_COUNT])
{
    PROCESS_MEMORY_COUNTERS_EX m;
    BenchVramInfo v;
    DWORD handles = 0u;
    memset(&m, 0, sizeof(m));
    memset(&v, 0, sizeof(v));
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS *)(void *)&m, (DWORD)sizeof(m))) {
        out[SOAK_PROCESS_BYTES] = (double)m.PrivateUsage;
    }
    (void)GetProcessHandleCount(GetCurrentProcess(), &handles);
    out[SOAK_HANDLES] = (double)handles + (double)GetGuiResources(GetCurrentProcess(), GR_GDIOBJECTS) +
                        (double)GetGuiResources(GetCurrentProcess(), GR_USEROBJECTS);
    out[SOAK_THREADS] = threads_now();
    if (bench_vram_query_process(adapter, software, &v)) out[SOAK_GPU_BYTES] = (double)v.local_usage_bytes + (double)v.nonlocal_usage_bytes;
}

bool soak_own_desktop(void)
{
    /* Never closed: the windows are on it until the process ends, and it goes with the process. */
    HWINSTA station = CreateWindowStationW(NULL, 0u, WINSTA_ALL_ACCESS, NULL);
    HDESK desk;
    if (station == NULL || !SetProcessWindowStation(station)) return false;
    desk = CreateDesktopW(L"LnvSoak", NULL, NULL, 0u, GENERIC_ALL, NULL);
    return desk != NULL && SetThreadDesktop(desk);
}

#else
#  include <dirent.h>
#  include <fcntl.h>
#  include <unistd.h>
#  if defined(__APPLE__)
#    include <mach/mach.h>
#  endif

static double open_files(void)
{
    double n = 0.0;
    int i;
    for (i = 0; i < 4096; ++i) n += fcntl(i, F_GETFD) != -1 ? 1.0 : 0.0;
    return n;
}

#  if defined(__APPLE__)
void soak_read_process(const char *adapter, bool software, double out[SOAK_WHAT_COUNT])
{
    task_vm_info_data_t m;
    mach_msg_type_number_t n = TASK_VM_INFO_COUNT;
    thread_act_array_t list = NULL;
    (void)adapter;
    (void)software;
    memset(&m, 0, sizeof(m));
    if (task_info(mach_task_self(), TASK_VM_INFO, (task_info_t)&m, &n) == KERN_SUCCESS) out[SOAK_PROCESS_BYTES] = (double)m.phys_footprint;
    n = 0u;
    if (task_threads(mach_task_self(), &list, &n) == KERN_SUCCESS) {
        mach_msg_type_number_t i;
        out[SOAK_THREADS] = (double)n;
        for (i = 0u; i < n; ++i) (void)mach_port_deallocate(mach_task_self(), list[i]);
        (void)vm_deallocate(mach_task_self(), (vm_address_t)list, (vm_size_t)(n * sizeof(list[0])));
    }
    out[SOAK_HANDLES] = open_files();
}
#  else
/* A line of /proc/self/status: "VmRSS:     1234 kB". */
static double status_number(const char *text, const char *name)
{
    const char *at = strstr(text, name);
    double v = 0.0;
    if (at == NULL) return 0.0;
    for (at += strlen(name); *at == ' ' || *at == '\t'; ++at) {}
    for (; *at >= '0' && *at <= '9'; ++at) v = v * 10.0 + (double)(*at - '0');
    return v;
}

void soak_read_process(const char *adapter, bool software, double out[SOAK_WHAT_COUNT])
{
    char text[8192];
    FILE *f = fopen("/proc/self/status", "rb");
    size_t n = 0u;
    (void)adapter;
    (void)software;
    if (f != NULL) {
        n = fread(text, 1u, sizeof(text) - 1u, f);
        (void)fclose(f);
    }
    text[n] = '\0';
    /* Without what is mapped from files: the software drivers are a hundred megabytes of code, read in as it is used. */
    out[SOAK_PROCESS_BYTES] = status_number(text, "RssAnon:") * 1024.0;
    out[SOAK_THREADS] = status_number(text, "Threads:");
    out[SOAK_HANDLES] = open_files();
}
#  endif

bool soak_own_desktop(void) { return false; }
#endif
