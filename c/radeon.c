#include <stdint.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

static uint64_t ticks(FILETIME t) {
    return ((uint64_t)t.dwHighDateTime << 32) | t.dwLowDateTime;
}
#endif

/* Milliseconds of process CPU time, or -1 without the AMD D3D12 driver.
   Only look for an already loaded module. Never load a driver to probe it. */
int64_t bv_radeon_cpu_ms(void) {
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (GetModuleHandleW(L"amdxc64.dll") &&
        GetProcessTimes(GetCurrentProcess(), &created, &exited, &kernel, &user))
        return (int64_t)((ticks(kernel) + ticks(user)) / 10000);
#endif
    return -1;
}
