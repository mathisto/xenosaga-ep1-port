/*
 * PC port: deterministic test mode and the game-state tracer.
 *
 * XENO_PC_DETERMINISTIC=1 (off by default) runs the game in lockstep with
 * virtual time instead of the wall clock, so the same scripted input gives
 * the same frames on every run, however busy the host is:
 *
 *  - the device thread (pc_device.c) raises a vsync only when the EE is
 *    waiting for one, or has no ready thread, and every DMA transfer the EE
 *    started is done. The EE never sees a late frame (xglRenderSyncMove's
 *    frame_delta) or a busy path at the second vsync (frame_status);
 *  - the IOP (pc_iop_kernel.c) no longer runs on its own: it settles and
 *    advances its 48 kHz sample clock only when the device thread asks,
 *    while the EE waits, up to the sample where the next field begins
 *    (field k starts at sample k * 800.8). An IOP reply or an IOP -> EE call
 *    stops the advance at its sample so an idle EE answers it before time
 *    moves on;
 *  - the wall-clock inputs become functions of the field count: the RTC
 *    (sceCdReadClock), the movie clock (pc_movie.c), and SDL audio pacing
 *    (no audio device in this mode);
 *  - graphics DMA runs in program order: a transfer the game starts
 *    (xglDmaDirectNormal, xglDmaDirectSrcChain, sceGsPutDrawEnv and the
 *    other GIF uploads of pc_graphics.c) is finished before the game goes on
 *    (PC_DET_DMA_WAIT, pc_prelude.h). Otherwise a GIF and a VIF1 transfer
 *    started between two DMAC polls reach the GS in poll order, not program
 *    order, and a frame now and then differs;
 *  - the displayed frame is taken after the GS has drawn it (pc_video.c).
 *
 * The game's own random generators (xglSRand, sefRandf, the SSD driver's)
 * already start from fixed seeds; glibc rand() is reseeded with 1 here.
 *
 * XENO_PC_DET_TRACE=<file> (with or without the mode) writes, once per game
 * frame (xglRenderSyncMove), hashes of the game's state for comparing runs:
 * EE RAM in 64 KiB chunks, the game's .data/.bss (regions from
 * XENO_PC_DET_RANGES, written by pc/tools/det/det_ranges.py), the
 * scratchpad, VU0 state and the IOP driver's memory, plus counters of the
 * calls that cross a thread boundary. pc/tools/det/det_cmp.py finds the
 * first frame and the symbols where two runs part.
 */
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "pc_platform.h"

#define XXH_INLINE_ALL
#include <xxhash.h>

int pc_det_on;
volatile uint32_t pc_det_count[8];      /* PC_DET_* (pc_platform.h) */

/* ---- lockstep handshake between the EE host thread and the device thread ---- */

static pthread_mutex_t det_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t det_ee_cond = PTHREAD_COND_INITIALIZER;
static volatile int det_ee_state;       /* 0 running, 1 idle (wakes on interrupts), 2 in sceGsSyncV */
static unsigned int det_release_gen;

__attribute__((constructor(101))) static void pc_det_init(void)
{
    const char *d = getenv("XENO_PC_DETERMINISTIC");

    pc_det_on = d && *d == '1';
    if (pc_det_on) {
        srand(1);
        fprintf(stderr, "[pc] deterministic test mode (XENO_PC_DETERMINISTIC=1): lockstep vsync, IOP and "
                        "DMA on virtual time; no audio device\n");
    }
}

/* EE host thread: waits until the device thread releases it. why = 1: no EE
 * thread is ready (interrupts or a vsync wake it); 2: sceGsSyncV (a vsync). */
void pc_det_ee_wait(int why)
{
    unsigned int g;

    pthread_mutex_lock(&det_lock);
    g = det_release_gen;
    __atomic_store_n(&det_ee_state, why, __ATOMIC_RELEASE);
    while (det_release_gen == g)
        pthread_cond_wait(&det_ee_cond, &det_lock);
    pthread_mutex_unlock(&det_lock);
}

/* Device thread: 0 while the EE runs, else why it waits. */
int pc_det_ee_state(void) { return __atomic_load_n(&det_ee_state, __ATOMIC_ACQUIRE); }

/* Device thread: lets the waiting EE run again. */
void pc_det_ee_release(void)
{
    pthread_mutex_lock(&det_lock);
    __atomic_store_n(&det_ee_state, 0, __ATOMIC_RELEASE);
    det_release_gen++;
    pthread_cond_broadcast(&det_ee_cond);
    pthread_mutex_unlock(&det_lock);
}

/* The IOP sample at which field `field` begins: 48000 / 59.94 = 800.8 samples a field. */
uint64_t pc_det_field_sample(uint64_t field) { return field * 4004u / 5u; }

void pc_det_count_add(int which, uint32_t n)
{
    if (which >= 0 && which < 8)
        __atomic_add_fetch(&pc_det_count[which], n, __ATOMIC_RELAXED);
}

/* ---- IOP memory, for the tracer ---- */

#define DET_MAX_IOPMEM 256
static struct { void *p; uint32_t size; } det_iopmem[DET_MAX_IOPMEM];
static int det_n_iopmem;
static pthread_mutex_t det_iopmem_lock = PTHREAD_MUTEX_INITIALIZER;

void pc_det_iopmem(void *p, uint32_t size)
{
    int i;

    pthread_mutex_lock(&det_iopmem_lock);
    if (size) {
        if (det_n_iopmem < DET_MAX_IOPMEM) {
            det_iopmem[det_n_iopmem].p = p;
            det_iopmem[det_n_iopmem].size = size;
            det_n_iopmem++;
        }
    } else {
        for (i = 0; i < det_n_iopmem; i++)
            if (det_iopmem[i].p == p) {
                memmove(&det_iopmem[i], &det_iopmem[i + 1], (det_n_iopmem - i - 1) * sizeof(det_iopmem[0]));
                det_n_iopmem--;
                break;
            }
    }
    pthread_mutex_unlock(&det_iopmem_lock);
}

/* ---- the tracer ---- */

#define DET_CHUNK 65536u
#define DET_MAX_REGIONS 64

typedef struct {
    char name[24];
    uint32_t start, size, nchunks, first;
} DetRegion;

static FILE *det_trace;
static DetRegion det_reg[DET_MAX_REGIONS];
static int det_nreg;
static uint32_t det_nchunks;
static uint64_t *det_hash;
static int det_trace_every = 1;

static void det_add_region(const char *name, uint32_t start, uint32_t size)
{
    DetRegion *r;

    if (det_nreg >= DET_MAX_REGIONS || !size)
        return;
    r = &det_reg[det_nreg++];
    snprintf(r->name, sizeof(r->name), "%s", name);
    r->start = start;
    r->size = size;
    r->nchunks = (size + DET_CHUNK - 1) / DET_CHUNK;
    r->first = det_nchunks;
    det_nchunks += r->nchunks;
}

static void det_trace_open(void)
{
    static int done;
    const char *path = getenv("XENO_PC_DET_TRACE"), *ranges = getenv("XENO_PC_DET_RANGES");
    uint32_t magic = 0x31544544u, i;     /* "DET1" */

    if (done)
        return;
    done = 1;
    if (!path || !*path)
        return;
    if (getenv("XENO_PC_DET_TRACE_EVERY") && atoi(getenv("XENO_PC_DET_TRACE_EVERY")) > 0)
        det_trace_every = atoi(getenv("XENO_PC_DET_TRACE_EVERY"));
    det_add_region("eeram", 0x00100000u, 0x01F00000u);
    det_add_region("scratchpad", 0x70000000u, 0x4000u);
    det_add_region("vumem", 0x11000000u, 0x10000u);
    det_add_region("pc_vu0", (uint32_t)(uintptr_t)&pc_vu0, (uint32_t)sizeof(pc_vu0));
    if (ranges && *ranges) {
        FILE *f = fopen(ranges, "r");
        char line[256], name[64];
        unsigned int start, size;

        if (!f)
            pc_log("det trace: cannot read XENO_PC_DET_RANGES=%s", ranges);
        while (f && fgets(line, sizeof(line), f))
            if (sscanf(line, "%63s %x %x", name, &start, &size) == 3)
                det_add_region(name, start, size);
        if (f)
            fclose(f);
    }
    det_hash = calloc(det_nchunks + 1, sizeof(uint64_t));
    det_trace = fopen(path, "wb");
    if (!det_trace || !det_hash) {
        pc_log("det trace: cannot write %s", path);
        det_trace = NULL;
        return;
    }
    fwrite(&magic, 4, 1, det_trace);
    fwrite(&det_nreg, 4, 1, det_trace);
    for (i = 0; i < (uint32_t)det_nreg; i++)
        fwrite(&det_reg[i], sizeof(DetRegion), 1, det_trace);
    pc_log("det trace: %d regions, %u chunks of 64 KiB, to %s (every %d frames)", det_nreg, det_nchunks, path,
           det_trace_every);
}

/* EE render thread, xglRenderSyncMove: one record per game frame. */
void pc_det_frame(uint32_t game_frame, uint32_t vsyncs_seen)
{
    extern unsigned int pc_vsync_counter(void);
    extern uint64_t pc_iop_samples;
    struct {
        uint32_t magic, frame, vsync, vsyncs_seen;
        uint64_t iop_samples;
        uint32_t count[8];
    } rec;
    int i;

    det_trace_open();
    if (!det_trace)
        return;
    {
        /* XENO_PC_DET_DUMP=<dir> with XENO_PC_DET_DUMP_FRAMES=a,b,...: the
         * regions' raw bytes at those frames, for byte-level comparison */
        static const char *dir, *list;
        const char *p;

        if (!dir) {
            dir = getenv("XENO_PC_DET_DUMP") ? getenv("XENO_PC_DET_DUMP") : "";
            list = getenv("XENO_PC_DET_DUMP_FRAMES") ? getenv("XENO_PC_DET_DUMP_FRAMES") : "";
        }
        for (p = *dir ? list : ""; *p; p = strchr(p, ',') ? strchr(p, ',') + 1 : "")
            if ((uint32_t)strtoul(p, NULL, 10) == game_frame) {
                char path[4096];
                FILE *f;

                for (i = 0; i < det_nreg; i++) {
                    snprintf(path, sizeof(path), "%s/f%05u_%s.bin", dir, game_frame, det_reg[i].name);
                    if ((f = fopen(path, "wb")) != NULL) {
                        fwrite((const void *)(uintptr_t)det_reg[i].start, 1, det_reg[i].size, f);
                        fclose(f);
                    }
                }
                break;
            }
    }
    if (game_frame % det_trace_every)
        return;
    for (i = 0; i < det_nreg; i++) {
        const DetRegion *r = &det_reg[i];
        uint32_t k;

        for (k = 0; k < r->nchunks; k++) {
            uint32_t off = k * DET_CHUNK, n = r->size - off < DET_CHUNK ? r->size - off : DET_CHUNK;

            det_hash[r->first + k] = XXH3_64bits((const void *)(uintptr_t)(r->start + off), n);
        }
    }
    {
        XXH3_state_t *st = XXH3_createState();

        XXH3_64bits_reset(st);
        pthread_mutex_lock(&det_iopmem_lock);
        for (i = 0; i < det_n_iopmem; i++)
            XXH3_64bits_update(st, det_iopmem[i].p, det_iopmem[i].size);
        pthread_mutex_unlock(&det_iopmem_lock);
        det_hash[det_nchunks] = XXH3_64bits_digest(st);
        XXH3_freeState(st);
    }
    rec.magic = 0x4D415246u;    /* "FRAM" */
    rec.frame = game_frame;
    rec.vsync = pc_vsync_counter();
    rec.vsyncs_seen = vsyncs_seen;
    rec.iop_samples = __atomic_load_n(&pc_iop_samples, __ATOMIC_RELAXED);
    for (i = 0; i < 8; i++)
        rec.count[i] = pc_det_count[i];
    fwrite(&rec, sizeof(rec), 1, det_trace);
    fwrite(det_hash, sizeof(uint64_t), det_nchunks + 1, det_trace);
    if (game_frame % 300 == 0)
        fflush(det_trace);
}
