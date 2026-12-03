/*
 * PC port, Windows build: the OS calls the Linux build makes through POSIX
 * (fork/exec and pipes, ucontext, futex, /proc) done the Win32 way. See
 * pc_win32.h and pc/windows/README.md. Only pc/configure.py --target win32
 * compiles this file.
 */
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc_win32.h"

void pc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Hybrid laptops: run on the discrete GPU (the AppImage's PRIME offload). */
__declspec(dllexport) DWORD NvOptimusEnablement = 1;
__declspec(dllexport) int AmdPowerXpressRequestHighPerformance = 1;

/* Files are binary, as on Linux: open() and fopen() without O_BINARY / "b"
 * (saves, the control file, the PS2 file I/O) would otherwise translate CR
 * LF and stop at ^Z. Before every other constructor that could open one.
 * The game paces vsync with nanosleep (pc_device.c): ask for 1 ms timer
 * ticks instead of the default 15.6 ms. */
__attribute__((constructor(101))) static void pc_win32_init(void)
{
    HMODULE winmm;

    _fmode = _O_BINARY;
    winmm = LoadLibraryA("winmm.dll");
    UINT (WINAPI *begin)(UINT) = winmm ? (UINT (WINAPI *)(UINT))(void *)GetProcAddress(winmm, "timeBeginPeriod") : NULL;

    if (begin)
        begin(1);
    /* a GUI exe started from a console (no redirection) logs there */
    if (GetFileType(GetStdHandle(STD_ERROR_HANDLE)) == FILE_TYPE_UNKNOWN && AttachConsole(ATTACH_PARENT_PROCESS)) {
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
}

/* ---- fibers ---- */

void *pc_fiber_self(void)
{
    if (IsThreadAFiber())
        return GetCurrentFiber();
    return ConvertThreadToFiberEx(NULL, 0);
}

static void CALLBACK fiber_main(void *entry)
{
    ((void (*)(void))entry)();
    /* returning would end the host thread */
    pc_log("fiber entry %p returned", entry);
    abort();
}

void *pc_fiber_create(size_t stack_size, void (*entry)(void))
{
    return CreateFiberEx(64 * 1024, stack_size, 0, fiber_main, (void *)entry);
}

void pc_fiber_switch(void *fiber) { SwitchToFiber(fiber); }
void pc_fiber_delete(void *fiber) { DeleteFiber(fiber); }

/* ---- processes ---- */

/* One command line from argv, quoted the way CommandLineToArgvW reads it
 * (as the launcher's quote_args, pc/launcher/lplat_win32.c). */
static void quote_args(char *const argv[], char *out, size_t size)
{
    size_t k = 0;

    for (int i = 0; argv[i] && k + 4 < size; i++) {
        const char *a = argv[i];
        int q = !*a || strpbrk(a, " \t\"") != NULL;

        if (i)
            out[k++] = ' ';
        if (q)
            out[k++] = '"';
        for (; *a && k + 4 < size; a++) {
            int bs = 0;

            while (*a == '\\') {
                bs++;
                a++;
            }
            if (*a == '"' || (!*a && q))
                bs *= 2;
            while (bs-- > 0 && k + 4 < size)
                out[k++] = '\\';
            if (!*a)
                break;
            if (*a == '"')
                out[k++] = '\\';
            out[k++] = *a;
        }
        if (q)
            out[k++] = '"';
    }
    out[k] = 0;
}

int pc_exe_path(char *out, size_t size)
{
    DWORD n = GetModuleFileNameA(NULL, out, (DWORD)size);

    if (n == 0 || n >= size)
        return -1;
    return (int)n;
}

static CRITICAL_SECTION spawn_lock;

__attribute__((constructor)) static void spawn_lock_init(void) { InitializeCriticalSection(&spawn_lock); }

/* The C runtime's inherited-descriptor block (STARTUPINFO lpReserved2), read
 * by msvcrt and the UCRT alike: int count; count flag bytes; count handles. */
#define CRT_FOPEN 0x01
#define CRT_FPIPE 0x08
#define CRT_FDEV 0x40

pid_t pc_spawn(char *const argv[], const int *fds, int nfds)
{
    SECURITY_ATTRIBUTES sa = { sizeof(sa), NULL, TRUE };
    STARTUPINFOEXA si;
    PROCESS_INFORMATION pi;
    HANDLE nul, child[16], list[16];
    unsigned char block[sizeof(int) + 16 * (1 + sizeof(HANDLE))];
    unsigned char attr_buf[256];
    SIZE_T attr_size = 0;
    char exe[MAX_PATH + 64], *a0 = argv[0];
    static char cmd[32768];
    char *args[64];
    int i, n = nfds < 3 ? 3 : nfds, nlist = 0;
    BOOL ok;

    if (n > 16)
        return -1;
    /* ffmpeg.exe next to xenosaga-game.exe wins over one on PATH */
    if (!strpbrk(a0, "\\/:") && pc_exe_path(exe, MAX_PATH) > 0) {
        char *slash = strrchr(exe, '\\');

        if (slash) {
            snprintf(slash + 1, sizeof(exe) - (size_t)(slash + 1 - exe), "%s.exe", a0);
            if (GetFileAttributesA(exe) != INVALID_FILE_ATTRIBUTES)
                a0 = exe;
        }
    }
    for (i = 0; argv[i] && i < 63; i++)
        args[i] = i ? argv[i] : a0;
    args[i] = NULL;
    nul = CreateFileA("NUL", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
                      NULL);
    memset(block, 0, sizeof(block));
    memcpy(block, &n, sizeof(int));
    for (i = 0; i < n; i++) {
        HANDLE h = i < nfds && fds[i] >= 0 ? (HANDLE)_get_osfhandle(fds[i]) : nul;
        int j;

        /* stderr not given: ours, as a forked child keeps it on Linux */
        if (i == 2 && !(i < nfds && fds[i] >= 0) && GetStdHandle(STD_ERROR_HANDLE) &&
            GetStdHandle(STD_ERROR_HANDLE) != INVALID_HANDLE_VALUE)
            h = GetStdHandle(STD_ERROR_HANDLE);

        child[i] = INVALID_HANDLE_VALUE;
        if (h == INVALID_HANDLE_VALUE || !DuplicateHandle(GetCurrentProcess(), h, GetCurrentProcess(), &child[i], 0,
                                                          TRUE, DUPLICATE_SAME_ACCESS))
            child[i] = INVALID_HANDLE_VALUE;
        block[sizeof(int) + i] = child[i] == INVALID_HANDLE_VALUE ? 0
                                 : CRT_FOPEN | (GetFileType(child[i]) == FILE_TYPE_PIPE ? CRT_FPIPE
                                                : GetFileType(child[i]) == FILE_TYPE_CHAR ? CRT_FDEV : 0);
        memcpy(block + sizeof(int) + n + i * sizeof(HANDLE), &child[i], sizeof(HANDLE));
        for (j = 0; j < nlist && list[j] != child[i]; j++)
            ;
        if (child[i] != INVALID_HANDLE_VALUE && j == nlist)
            list[nlist++] = child[i];
    }
    memset(&si, 0, sizeof(si));
    si.StartupInfo.cb = sizeof(si);
    si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    si.StartupInfo.hStdInput = child[0];
    si.StartupInfo.hStdOutput = child[1];
    si.StartupInfo.hStdError = child[2];
    si.StartupInfo.cbReserved2 = (WORD)(sizeof(int) + n * (1 + sizeof(HANDLE)));
    si.StartupInfo.lpReserved2 = block;
    /* The child inherits only its own handles (as lp_spawn): the game's other
     * pipes (another movie's, a music decoder's) must not stay open in it. */
    InitializeProcThreadAttributeList(NULL, 1, 0, &attr_size);
    si.lpAttributeList = attr_size <= sizeof(attr_buf) ? (LPPROC_THREAD_ATTRIBUTE_LIST)attr_buf : NULL;
    if (si.lpAttributeList &&
        (!InitializeProcThreadAttributeList(si.lpAttributeList, 1, 0, &attr_size) ||
         !UpdateProcThreadAttribute(si.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, list,
                                    (size_t)nlist * sizeof(HANDLE), NULL, NULL)))
        si.lpAttributeList = NULL;
    EnterCriticalSection(&spawn_lock);
    quote_args(args, cmd, sizeof(cmd));
    ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE,
                        CREATE_NO_WINDOW | (si.lpAttributeList ? EXTENDED_STARTUPINFO_PRESENT : 0), NULL, NULL,
                        &si.StartupInfo, &pi);
    LeaveCriticalSection(&spawn_lock);
    if (si.lpAttributeList)
        DeleteProcThreadAttributeList(si.lpAttributeList);
    for (i = 0; i < n; i++)
        if (child[i] != INVALID_HANDLE_VALUE)
            CloseHandle(child[i]);
    CloseHandle(nul);
    if (!ok)
        return -1;
    CloseHandle(pi.hThread);
    return (pid_t)(intptr_t)pi.hProcess;
}

int pc_wait(pid_t pid)
{
    HANDLE h = (HANDLE)(intptr_t)pid;
    DWORD code = (DWORD)-1;

    if (pid <= 0)
        return -1;
    WaitForSingleObject(h, INFINITE);
    if (!GetExitCodeProcess(h, &code))
        code = (DWORD)-1;
    CloseHandle(h);
    return (int)code;
}

void pc_kill(pid_t pid)
{
    if (pid > 0)
        TerminateProcess((HANDLE)(intptr_t)pid, 1);
}

int pc_pipe(int fds[2])
{
    return _pipe(fds, 1 << 20, _O_BINARY | _O_NOINHERIT);
}

/* ---- the rest ---- */

void pc_futex_wait(volatile unsigned int *addr, unsigned int val)
{
    WaitOnAddress((volatile void *)addr, &val, sizeof(val), INFINITE);
}

void pc_futex_wake_all(volatile unsigned int *addr) { WakeByAddressAll((void *)addr); }

int pc_cpu_count(void)
{
    DWORD_PTR proc, sys;
    int n = 0;

    if (!GetProcessAffinityMask(GetCurrentProcess(), &proc, &sys))
        return 1;
    for (; proc; proc &= proc - 1)
        n++;
    return n ? n : 1;
}

long pc_thread_id(void) { return (long)GetCurrentThreadId(); }

int pc_fnmatch(const char *p, const char *s)
{
    for (; *p; p++, s++) {
        if (*p == '*') {
            while (p[1] == '*')
                p++;
            if (!p[1])
                return 0;
            for (; *s; s++)
                if (pc_fnmatch(p + 1, s) == 0)
                    return 0;
            return 1;
        }
        if (!*s)
            return 1;
        if (*p == '[') {
            const char *q = p + 1;
            int neg = *q == '!' || *q == '^', hit = 0;

            if (neg)
                q++;
            for (; *q && (*q != ']' || q == p + 1 + neg); q++) {
                if (q[1] == '-' && q[2] && q[2] != ']') {
                    hit |= (unsigned char)*s >= (unsigned char)q[0] && (unsigned char)*s <= (unsigned char)q[2];
                    q += 2;
                } else
                    hit |= *q == *s;
            }
            if (!*q || hit == neg)
                return 1;
            p = q;
        } else if (*p != '?' && *p != *s)
            return 1;
    }
    return *s != 0;
}

char *strcasestr(const char *h, const char *n)
{
    size_t k = strlen(n);

    for (; *h; h++)
        if (_strnicmp(h, n, k) == 0)
            return (char *)h;
    return k ? NULL : (char *)h;
}

char *pc_last_sep(const char *path)
{
    char *s = strrchr(path, '/'), *b = strrchr(path, '\\');

    return b && (!s || b > s) ? b : s;
}

ssize_t pc_pread(int fd, void *buf, size_t size, long long offset)
{
    HANDLE h = (HANDLE)_get_osfhandle(fd);
    OVERLAPPED o = { 0 };
    DWORD got;

    if (h == INVALID_HANDLE_VALUE) {
        errno = EBADF;
        return -1;
    }
    o.Offset = (DWORD)offset;
    o.OffsetHigh = (DWORD)((unsigned long long)offset >> 32);
    if (!ReadFile(h, buf, (DWORD)size, &got, &o)) {
        if (GetLastError() == ERROR_HANDLE_EOF)
            return 0;
        errno = EIO;
        return -1;
    }
    return got;
}

/* the game calls the PS2 C library's bcopy (m_cam.c), which glibc has and MinGW lacks */
void bcopy(const void *source, void *destination, size_t count)
{
    memmove(destination, source, count);
}

int pc_setenv(const char *name, const char *value, int overwrite)
{
    if (!overwrite && getenv(name))
        return 0;
    return _putenv_s(name, value) ? -1 : 0;
}

#endif /* _WIN32 */
