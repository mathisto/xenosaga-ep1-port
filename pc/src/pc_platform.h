/*
 * PC port platform layer (pc/src): shared helpers.
 *
 * These files implement, or stub, everything the game code expects from the
 * Sony SDK, the EE kernel and newlib. They are compiled as ordinary host C
 * (no -malign-double, no EE `long` rewrite), so any structure shared with
 * game code must be declared here with explicit-width members only.
 *
 * Stub convention: PC_STUB() logs the function name to stderr the first time
 * it is called (every time with XENO_PC_TRACE=1) and the function returns a
 * value that lets the caller continue (usually 0 or "success").
 */
#ifndef PC_PLATFORM_H
#define PC_PLATFORM_H

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>

/* threads the port creates start with IEEE floats (pc_fpu.c) */
int pc_pthread_create(pthread_t *restrict t, const pthread_attr_t *restrict attr,
                      void *(*fn)(void *), void *restrict arg);
#define pthread_create pc_pthread_create

#ifdef _WIN32
#include "pc_win32.h"
#else
#define PC_DATA_HOME_ENV "XDG_DATA_HOME"
/* a path's last folder separator (Windows: '\' too), or NULL */
#define pc_last_sep(path) strrchr(path, '/')
#endif

#include "pc_ps2.h"

extern int pc_trace;
void pc_stub_hit(const char *subsystem, const char *func, int *once);
void pc_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#define PC_STUB(subsystem) do { static int _pc_once; pc_stub_hit(subsystem, __func__, &_pc_once); } while (0)

/* The overlay the game last "loaded" (1, 2, 10, 11, 12; 0 = none): MAIN calls
 * into an overlay address dispatch on it (build-pc/ovl/ovl_thunks.S). */
extern int pc_ovl_current;

/* Host directory with the extracted disc (XENO_GAME_DIR, default
 * game/extracted-iso) and optional raw image for sector reads (XENO_ISO). */
const char *pc_game_dir(void);
const char *pc_iso_path(void);

/* Deterministic test mode (XENO_PC_DETERMINISTIC=1, pc_det.c): lockstep on
 * virtual time. pc_det_on is set before any other constructor runs. */
extern int pc_det_on;
enum {                                  /* counters in the state trace (XENO_PC_DET_TRACE) */
    PC_DET_CD_READS, PC_DET_CD_SECTORS, PC_DET_IOP_CALLS, PC_DET_EE_CALLS,
    PC_DET_IOP_REPLIES, PC_DET_VSYNCS, PC_DET_MOVIE_FRAMES, PC_DET_YIELD_WAITS
};
void pc_det_count_add(int which, uint32_t n);
void pc_det_ee_wait(int why);           /* EE host thread: 1 idle, 2 sceGsSyncV */
/* XENO_PC_EE_STATS=<file> (pc_kernel.c): the EE host thread brackets each wait
 * (idle, sceGsSyncV) with these; at exit the file gets one line per game frame
 * with the time the EE spent working in it. begin returns 0 when stats are off. */
unsigned long long pc_ee_wait_begin(void);
void pc_ee_wait_end(unsigned long long t0);
int pc_det_ee_state(void);              /* device thread: 0 = the EE is running */
void pc_det_ee_release(void);
uint64_t pc_det_field_sample(uint64_t field);
void pc_det_iopmem(void *p, uint32_t size);     /* size 0 = freed */

/* 128-bit game value passed by value (mode(TI) quadword on the EE). */
typedef pc_v4u pc_quad;

#endif /* PC_PLATFORM_H */
