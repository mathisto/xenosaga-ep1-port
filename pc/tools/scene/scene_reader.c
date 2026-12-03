/*
 * Scene-capture reader (phase 3 spike): a separate 64-bit process that
 * consumes the ring pc/src/pc_scene.c writes (format: pc/src/pc_scene_format.h).
 *
 *   scene_reader <ring name> [-o <dir>] [-t <seconds>] [-poll <us>] [-slow <ms>] [-every <n>]
 *
 * For each tick it copies the snapshot out of its slot (checking the slot's
 * sequence number before and after: a torn copy is dropped), takes the new
 * asset records from the arena, and resolves every reference the snapshot
 * makes: each draw's mesh block and instance, each instance's matrix table
 * (new this tick, or the same as last tick's). It logs one CSV line per
 * tick (latency, bytes, counts, missing references) to <dir>/ticks.csv and,
 * with -o, keeps the raw snapshots (ticks.bin) and assets (assets.bin) for
 * offline analysis (-every n: keep every n-th snapshot only).
 * -slow <ms> sleeps after each tick to show what happens when a reader
 * falls behind. It ends when the writer process is gone or after -t.
 * It writes its pid into the ring header (reader_pid) once attached, which a
 * lockstep writer (XENO_PC_SCENE_LOCKSTEP=1) waits for, and clears it on exit.
 *
 * Linux: POSIX shm. Windows: OpenFileMappingA("Local\\<name>") instead of
 * shm_open/mmap, and the process, clock and sleep calls of Win32; the ring
 * and the stream are the same bytes.
 *
 * Build: cc -O2 -o scene_reader scene_reader.c -lrt
 *        x86_64-w64-mingw32-gcc -O2 -o scene_reader.exe scene_reader.c
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <direct.h>
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

#include "../../src/pc_scene_format.h"

#ifdef _WIN32
static uint64_t now_ns(void)
{
    static LARGE_INTEGER f;
    LARGE_INTEGER c;

    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
}

static HANDLE sleep_timer;

static void sleep_us(unsigned us)
{
    LARGE_INTEGER due;

    if (!sleep_timer)   /* high-resolution waitable timer (Windows 10 1803+), else Sleep */
        sleep_timer = CreateWaitableTimerExW(NULL, NULL, 0x00000002 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */,
                                             TIMER_ALL_ACCESS);
    if (!sleep_timer) {
        Sleep(us / 1000 ? us / 1000 : 1);
        return;
    }
    due.QuadPart = -(LONGLONG)us * 10;
    SetWaitableTimer(sleep_timer, &due, 0, NULL, NULL, FALSE);
    WaitForSingleObject(sleep_timer, INFINITE);
}

static int process_gone(uint32_t pid)
{
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    int gone;

    if (!h)
        return GetLastError() == ERROR_INVALID_PARAMETER;
    gone = WaitForSingleObject(h, 0) == WAIT_OBJECT_0;
    CloseHandle(h);
    return gone;
}

static uint32_t own_pid(void) { return (uint32_t)GetCurrentProcessId(); }

static double cpu_seconds(void)
{
    FILETIME c, e, k, u;
    ULARGE_INTEGER kk, uu;

    GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u);
    kk.LowPart = k.dwLowDateTime;
    kk.HighPart = k.dwHighDateTime;
    uu.LowPart = u.dwLowDateTime;
    uu.HighPart = u.dwHighDateTime;
    return (double)(kk.QuadPart + uu.QuadPart) / 1e7;
}

/* the ring the writer created, mapped whole; NULL until it exists */
static uint8_t *ring_map(const char *name)
{
    char full[512];
    HANDLE h;
    uint8_t *p;

    snprintf(full, sizeof(full), "Local\\%s", name[0] == '/' ? name + 1 : name);
    h = OpenFileMappingA(FILE_MAP_ALL_ACCESS, FALSE, full);
    if (!h)
        return NULL;
    p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    CloseHandle(h);     /* the view keeps the section */
    if (p && memcmp(((ScnRingHeader *)p)->magic, SCN_MAGIC, 8) != 0) {
        UnmapViewOfFile(p);
        p = NULL;
    }
    return p;
}
#define make_dir(d) _mkdir(d)
#else
static uint64_t now_ns(void)
{
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
}

static void sleep_us(unsigned us) { usleep(us); }

static int process_gone(uint32_t pid) { return kill((pid_t)pid, 0) != 0 && errno == ESRCH; }

static uint32_t own_pid(void) { return (uint32_t)getpid(); }

static double cpu_seconds(void)
{
    struct rusage ru;

    getrusage(RUSAGE_SELF, &ru);
    return ru.ru_utime.tv_sec + ru.ru_utime.tv_usec / 1e6 + ru.ru_stime.tv_sec + ru.ru_stime.tv_usec / 1e6;
}

static uint8_t *ring_map(const char *name)
{
    char path[512];
    struct stat st;
    uint8_t *base = NULL;
    int fd;

    snprintf(path, sizeof(path), "%s%s", name[0] == '/' ? "" : "/", name);
    fd = shm_open(path, O_RDWR, 0600);
    if (fd >= 0 && fstat(fd, &st) == 0 && st.st_size >= 4096) {
        base = mmap(NULL, (size_t)st.st_size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (base == MAP_FAILED)
            base = NULL;
        else if (memcmp(((ScnRingHeader *)base)->magic, SCN_MAGIC, 8) != 0) {
            munmap(base, (size_t)st.st_size);
            base = NULL;
        }
    }
    if (fd >= 0)
        close(fd);
    return base;
}
#define make_dir(d) mkdir(d, 0755)
#endif

static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }

/* set of asset keys seen */
#define AS_BITS 20
static uint64_t *akeys;
static uint32_t akinds[1 << AS_BITS];

static void aset_add(uint64_t k, uint32_t kind)
{
    uint32_t i = (uint32_t)(k ^ (k >> 33)) & ((1 << AS_BITS) - 1);

    while (akeys[i] && akeys[i] != k)
        i = (i + 1) & ((1 << AS_BITS) - 1);
    akeys[i] = k;
    akinds[i] = kind;
}

static int aset_has(uint64_t k)
{
    uint32_t i = (uint32_t)(k ^ (k >> 33)) & ((1 << AS_BITS) - 1);

    while (akeys[i]) {
        if (akeys[i] == k)
            return 1;
        i = (i + 1) & ((1 << AS_BITS) - 1);
    }
    return 0;
}

/* matrix tables by hash, one map per consumed tick for the last MT_MAPS
 * ticks: a snapshot's "same" tables are those of the tick it names
 * (delta_base_seq), which is one the reader consumed recently */
#define MT_SLOTS 8192
#ifndef MT_MAPS
#define MT_MAPS 8      /* the writer deltas against a consumed tick up to 7 snapshots back
                          (pc_scene.c PREV_SETS): every tick consumed since must still be held */
#endif
typedef struct { uint64_t h; float *m; uint32_t n; } MT;      /* m is owned by the map */
static MT mt[MT_MAPS][MT_SLOTS];
static uint64_t mt_seq[MT_MAPS];      /* ~0 = unused (set in main) */
static int mt_cur;

static void mt_put(uint64_t h, float *m, uint32_t n)    /* takes ownership of m */
{
    MT *t = mt[mt_cur];
    uint32_t i = (uint32_t)(h ^ (h >> 31)) & (MT_SLOTS - 1);

    while (t[i].h && t[i].h != h)
        i = (i + 1) & (MT_SLOTS - 1);
    if (t[i].h == h) {      /* two instances with the same table */
        free(m);
        return;
    }
    t[i].h = h;
    t[i].m = m;
    t[i].n = n;
}

static MT *mt_get(int which, uint64_t h)
{
    MT *t = mt[which];
    uint32_t i = (uint32_t)(h ^ (h >> 31)) & (MT_SLOTS - 1);

    while (t[i].h) {
        if (t[i].h == h)
            return &t[i];
        i = (i + 1) & (MT_SLOTS - 1);
    }
    return NULL;
}

static int cmp_u64(const void *a, const void *b)
{
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;

    return x < y ? -1 : x > y;
}

int main(int argc, char **argv)
{
    const char *name = NULL, *outdir = NULL;
    double max_secs = 1e9;
    unsigned poll_us = 200, slow_ms = 0, every = 1;
    int i;
    uint8_t *base;
    ScnRingHeader *hdr;
    FILE *csv = NULL, *ftick = NULL, *fasset = NULL;
    uint8_t *buf[2];
    int bcur = 0;
    uint64_t next_seq = 0, arena_pos = 0, t_start;
    uint64_t n_ticks = 0, n_drop = 0, n_torn = 0, n_lapped = 0, bytes_total = 0, asset_total = 0;
    uint64_t miss_mesh = 0, miss_table = 0, miss_inst = 0, miss_base = 0;
    uint64_t *lat = NULL;
    size_t nlat = 0, caplat = 0;
    double cpu0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc)
            outdir = argv[++i];
        else if (!strcmp(argv[i], "-t") && i + 1 < argc)
            max_secs = atof(argv[++i]);
        else if (!strcmp(argv[i], "-poll") && i + 1 < argc)
            poll_us = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-slow") && i + 1 < argc)
            slow_ms = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-every") && i + 1 < argc)
            every = (unsigned)atoi(argv[++i]);
        else
            name = argv[i];
    }
    if (!name) {
        fprintf(stderr, "usage: scene_reader <ring name> [-o dir] [-t s] [-poll us] [-slow ms] [-every n]\n");
        return 2;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    t_start = now_ns();
    /* wait for the writer to create and initialise the ring */
    while ((base = ring_map(name)) == NULL) {
        if (stop || (now_ns() - t_start) / 1e9 > max_secs)
            return 1;
        sleep_us(20000);
    }
    hdr = (ScnRingHeader *)base;
    fprintf(stderr, "scene_reader: ring %s: %u slots x %u bytes, arena %llu bytes, writer pid %u\n", name,
            hdr->slot_count, hdr->slot_size, (unsigned long long)hdr->arena_size, hdr->writer_pid);
    if (hdr->version != SCN_VERSION) {     /* record sizes differ between versions (pc_scene_format.h) */
        fprintf(stderr, "scene_reader: the writer speaks format v%u, this reader v%u: build both from one tree\n",
                hdr->version, SCN_VERSION);
        return 2;
    }
    akeys = calloc(1 << AS_BITS, sizeof(uint64_t));
    for (i = 0; i < MT_MAPS; i++)
        mt_seq[i] = ~0ull;
    buf[0] = malloc(hdr->slot_size);
    buf[1] = malloc(hdr->slot_size);
    if (outdir) {
        char p[1024];

        make_dir(outdir);
        snprintf(p, sizeof(p), "%s/ticks.csv", outdir);
        csv = fopen(p, "wb");
        snprintf(p, sizeof(p), "%s/ticks.bin", outdir);
        ftick = fopen(p, "wb");
        snprintf(p, sizeof(p), "%s/assets.bin", outdir);
        fasset = fopen(p, "wb");
        if (csv)
            fprintf(csv, "seq,tick,game_frame,present,bytes,n_inst,n_draw,n_matrix,tables_sent,tables_reused,assets,asset_bytes,"
                         "latency_ns,ee_hooks_ns,ee_serialize_ns,flush_ns,cnt_parts,cnt_execprog,cnt_progs,cnt_transdata,"
                         "draw_exec_sum,n_miss,miss_mesh,miss_table,miss_inst,n_device,n_raw,entries,culled,dropped_before\n");
    }
    next_seq = hdr->write_seq;     /* start at the next tick */
    arena_pos = hdr->arena_head;
    hdr->reader_arena = arena_pos;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (hdr->version >= 2) {        /* attached: a lockstep writer may publish from here on */
        __atomic_store_n(&hdr->reader_pid, own_pid(), __ATOMIC_RELEASE);
        fprintf(stderr, "scene_reader: format v%u, writer flags %#x%s\n", hdr->version, hdr->writer_flags,
                (hdr->writer_flags & SCN_WRITER_LOCKSTEP) ? " (lockstep)" : "");
    }
    cpu0 = cpu_seconds();

    while (!stop) {
        uint64_t ws = __atomic_load_n(&hdr->write_seq, __ATOMIC_ACQUIRE);
        uint64_t dropped_now = 0;

        if ((now_ns() - t_start) / 1e9 > max_secs)
            break;
        if (ws == next_seq) {
            if (process_gone(hdr->writer_pid))
                break;
            if (poll_us)
                sleep_us(poll_us);
            continue;
        }
        if (ws - next_seq > hdr->slot_count - 1) {     /* fell behind: those slots are gone */
            dropped_now = ws - (hdr->slot_count - 1) - next_seq;
            n_drop += dropped_now;
            next_seq = ws - (hdr->slot_count - 1);
        }
        {
            uint8_t *slot = base + hdr->slots_offset + (next_seq % hdr->slot_count) * (uint64_t)hdr->slot_size;
            ScnSlotHeader sh;
            uint64_t seq_after, t_got;
            uint8_t *b = buf[bcur];
            ScnTickHeader *th;
            uint32_t size;

            memcpy(&sh, slot, sizeof(sh));
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (sh.seq != next_seq) {           /* overwritten already */
                n_torn++;
                next_seq++;
                continue;
            }
            size = sh.size < hdr->slot_size - sizeof(sh) ? sh.size : 0;
            memcpy(b, slot + sizeof(sh), size);
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            seq_after = ((volatile ScnSlotHeader *)slot)->seq;
            t_got = now_ns();
            if (seq_after != next_seq) {
                n_torn++;
                next_seq++;
                continue;
            }
            /* assets up to what this snapshot may name */
            if (sh.arena_head - arena_pos > hdr->arena_size) {
                n_lapped++;
                hdr->resend_request = 1;
                arena_pos = sh.arena_head;
            }
            while (arena_pos < sh.arena_head) {
                uint64_t off = arena_pos % hdr->arena_size;
                ScnAsset a;

                memcpy(&a, base + hdr->arena_offset + off, sizeof(a));
                if (a.kind != SCN_ASSET_PAD) {
                    aset_add(a.key, a.kind);
                    if (fasset)
                        fwrite(base + hdr->arena_offset + off, 1, sizeof(a) + a.size, fasset);
                    asset_total += sizeof(a) + a.size;
                }
                arena_pos += sizeof(a) + a.size;
            }
            hdr->reader_arena = arena_pos;

            /* resolve every reference */
            th = (ScnTickHeader *)b;
            /* matrix tables: copies owned by the map of this tick; a table
             * "same as before" is copied from the map of the tick the writer
             * named; the oldest map is freed */
            mt_cur = (mt_cur + 1) % MT_MAPS;
            {
                uint32_t q;

                for (q = 0; q < MT_SLOTS; q++)
                    free(mt[mt_cur][q].m);
                memset(mt[mt_cur], 0, sizeof(mt[mt_cur]));
                mt_seq[mt_cur] = next_seq;
            }
            {
                const ScnInstance *inst = (const ScnInstance *)(b + th->off_inst);
                const ScnDraw *dr = (const ScnDraw *)(b + th->off_draw);
                const float *mat = (const float *)(b + th->off_matrix);
                uint32_t k, mm = 0, mt_miss = 0, mi = 0, exec_sum = 0;
                int base_map = -1, j;

                for (j = 0; j < MT_MAPS; j++)
                    if (j != mt_cur && mt_seq[j] == th->delta_base_seq)
                        base_map = j;
                for (k = 0; k < th->n_inst; k++) {
                    if (inst[k].matrix_first != ~0u) {
                        size_t nb = (size_t)inst[k].matrix_count * 64;
                        float *m = malloc(nb ? nb : 1);

                        memcpy(m, mat + (size_t)inst[k].matrix_first * 16, nb);
                        mt_put(inst[k].matrix_hash, m, inst[k].matrix_count);
                    } else if (inst[k].matrix_count) {
                        MT *prev = base_map >= 0 ? mt_get(base_map, inst[k].matrix_hash) : NULL;

                        if (prev && prev->m) {
                            float *m = malloc((size_t)prev->n * 64);

                            memcpy(m, prev->m, (size_t)prev->n * 64);
                            mt_put(inst[k].matrix_hash, m, prev->n);
                        } else if (!mt_get(mt_cur, inst[k].matrix_hash)) {
                            mt_miss++;
                            if (base_map < 0 && th->delta_base_seq != ~0ull)
                                miss_base++;    /* the tick it names is no longer held */
                        }
                    }
                }
                for (k = 0; k < th->n_draw; k++) {
                    if (!aset_has(dr[k].mesh_key))
                        mm++;
                    if (dr[k].inst >= th->n_inst)
                        mi++;
                    exec_sum += dr[k].n_exec;
                }
                if (mt_miss)            /* ask for every table next tick */
                    hdr->resend_request |= 2;
                miss_mesh += mm;
                miss_table += mt_miss;
                miss_inst += mi;
                if (csv)
                    fprintf(csv, "%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%llu\n",
                            (unsigned long long)next_seq, th->tick, th->game_frame, th->present, size, th->n_inst, th->n_draw,
                            th->n_matrix, th->matrix_tables_sent, th->matrix_tables_reused, th->assets_sent, th->asset_bytes,
                            (unsigned long long)(t_got - sh.t_publish_ns), (unsigned long long)th->ee_ns_hooks,
                            (unsigned long long)th->ee_ns_serialize,
                            (unsigned long long)(th->t_flush_end_ns - th->t_flush_begin_ns), th->cnt_parts, th->cnt_execprog,
                            th->cnt_progs, th->cnt_transdata, exec_sum, th->n_miss, mm, mt_miss, mi, th->n_device, th->n_raw,
                            th->cnt_entries, th->cnt_culled, (unsigned long long)dropped_now);
            }
            if (ftick && n_ticks % every == 0) {
                fwrite(&sh, sizeof(sh), 1, ftick);
                fwrite(b, 1, size, ftick);
            }
            if (nlat == caplat) {
                caplat = caplat ? caplat * 2 : 4096;
                lat = realloc(lat, caplat * sizeof(*lat));
            }
            lat[nlat++] = t_got - sh.t_publish_ns;
            bytes_total += size;
            n_ticks++;
            bcur ^= 1;
            hdr->reader_seq = next_seq;
            next_seq++;
            if (slow_ms)
                sleep_us(slow_ms * 1000);
        }
    }
    if (hdr->version >= 2)
        __atomic_store_n(&hdr->reader_pid, 0u, __ATOMIC_RELEASE);
    {
        double cpu = cpu_seconds() - cpu0;
        double wall = (now_ns() - t_start) / 1e9;
        FILE *out = stdout;
        char p[1024];

        if (outdir) {
            snprintf(p, sizeof(p), "%s/reader_summary.txt", outdir);
            out = fopen(p, "w");
            if (!out)
                out = stdout;
        }
        qsort(lat, nlat, sizeof(*lat), cmp_u64);
        fprintf(out, "ticks %llu, dropped (overwritten before read) %llu, torn %llu, arena lapped %llu\n",
                (unsigned long long)n_ticks, (unsigned long long)n_drop, (unsigned long long)n_torn, (unsigned long long)n_lapped);
        fprintf(out, "snapshot bytes total %llu (mean %.0f per tick), asset bytes %llu\n", (unsigned long long)bytes_total,
                n_ticks ? (double)bytes_total / n_ticks : 0.0, (unsigned long long)asset_total);
        if (nlat)
            fprintf(out, "latency publish->copied: p50 %.1f us, p90 %.1f us, p99 %.1f us, max %.1f us\n", lat[nlat / 2] / 1e3,
                    lat[nlat * 9 / 10] / 1e3, lat[nlat * 99 / 100] / 1e3, lat[nlat - 1] / 1e3);
        fprintf(out, "unresolved: meshes %llu, matrix tables %llu, instances %llu\n", (unsigned long long)miss_mesh,
                (unsigned long long)miss_table, (unsigned long long)miss_inst);
        fprintf(out, "matrix tables whose delta base was no longer held: %llu\n", (unsigned long long)miss_base);
        fprintf(out, "reader cpu %.3f s over %.1f s wall (%.2f%% of one core), poll %u us, slow %u ms\n", cpu, wall,
                100.0 * cpu / wall, poll_us, slow_ms);
        if (out != stdout)
            fclose(out);
    }
    if (csv)
        fclose(csv);
    if (ftick)
        fclose(ftick);
    if (fasset)
        fclose(fasset);
    return 0;
}
