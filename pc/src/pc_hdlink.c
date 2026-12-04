/*
 * PC port: the HD window link (pc_hdlink_format.h).
 *
 * On when the launcher starts the HD renderer as the game's one window:
 * XENO_PC_HD_WINDOW=1 with XENO_PC_SCENE_CAPTURE=<ring>. Then
 *  - the game's own window is created hidden (pc_video.c) and the HD window
 *    is the one the player sees: its keys arrive here and are merged into
 *    the keyboard state the pad mapping reads (pc_video.c handle_events);
 *  - closing the HD window asks the game to quit, the same way its own
 *    "Quit Game" does (pc_quit_begin: after any save being written);
 *  - a playing movie or the Event Theatre screen is copied here at every
 *    present, so the HD window shows it full size;
 *  - if the renderer never opens the link (30 s) or its process ends, the
 *    link is lost: the game shows its own window again (pc_video.c), so a
 *    renderer that fails never leaves the game running unseen.
 * Windows only (the HD renderer is D3D12); elsewhere nothing here runs.
 */
#include "pc_platform.h"
#include "pc_hdlink_format.h"
#include "pc_movie.h"

#ifdef _WIN32
#include <windows.h>
#include <pthread.h>

void pc_quit_begin(const char *why);   /* pc_video.c */

static HdLink *hl;
static uint8_t *pic;
static unsigned int pic_serial = ~0u;
static volatile int lost;

static void lose(const char *why)
{
    memset((void *)hl->keys, 0, sizeof(hl->keys));  /* none stays held */
    lost = 1;
    pc_log("HD window link: %s; the game shows its own window", why);
}

static void *watch(void *arg)
{
    DWORD t0 = GetTickCount();
    HANDLE rp = NULL;
    uint32_t seen = 0;

    (void)arg;
    for (;;) {
        Sleep(50);
        if (hl->quit_request) {
            pc_quit_begin("HD window closed");
            return NULL;
        }
        if (lost)
            continue;
        if (hl->renderer_pid && hl->renderer_pid != seen) {
            seen = hl->renderer_pid;
            if (rp)
                CloseHandle(rp);
            if (!(rp = OpenProcess(SYNCHRONIZE, FALSE, seen)))
                lose("the HD renderer is not running");
        } else if (rp && WaitForSingleObject(rp, 0) == WAIT_OBJECT_0) {
            lose("the HD renderer exited");
        } else if (!seen && GetTickCount() - t0 > 30000) {
            lose("the HD renderer did not open the link in 30 s");
        }
    }
}

int pc_hdlink_lost(void) { return lost; }

static void at_exit(void)
{
    if (hl)
        hl->game_state = HDL_GAME_EXITED;
}

int pc_hdlink_init(void)
{
    const char *ring = getenv("XENO_PC_SCENE_CAPTURE"), *on = getenv("XENO_PC_HD_WINDOW");
    char name[256];
    HANDLE h;
    pthread_t t;

    if (hl)
        return 1;
    if (!ring || !*ring || !on || strcmp(on, "1") != 0)
        return 0;
    snprintf(name, sizeof(name), "Local\\%s-hd", ring[0] == '/' ? ring + 1 : ring);
    h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, HDL_SIZE, name);
    if (!h) {
        pc_log("HD window link: cannot create %s", name);
        return 0;
    }
    hl = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, HDL_SIZE);
    if (!hl) {
        pc_log("HD window link: cannot map %s", name);
        return 0;
    }
    /* the renderer may have opened it first (it retries); keep what it wrote */
    hl->header_size = sizeof(HdLink);
    hl->total_size = HDL_SIZE;
    hl->version = HDL_VERSION;
    hl->game_pid = (uint32_t)GetCurrentProcessId();
    hl->game_state = HDL_GAME_RUNNING;
    pic = (uint8_t *)hl + HDL_PIC_OFFSET;
    MemoryBarrier();
    hl->magic = HDL_MAGIC;
    atexit(at_exit);
    if (pthread_create(&t, NULL, watch, NULL) == 0)
        pthread_detach(t);
    pc_log("HD window link: %s (the game window stays hidden)", name);
    return 1;
}

int pc_hdlink_on(void) { return hl != NULL; }

void pc_hdlink_keys(uint8_t *keys, int n)
{
    int i;

    if (!hl)
        return;
    if (n > 512)
        n = 512;
    for (i = 0; i < n; i++)
        keys[i] |= hl->keys[i];
}

void pc_hdlink_state(int state)
{
    if (hl)
        hl->game_state = (uint32_t)state;
}

/* the movie's frame into the link, point-sampled down by an integer step when
 * it is larger than the link holds */
static void upload(const uint8_t *rgba, int w, int h)
{
    int step = 1, ow, oh, x, y;

    while ((unsigned)(w / step) > HDL_PIC_MAX_W || (unsigned)(h / step) > HDL_PIC_MAX_H)
        step++;
    ow = w / step;
    oh = h / step;
    hl->pic_seq++;                      /* odd: being written */
    MemoryBarrier();
    if (step == 1) {
        memcpy(pic, rgba, (size_t)w * h * 4);
    } else {
        for (y = 0; y < oh; y++)
            for (x = 0; x < ow; x++)
                memcpy(pic + ((size_t)y * ow + x) * 4, rgba + ((size_t)y * step * w + (size_t)x * step) * 4, 4);
    }
    hl->pic_w = (uint32_t)ow;
    hl->pic_h = (uint32_t)oh;
    hl->pic_frames++;
    MemoryBarrier();
    hl->pic_seq++;
}

void pc_hdlink_frame(void)
{
    double aspect = 4.0 / 3.0;
    int on;

    if (!hl)
        return;
    on = pc_movie_peek(upload, &aspect, &pic_serial);
    if (on)
        hl->pic_aspect = (float)aspect;
    hl->pic_active = (uint32_t)on;
}

#else
int pc_hdlink_init(void) { return 0; }
int pc_hdlink_on(void) { return 0; }
int pc_hdlink_lost(void) { return 0; }
void pc_hdlink_keys(uint8_t *keys, int n) { (void)keys; (void)n; }
void pc_hdlink_state(int state) { (void)state; }
void pc_hdlink_frame(void) {}
#endif
