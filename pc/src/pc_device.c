/*
 * PC port: the hardware the game polls -- vsync and the EE DMAC.
 *
 * A host "device" thread stands in for the PS2's asynchronous hardware:
 *  - every 1/59.94 s it raises a vsync: bumps the field counter that
 *    sceGsSyncV waits on and runs the sceGsSyncVCallback handler (the game's
 *    xglRenderVSyncCallback only counts and reads GIF/VIF1 status);
 *  - in between it polls the DMAC channel registers (mapped as plain memory by
 *    pc_memory.c) and completes any transfer the game started (CHCR.STR set):
 *    the scratchpad->MFIFO copy is done for real, VIF1/GIF transfers are
 *    executed by the graphics emulation (pc_ps2dma.c, pc_vu1.c, pc_gs.c) and
 *    then marked finished;
 *  - at every vsync the displayed frame buffer goes to the window
 *    (pc_video.c), which also reads the keyboard/controller.
 * The game's busy-wait loops on CHCR.STR (xgl_dma.c) and on VSyncCount
 * (xgl_render.c) therefore terminate the way they do on hardware.
 */
#include <pthread.h>
#include <time.h>
#include <unistd.h>

#include "pc_platform.h"

#define REG(a) (*(volatile uint32_t *)(uintptr_t)(a))

#define D_CTRL 0x1000E000u
#define D_STAT 0x1000E010u
#define D_RBSR 0x1000E040u
#define D_RBOR 0x1000E050u
#define CHCR_STR 0x100u
#define CHCR_MOD_MASK 0xCu
#define CHCR_MOD_CHAIN 0x4u

#define GS_CSR 0x12001000u
#define GS_CSR_FINISH 0x2u
#define GS_CSR_VSINT 0x8u
#define GS_CSR_FIELD 0x2000u

static const uint32_t chan_base[10] = {
    0x10008000u, 0x10009000u, 0x1000A000u, 0x1000B000u, 0x1000B400u,
    0x1000C000u, 0x1000C400u, 0x1000C800u, 0x1000D000u, 0x1000D400u,
};

static volatile unsigned int pc_vsync_count;
static int (*volatile pc_vsync_cb)(void);
static pthread_mutex_t vs_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t vs_cond = PTHREAD_COND_INITIALIZER;

void pc_gs_dma(int channel, uint32_t chcr, uint32_t madr, uint32_t qwc, uint32_t tadr);
void pc_gs_mfifo(uint32_t rbor, uint32_t size, uint32_t from, uint32_t to);
void pc_video_present(void);
void pc_video_init(void);

unsigned long long pc_tsc_dma, pc_tsc_present;

/* GS local -> host (sceGsExecStoreImage): the EE thread asks, the device
 * thread brings gs_mem up to date (with the GPU GS it lives on the GPU). */
void gs_sync_local_mem(void);
static volatile int pc_gs_mem_sync_req;

static void gs_mem_sync_service(void)
{
    if (__atomic_load_n(&pc_gs_mem_sync_req, __ATOMIC_ACQUIRE)) {
        gs_sync_local_mem();
        __atomic_store_n(&pc_gs_mem_sync_req, 0, __ATOMIC_RELEASE);
    }
}

/* EE thread: returns once gs_mem holds everything drawn so far (0), or -1
 * when the device thread did not answer within 5 s. */
int pc_gs_mem_sync(void)
{
    struct timespec t0, t;

    __atomic_store_n(&pc_gs_mem_sync_req, 1, __ATOMIC_RELEASE);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (__atomic_load_n(&pc_gs_mem_sync_req, __ATOMIC_ACQUIRE)) {
        struct timespec nap = { 0, 100000 };

        nanosleep(&nap, NULL);
        clock_gettime(CLOCK_MONOTONIC, &t);
        if (t.tv_sec - t0.tv_sec > 5)
            return -1;
    }
    return 0;
}

static void *ps2_ptr(uint32_t addr)
{
    if (addr & 0x80000000u)     /* SPR flag: scratchpad offset */
        return (void *)(uintptr_t)(0x70000000u + (addr & 0x3FF0u));
    return (void *)(uintptr_t)(addr & 0x01FFFFF0u ? addr : addr);
}

static void spr_from_transfer(void)
{
    uint32_t b = chan_base[8];
    uint32_t qwc = REG(b + 0x20), madr = REG(b + 0x10), sadr = REG(b + 0x80) & 0x3FF0u;
    int mfifo = ((REG(D_CTRL) >> 2) & 3) != 0;
    uint32_t i;

    for (i = 0; i < qwc; i++) {
        uint32_t dst = madr;

        if (mfifo)
            dst = REG(D_RBOR) + ((madr - REG(D_RBOR)) & REG(D_RBSR));
        memcpy((void *)(uintptr_t)dst, (void *)(uintptr_t)(0x70000000u + ((sadr + i * 16) & 0x3FF0u)), 16);
        madr = dst + 16;
        if (mfifo)
            madr = REG(D_RBOR) + ((madr - REG(D_RBOR)) & REG(D_RBSR));
    }
    REG(b + 0x10) = madr;
    REG(b + 0x80) = (sadr + qwc * 16) & 0x3FF0u;
    REG(b + 0x20) = 0;
}

static void dmac_poll(void)
{
    /* GIF (2) before VIF1 (1) when both are pending: each frame the render
     * thread starts the draw environment (FRAME of the new draw buffer) on
     * the GIF and right after it the frame's VIF1 packet, whose first draw
     * clears that buffer. On the PS2 the small GIF transfer is done first. */
    static const int order[10] = { 0, 2, 1, 3, 4, 5, 6, 7, 8, 9 };
    extern volatile int pc_gif_reset_request;
    extern void gif_reset_paths(void);
    int k, c;
    int mfd = (REG(D_CTRL) >> 2) & 3;

    if (__atomic_exchange_n(&pc_gif_reset_request, 0, __ATOMIC_ACQ_REL))
        gif_reset_paths();

    for (k = 0; k < 10; k++) {
        uint32_t b = chan_base[c = order[k]];
        uint32_t chcr = REG(b);

        if (!(chcr & CHCR_STR))
            continue;
        if (c == 8) {
            spr_from_transfer();
        } else if (c == 2 && mfd == 3) {
            /* GIF draining the MFIFO ring: catch up with the SPR writer, stay running */
            uint32_t tadr = REG(b + 0x30), end = REG(chan_base[8] + 0x10);

            if (tadr != end) {
                pc_gs_mfifo(REG(D_RBOR), REG(D_RBSR) + 16, tadr, end);
                REG(b + 0x30) = end;
            }
            continue;
        } else if (c <= 2) {
            unsigned long long t0 = __builtin_ia32_rdtsc();
            extern int gs_trace_draws;

            if (gs_trace_draws > 0)
                pc_log("dma ch%d chcr %08x madr %08x qwc %u tadr %08x", c, chcr, REG(b + 0x10), REG(b + 0x20), REG(b + 0x30));
            pc_gs_dma(c, chcr, REG(b + 0x10), REG(b + 0x20), REG(b + 0x30));
            pc_tsc_dma += __builtin_ia32_rdtsc() - t0;
            REG(b + 0x20) = 0;
        }
        REG(b) = chcr & ~CHCR_STR;
        REG(D_STAT) |= 1u << c;
    }
    (void)ps2_ptr;
}

/* One vsync: the displayed frame, GS_CSR, the game's callback, the counter. */
static void raise_vsync(void)
{
    {
        unsigned long long t0 = __builtin_ia32_rdtsc();
        pc_video_present();
        pc_tsc_present += __builtin_ia32_rdtsc() - t0;
    }
    REG(GS_CSR) = (REG(GS_CSR) ^ GS_CSR_FIELD) | GS_CSR_VSINT | GS_CSR_FINISH;
    if (pc_vsync_cb)
        pc_vsync_cb();
    pthread_mutex_lock(&vs_lock);
    pc_vsync_count++;
    pthread_cond_broadcast(&vs_cond);
    pthread_mutex_unlock(&vs_lock);
}

/*
 * Deterministic test mode (pc_det.c): no wall clock. While the EE runs, the
 * DMAC is served as usual (the EE only ever waits for a transfer, so when it
 * finishes does not change what the EE sees). Once the EE waits (no ready
 * thread, a yield in a spin, or sceGsSyncV), everything it started is
 * finished, the IOP settles, and the IOP clock advances to the start of the
 * next field; an IOP answer the idle EE can take stops it early and the EE
 * runs first. At the field boundary the vsync is raised.
 */
static void det_device_loop(void)
{
    extern int pc_iop_det_active(void);
    extern void pc_iop_det_step(uint64_t target, int stop_on_ee);
    extern uint64_t pc_iop_samples;
    extern int pc_kernel_intr_pending(void);
    uint64_t field = 0;

    for (;;) {
        int st;

        while ((st = pc_det_ee_state()) == 0) {
            struct timespec nap = { 0, 20000 };

            dmac_poll();
            gs_mem_sync_service();
            nanosleep(&nap, NULL);
        }
        dmac_poll();            /* twice: GIF drains the MFIFO before SPR fills it */
        dmac_poll();
        gs_mem_sync_service();
        if (pc_iop_det_active()) {
            uint64_t target = pc_det_field_sample(field + 1);

            pc_iop_det_step(0, 0);                      /* settle at the current sample */
            if (st == 1 && pc_kernel_intr_pending()) {
                pc_det_ee_release();
                continue;
            }
            if (pc_iop_samples < target) {
                pc_iop_det_step(target, st == 1);
                if (st == 1 && pc_kernel_intr_pending()) {
                    pc_det_ee_release();
                    continue;
                }
            }
        }
        raise_vsync();
        field++;
        pc_det_count_add(PC_DET_VSYNCS, 1);
        pc_det_ee_release();
    }
}

static void *device_thread(void *arg)
{
    struct timespec next;
    const long field_ns = 16683350;  /* 59.94 Hz */

    (void)arg;
    pc_video_init();
    if (pc_det_on) {
        det_device_loop();
        return NULL;
    }
    clock_gettime(CLOCK_MONOTONIC, &next);
    for (;;) {
        struct timespec now;

        next.tv_nsec += field_ns;
        if (next.tv_nsec >= 1000000000) {
            next.tv_nsec -= 1000000000;
            next.tv_sec++;
        }
        /* poll the DMAC every ~50 us until the next field */
        for (;;) {
            struct timespec nap = { 0, 50000 };

            dmac_poll();
            gs_mem_sync_service();
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (now.tv_sec > next.tv_sec || (now.tv_sec == next.tv_sec && now.tv_nsec >= next.tv_nsec))
                break;
            nanosleep(&nap, NULL);
        }
        dmac_poll();
        raise_vsync();
    }
    return NULL;
}

__attribute__((constructor(102))) static void pc_device_init(void)
{
    pthread_t t;

    if (pthread_create(&t, NULL, device_thread, NULL) != 0)
        pc_log("cannot start the device (vsync/DMAC) thread");
    else
        pthread_detach(t);
}

/* libgraph: waits for the next vsync; returns the field (0 even, 1 odd). */
int sceGsSyncV(int mode)
{
    unsigned int seen;

    (void)mode;
    if (pc_det_on) {            /* lockstep: the device thread raises it once we wait */
        seen = pc_vsync_count;
        while (pc_vsync_count == seen)
            pc_det_ee_wait(2);
        return (int)(pc_vsync_count & 1);
    }
    {
        unsigned long long w0 = pc_ee_wait_begin();

        pthread_mutex_lock(&vs_lock);
        seen = pc_vsync_count;
        while (pc_vsync_count == seen)
            pthread_cond_wait(&vs_cond, &vs_lock);
        seen = pc_vsync_count;
        pthread_mutex_unlock(&vs_lock);
        pc_ee_wait_end(w0);
    }
    return (int)(seen & 1);
}

void *sceGsSyncVCallback(int (*func)(void))
{
    int (*old)(void) = pc_vsync_cb;

    pc_vsync_cb = func;
    return (void *)old;
}

unsigned int pc_vsync_counter(void) { return pc_vsync_count; }
