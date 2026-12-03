/*
 * PC port: the PS2 address windows the game uses as absolute addresses.
 *
 * The game code computes or hard-codes PS2 addresses (documentation/
 * architecture/memory.md): thread stacks at 0x001E5000..0x001F8000, the work
 * area 0x00A80000..0x00C00000, the packet buffers 0x00C00000..0x01000000,
 * upper memory 0x01000000..0x02000000 (EE_RAM_END), the scratchpad at
 * 0x70000000 (SCRATCHPAD_BASE, ~330 uses) and VU0 data memory at 0x11004000
 * (matrix stack, frustum planes). The xgl layer also programs EE hardware
 * registers directly from C (DMAC channels and D_STAT in xgl_dma.c, timer 0,
 * IPU, GIF/VIF status, GS DISPFB2/DISPLAY2/CSR); those pages are mapped as
 * plain memory for now, so writes land and reads return what was written --
 * a DMA started there never completes (CHCR.STR stays set) until step 3
 * emulates the DMAC/GIF/VIF/GS behind them. Instead of rewriting those sites, the PC
 * executable (32-bit, non-PIE, loaded at 0x08048000) maps the same windows at
 * the same addresses before main() runs.
 *
 * Windows: a 32-bit process has its heaps, thread stacks and loader data in
 * 0x00100000..0x02000000 before the first line of our code runs, so the EE
 * RAM window is part of the executable instead: pc/configure.py bases the exe
 * at 0x000F0000 and makes .eeram (below) its first section, which the kernel
 * maps before anything else exists. The other windows are free at that point
 * and are reserved from a TLS callback, before the C runtime starts.
 */
#include <errno.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <sys/mman.h>
#endif

#include "pc_platform.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

static const struct {
    uintptr_t base;
    size_t size;
    const char *what;
} pc_windows[] = {
    { 0x00100000u, 0x01F00000u, "EE RAM window 0x00100000-0x02000000" },
    { 0x10000000u, 0x00010000u, "EE hardware registers (timers, IPU, GIF, VIF, DMAC) - plain RAM" },
    { 0x11000000u, 0x00010000u, "VU0/VU1 micro and data memory" },
    { 0x12000000u, 0x00002000u, "GS privileged registers - plain RAM" },
    { 0x70000000u, 0x00004000u, "scratchpad" },
};

#ifdef _WIN32
/* 0x000F1000..0x02000000: image base + one page of headers up to EE_RAM_END
 * (the linker script asserts the end) */
__asm__(".section .eeram,\"bw\"\n\t.space 0x02000000 - 0x000F1000\n\t.text\n");

static DWORD pc_window_error[sizeof(pc_windows) / sizeof(pc_windows[0])];

static void NTAPI pc_memory_tls(PVOID module, DWORD reason, PVOID reserved)
{
    size_t i;

    (void)module; (void)reserved;
    if (reason != DLL_PROCESS_ATTACH)
        return;
    for (i = 1; i < sizeof(pc_windows) / sizeof(pc_windows[0]); i++)
        if (VirtualAlloc((void *)pc_windows[i].base, pc_windows[i].size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE) !=
            (void *)pc_windows[i].base)
            pc_window_error[i] = GetLastError();
}

/* the first TLS callback (.CRT$XLB sorts before the C runtime's own) */
__attribute__((section(".CRT$XLB"), used)) static const PIMAGE_TLS_CALLBACK pc_memory_tls_callback = pc_memory_tls;

/* XENO_PC_MEMMAP=1: every allocation in the low 2 GB, with module names */
static void pc_memory_map(void)
{
    MEMORY_BASIC_INFORMATION m;
    uintptr_t a = 0x10000;
    void *last = NULL;

    pc_log("memory: address map (allocation bases)");
    while (a < 0x80000000u && VirtualQuery((void *)a, &m, sizeof(m)) == sizeof(m)) {
        if (m.State != MEM_FREE && m.AllocationBase != last) {
            char name[MAX_PATH] = "";
            uintptr_t end = (uintptr_t)m.BaseAddress + m.RegionSize;
            MEMORY_BASIC_INFORMATION n;

            while (end < 0x80000000u && VirtualQuery((void *)end, &n, sizeof(n)) == sizeof(n) &&
                   n.AllocationBase == m.AllocationBase && n.State != MEM_FREE)
                end += n.RegionSize;
            if (m.Type == MEM_IMAGE)
                GetModuleFileNameA((HMODULE)m.AllocationBase, name, sizeof(name));
            pc_log("  %08lx-%08lx %s %s", (unsigned long)(uintptr_t)m.AllocationBase, (unsigned long)end,
                   m.Type == MEM_IMAGE ? "image" : m.Type == MEM_MAPPED ? "mapped" : "private", name);
            last = m.AllocationBase;
        }
        a = (uintptr_t)m.BaseAddress + m.RegionSize;
    }
}

__attribute__((constructor(101))) static void pc_memory_init(void)
{
    size_t i;

    for (i = 0; i < sizeof(pc_windows) / sizeof(pc_windows[0]); i++) {
        MEMORY_BASIC_INFORMATION m;
        int ok = VirtualQuery((void *)pc_windows[i].base, &m, sizeof(m)) == sizeof(m) && m.State == MEM_COMMIT &&
                 (m.Protect & (PAGE_READWRITE | PAGE_WRITECOPY)) &&
                 (uintptr_t)m.BaseAddress + m.RegionSize >= pc_windows[i].base + pc_windows[i].size;

        if (ok && i == 0 && (m.Type != MEM_IMAGE || m.AllocationBase != GetModuleHandleA(NULL)))
            ok = 0;
        if (!ok)
            fprintf(stderr, "[pc] cannot map %s at %p (Windows error %lu)\n", pc_windows[i].what,
                    (void *)pc_windows[i].base, pc_window_error[i]);
    }
    pc_log("memory: EE windows mapped (EE RAM in the exe image at %p)", (void *)GetModuleHandleA(NULL));
    if (getenv("XENO_PC_MEMMAP") && *getenv("XENO_PC_MEMMAP") == '1')
        pc_memory_map();
}
#else
__attribute__((constructor(101))) static void pc_memory_init(void)
{
    size_t i;

    for (i = 0; i < sizeof(pc_windows) / sizeof(pc_windows[0]); i++) {
        void *want = (void *)pc_windows[i].base;
        void *got = mmap(want, pc_windows[i].size, PROT_READ | PROT_WRITE,
                         MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);

        if (got != want) {
            fprintf(stderr, "[pc] cannot map %s at %p (%s)\n", pc_windows[i].what, want,
                    got == MAP_FAILED ? strerror(errno) : "placed elsewhere");
            if (got != MAP_FAILED)
                munmap(got, pc_windows[i].size);
        }
    }
}
#endif
