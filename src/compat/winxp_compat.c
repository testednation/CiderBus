/**
 * @file winxp_compat.c
 * @brief Windows XP SP3 (NT 5.1 x86 / NT 5.2 x64) runtime compatibility shim.
 *
 * MinGW-w64's static libwinpthread references __imp_GetTickCount64 (Vista+).
 * Defining the import pointer here resolves GetTickCount64 dynamically on
 * Vista+ and falls back to a monotonic 64-bit wrapper around GetTickCount()
 * on Windows XP, eliminating any hard KERNEL32.dll import on GetTickCount64.
 */

#if defined(_WIN32) && defined(__MINGW32__)

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

typedef ULONGLONG (WINAPI *PFN_GetTickCount64)(void);

static volatile LONG      g_tick_lock = 0;
static DWORD              g_last_tick = 0;
static ULONGLONG          g_high_bits = 0;
static PFN_GetTickCount64 g_native_gtc64 = NULL;
static volatile LONG      g_gtc64_init = 0;

static ULONGLONG WINAPI idevice_xp_GetTickCount64(void) {
    if (InterlockedCompareExchange(&g_gtc64_init, 0, 0) == 0) {
        HMODULE k32 = GetModuleHandleA("kernel32.dll");
        if (k32) {
            g_native_gtc64 = (PFN_GetTickCount64)(void*)GetProcAddress(k32, "GetTickCount64");
        }
        InterlockedExchange(&g_gtc64_init, 1);
    }
    if (g_native_gtc64) {
        return g_native_gtc64();
    }

    /* Spinlock-guarded 64-bit monotonic extension of 32-bit GetTickCount() */
    while (InterlockedCompareExchange(&g_tick_lock, 1, 0) != 0) {
        Sleep(0);
    }
    DWORD now = GetTickCount();
    if (now < g_last_tick) {
        g_high_bits += (1ULL << 32);
    }
    g_last_tick = now;
    ULONGLONG result = g_high_bits | (ULONGLONG)now;
    InterlockedExchange(&g_tick_lock, 0);
    return result;
}

#if defined(_M_IX86) || defined(__i386__)
PFN_GetTickCount64 __imp__GetTickCount64_shim __asm__("__imp__GetTickCount64@0") =
    idevice_xp_GetTickCount64;
#elif defined(_M_X64) || defined(__x86_64__)
PFN_GetTickCount64 __imp_GetTickCount64_shim __asm__("__imp_GetTickCount64") =
    idevice_xp_GetTickCount64;
#endif

#endif /* _WIN32 && __MINGW32__ */
