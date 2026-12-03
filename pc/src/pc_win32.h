/*
 * PC port, Windows build (i686-w64-mingw32): the calls pc_win32.c provides in
 * place of the Linux build's POSIX-only ones (pc/windows/README.md). Included
 * by pc_platform.h. No <windows.h> here: the EE kernel calls the game links
 * against (CreateThread, ExitThread, ... in pc_kernel.c) share Win32 names.
 */
#ifndef PC_WIN32_H
#define PC_WIN32_H
#ifdef _WIN32

#include <stddef.h>
#include <sys/types.h>

/* Cooperative threads (pc_kernel.c, pc_iop_kernel.c): Windows Fibers, the
 * equivalent of makecontext/swapcontext. pc_fiber_self converts the calling
 * host thread once and returns the running fiber. Every fiber of a host
 * thread shares its MXCSR (no FIBER_FLAG_FLOAT_SWITCH), as the ucontexts did. */
void *pc_fiber_self(void);
void *pc_fiber_create(size_t stack_size, void (*entry)(void));
void pc_fiber_switch(void *fiber);
void pc_fiber_delete(void *fiber);

/* ffmpeg / ffprobe (pc_movie.c, pc_audio_mods.c, pc_fbimg.c) in place of
 * fork + dup2 + execvp: the child's C file descriptor k is our fds[k]
 * (-1 = NUL) for k < nfds, descriptors above 2 included (ffmpeg's pipe:3).
 * argv[0] is looked up next to the game's exe first, then on PATH. Returns
 * a process handle in a pid_t, or -1. pc_wait = waitpid (exit code or -1),
 * pc_kill = kill(SIGKILL). */
pid_t pc_spawn(char *const argv[], const int *fds, int nfds);
int pc_wait(pid_t pid);
void pc_kill(pid_t pid);
/* pipe(): binary C descriptors, not inherited (pc_spawn passes them on), 1 MiB */
int pc_pipe(int fds[2]);

/* futex wait / wake (pc_gs.c): WaitOnAddress / WakeByAddressAll */
void pc_futex_wait(volatile unsigned int *addr, unsigned int val);
void pc_futex_wake_all(volatile unsigned int *addr);

/* /proc/self/exe; CPUs this process may run on (sched_getaffinity) */
int pc_exe_path(char *out, size_t size);
int pc_cpu_count(void);
/* the Linux build's gettid(), for logs */
long pc_thread_id(void);

/* fnmatch(pattern, name, 0): * ? and [...] */
int pc_fnmatch(const char *pattern, const char *name);
/* glibc extensions MinGW lacks */
char *strcasestr(const char *haystack, const char *needle);
/* pread() on the ISO (pc_cdvd.c, pc_movie.c): ReadFile at an explicit offset,
 * safe from several threads at once like pread */
ssize_t pc_pread(int fd, void *buf, size_t size, long long offset);
/* setenv(): through the C runtime's environment, which getenv() reads */
int pc_setenv(const char *name, const char *value, int overwrite);

/* a path's last folder separator, '/' or '\', or NULL (strrchr(path, '/') on Linux) */
char *pc_last_sep(const char *path);

/* the save folder's parent when XENO_SAVE_DIR is not set ($XDG_DATA_HOME on Linux) */
#define PC_DATA_HOME_ENV "LOCALAPPDATA"

/* POSIX spellings the platform layer uses: Windows folders have no mode,
 * fnmatch is pc_fnmatch (no flags are used) */
#include <direct.h>
#include <io.h>
#include <sys/stat.h>
#define mkdir(path, ...) _mkdir(path)
#define fnmatch(pattern, name, flags) pc_fnmatch(pattern, name)
#define fsync(fd) _commit(fd)
#define pread pc_pread
#define setenv pc_setenv

#endif /* _WIN32 */
#endif /* PC_WIN32_H */
