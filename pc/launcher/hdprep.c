/*
 * The HD package's first-run steps, after the movie and music conversion
 * (convert.c): the HD renderer (xrender.exe next to the launcher) builds,
 * from the player's own disc,
 *
 *   <hd root>/hd-text/c1, c2, c3   the HD text styles (xrender build-text)
 *   <hd root>/hd-tex               the HD texture pack (xrender build-pack --fast)
 *
 * one after the other in a background thread, each writing to a .part
 * folder it renames when done, so a folder that exists is complete. The
 * renderer prints "progress <0..1> <what>" lines, which become the status;
 * its other output goes to the log. <hd root> is the launcher's folder when
 * it is writable, else the data folder.
 *
 * Before each step the launcher checks that <hd root> can be written and
 * that its drive has room (space_check, convert.c); when it does not, the
 * step does not start and the status error says what is needed.
 *
 * hd_gpu_check() runs "xrender gpu-check": whether this PC can run the HD
 * renderer at all (Direct3D 12 feature level 12_0, shader model 6.5).
 */
#include <SDL.h>
#include <stdlib.h>
#include <string.h>

#include "launcher.h"

enum { STEP_TEXT, STEP_TEX, STEP_COUNT };

struct HdPrep {
    char xrender[LP_PATH], iso[LP_PATH], root[LP_PATH], log[LP_PATH];
    int want[STEP_COUNT];
    SDL_mutex *lock;
    SDL_Thread *thread;
    SDL_atomic_t cancel;
    LpProc *proc;               /* the running step (under lock) */
    HdPrepStatus st;
    Uint32 start;
};

static const double weight[STEP_COUNT] = { 0.08, 0.92 };   /* rough shares of the time */

static void hd_path(char *out, size_t n, const char *root, const char *sub)
{
    snprintf(out, n, "%s%c%s", root, LP_SEP, sub);
}

int hdprep_text_ready(const char *root)
{
    static const char *const styles[] = { "c1", "c2", "c3" };
    char p[LP_PATH + 64];

    for (int i = 0; i < 3; i++) {
        snprintf(p, sizeof(p), "%s%chd-text%c%s%clabel.txt", root, LP_SEP, LP_SEP, styles[i], LP_SEP);
        if (!lp_isfile(p))
            return 0;
    }
    return 1;
}

int hdprep_tex_ready(const char *root)
{
    char p[LP_PATH + 64];

    snprintf(p, sizeof(p), "%s%chd-tex%cpack.json", root, LP_SEP, LP_SEP);
    return lp_isfile(p);
}

HdPrep *hdprep_plan(const char *xrender, const char *iso, const char *root, int want_tex, const char *log)
{
    HdPrep *h = calloc(1, sizeof(*h));

    if (!h)
        return NULL;
    snprintf(h->xrender, sizeof(h->xrender), "%s", xrender);
    snprintf(h->iso, sizeof(h->iso), "%s", iso);
    snprintf(h->root, sizeof(h->root), "%s", root);
    snprintf(h->log, sizeof(h->log), "%s", log);
    h->want[STEP_TEXT] = !hdprep_text_ready(root);
    h->want[STEP_TEX] = want_tex && !hdprep_tex_ready(root);
    h->lock = SDL_CreateMutex();
    return h;
}

int hdprep_missing(const HdPrep *h)
{
    return h ? h->want[STEP_TEXT] + h->want[STEP_TEX] : 0;
}

/* Runs one xrender command; 0 when it succeeded. */
static int run_step(HdPrep *h, int step, const char *const argv[])
{
    char line[512];
    LpProc *p = lp_spawn(argv, 0, 1, h->log);
    double base = 0;
    int rc;

    for (int i = 0; i < step; i++)
        base += h->want[i] ? weight[i] : 0;
    if (!p) {
        SDL_LockMutex(h->lock);
        snprintf(h->st.error, sizeof(h->st.error), "Could not start %s.", h->xrender);
        SDL_UnlockMutex(h->lock);
        return -1;
    }
    SDL_LockMutex(h->lock);
    h->proc = p;
    SDL_UnlockMutex(h->lock);
    while (lp_proc_readline(p, line, sizeof(line))) {
        double f;
        int k = 0;

        if (sscanf(line, "progress %lf %n", &f, &k) == 1 && k > 0) {
            double total = 0;

            for (int i = 0; i < STEP_COUNT; i++)
                total += h->want[i] ? weight[i] : 0;
            SDL_LockMutex(h->lock);
            h->st.fraction = total > 0 ? (base + weight[step] * f) / total : f;
            snprintf(h->st.what, sizeof(h->st.what), "%s", line + k);
            SDL_UnlockMutex(h->lock);
        } else if (!strncmp(line, "error ", 6)) {
            SDL_LockMutex(h->lock);
            snprintf(h->st.error, sizeof(h->st.error), "%s", line + 6);
            SDL_UnlockMutex(h->lock);
        }
    }
    SDL_LockMutex(h->lock);
    h->proc = NULL;
    SDL_UnlockMutex(h->lock);
    rc = lp_proc_wait(p);
    if (rc != 0) {
        SDL_LockMutex(h->lock);
        if (!h->st.error[0])
            snprintf(h->st.error, sizeof(h->st.error), "%s ended with code %d.", step == STEP_TEXT ? "The HD text step"
                     : "The HD texture step", rc);
        SDL_UnlockMutex(h->lock);
    }
    return rc;
}

/* Before a step: <root> can be written and its drive has room for what the
 * step writes (launcher.h's measured sizes); else the step does not start. */
static int room_for(HdPrep *h, long long need, const char *what)
{
    char msg[sizeof(h->st.error)];

    if (space_check(h->root, need, what, msg, sizeof(msg)))
        return 1;
    SDL_LockMutex(h->lock);
    snprintf(h->st.error, sizeof(h->st.error), "%s", msg);
    SDL_UnlockMutex(h->lock);
    return 0;
}

static int worker(void *arg)
{
    HdPrep *h = arg;
    char out[LP_PATH + 32];
    int failed = 0;

    if (h->want[STEP_TEXT] && !SDL_AtomicGet(&h->cancel)) {
        const char *argv[] = { h->xrender, "build-text", "--iso", h->iso, "--out", out, NULL };

        hd_path(out, sizeof(out), h->root, "hd-text");
        failed |= !room_for(h, NEED_HD_TEXT, "build the HD text") || run_step(h, STEP_TEXT, argv) != 0;
    }
    if (h->want[STEP_TEX] && !failed && !SDL_AtomicGet(&h->cancel)) {
        const char *argv[] = { h->xrender, "build-pack", "--fast", "--iso", h->iso, "--out", out, NULL };

        hd_path(out, sizeof(out), h->root, "hd-tex");
        failed |= !room_for(h, NEED_HD_TEX, "build the HD texture pack") || run_step(h, STEP_TEX, argv) != 0;
    }
    SDL_LockMutex(h->lock);
    h->st.failed = failed || SDL_AtomicGet(&h->cancel);
    if (!h->st.failed)
        h->st.fraction = 1.0;
    h->st.finished = 1;
    SDL_UnlockMutex(h->lock);
    return 0;
}

void hdprep_start(HdPrep *h)
{
    if (!h || h->thread || !hdprep_missing(h))
        return;
    h->st.started = 1;
    h->start = SDL_GetTicks();
    h->thread = SDL_CreateThread(worker, "hdprep", h);
    if (!h->thread) {
        h->st.finished = h->st.failed = 1;
        snprintf(h->st.error, sizeof(h->st.error), "Could not start a thread.");
    }
}

void hdprep_status(HdPrep *h, HdPrepStatus *s)
{
    memset(s, 0, sizeof(*s));
    if (!h)
        return;
    SDL_LockMutex(h->lock);
    *s = h->st;
    s->seconds = h->thread ? (SDL_GetTicks() - h->start) / 1000 : 0;
    SDL_UnlockMutex(h->lock);
}

void hdprep_free(HdPrep *h)
{
    if (!h)
        return;
    SDL_AtomicSet(&h->cancel, 1);
    SDL_LockMutex(h->lock);
    if (h->proc)
        lp_proc_kill(h->proc);      /* its .part folder stays; the next run resumes or redoes it */
    SDL_UnlockMutex(h->lock);
    if (h->thread)
        SDL_WaitThread(h->thread, NULL);
    SDL_DestroyMutex(h->lock);
    free(h);
}

int hd_gpu_check(const char *xrender, char *msg, size_t n)
{
    const char *argv[] = { xrender, "gpu-check", NULL };
    char line[300];
    LpProc *p = lp_spawn(argv, 0, 1, NULL);
    int rc;

    snprintf(msg, n, "The HD renderer could not be started.");
    if (!p)
        return 0;
    while (lp_proc_readline(p, line, sizeof(line)))
        if (!strncmp(line, "gpu ", 4))
            snprintf(msg, n, "%s", line + (strncmp(line, "gpu ok ", 7) ? (strncmp(line, "gpu fail ", 9) ? 4 : 9) : 7));
    rc = lp_proc_wait(p);
    return rc == 0;
}
