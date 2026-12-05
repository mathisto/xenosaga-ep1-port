/*
 * Xenosaga Episode I PC port: the settings launcher (pc/launcher/README.md).
 * Shared declarations of its parts: disc.c (the disc image), convert.c (the
 * first-run conversion), lplat_posix.c / lplat_win32.c (the OS), launcher.c
 * (the window).
 */
#ifndef LAUNCHER_H
#define LAUNCHER_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#define LP_PATH 1024

#ifdef _WIN32
#define LP_SEP '\\'
#define lp_fseek _fseeki64
#else
#define LP_SEP '/'
#define lp_fseek fseeko
#endif

/* ---- lplat_*.c ---- */
const char *lp_home(void);
void lp_config_dir(char *out, size_t size);         /* default settings folder */
void lp_data_dir(char *out, size_t size);           /* default saves/extracted-files folder */
void lp_exe_dir(char *out, size_t size);            /* folder of the launcher itself */
int lp_mkdirs(const char *path);                    /* 0 = ok */
int lp_isfile(const char *path);
int lp_isdir(const char *path);
long long lp_filesize(const char *path);
int lp_replace(const char *from, const char *to);   /* 0 = ok */
int lp_remove(const char *path);
int lp_cpus(void);
void lp_setenv(const char *name, const char *value);    /* NULL value unsets */
int lp_writable_dir(const char *path);
/* Bytes this user may still write on the drive that holds path (or its
 * nearest existing parent folder); -1 when it cannot be read. */
long long lp_free_space(const char *path);

typedef struct LpProc LpProc;
/* Starts argv[0] (searched on PATH); stdin / stdout become pipes when asked,
 * stderr is appended to err_log (or discarded when NULL). */
LpProc *lp_spawn(const char *const argv[], int pipe_in, int pipe_out, const char *err_log);
int lp_proc_write(LpProc *p, const void *data, size_t n);   /* 0 on a broken pipe */
void lp_proc_close_in(LpProc *p);
int lp_proc_readline(LpProc *p, char *buf, size_t size);    /* 0 at the end */
int lp_proc_wait(LpProc *p);                                /* exit code; frees p */
void lp_proc_kill(LpProc *p);
/* Runs the program in argv in place of the launcher (Windows: starts it and
 * waits); returns only on failure. */
int lp_exec(const char *const argv[]);

typedef struct LpDirEnt {
    char name[256];
    int is_dir;
} LpDirEnt;
int lp_list_dir(const char *dir, LpDirEnt **out);   /* sorted: folders first; -1 when unreadable */
int lp_roots(LpDirEnt **out);                       /* places to start browsing from */

/* ---- disc.c ---- */
enum { MEDIA_MOVIE, MEDIA_STREAM_STEREO, MEDIA_STREAM_MONO, MEDIA_MOVIE_IPU };

typedef struct DiscFile {
    char name[64];          /* PROLOGUE, s195001, gameover */
    uint64_t offset;        /* bytes from the start of the image */
    uint32_t size;
    int kind;
} DiscFile;

typedef struct Disc {
    FILE *f;
    char path[LP_PATH];
    int layers;
    uint32_t base[2], root[2], root_size[2];
} Disc;

int disc_open(Disc *d, const char *path, char *err, size_t errsize);  /* 0 = ok and it is the game */
/* SHA-256 of the six EE files against config/originals.json; 0 = the retail NTSC-U disc. */
int disc_verify(Disc *d, char *err, size_t errsize);
void disc_close(Disc *d);
int disc_read(Disc *d, uint64_t offset, void *buf, size_t n);         /* 0 = ok */
/* Copies SYSTEM.CNF, SLUS_204.69, OV*.OVL and IOP/ into out_dir. */
int disc_extract_loose(Disc *d, const char *out_dir, char *err, size_t errsize);
int disc_media(Disc *d, DiscFile **out);    /* movies and streams; count, or -1 */

/* ---- convert.c ---- */
typedef struct Conv Conv;
/* Plans the conversion of the disc's movies and streams into
 * <mods>/Original/{movies,music}; jobs whose result exists are skipped. */
Conv *conv_plan(const char *iso, const DiscFile *files, int n, const char *mods_root,
                const char *ffmpeg, const char *log_path);
int conv_missing(const Conv *c);            /* jobs still to do */
int conv_total(const Conv *c);              /* all jobs (done or not) */
void conv_start(Conv *c, int threads);
typedef struct ConvStatus {
    int movies_done, movies_total, music_done, music_total, failed;
    double fraction;        /* 0..1, by bytes */
    int finished;
    char current[96];
} ConvStatus;
void conv_status(Conv *c, ConvStatus *s);
void conv_free(Conv *c);    /* cancels and waits for running jobs */
int conv_ffmpeg_works(const char *ffmpeg);
/* Bytes the jobs still to do will write (measured sizes, scaled by what is missing). */
long long conv_need(const Conv *c);

/* ---- free space and writable folders, before each heavy first-run step ---- */
/* What the steps write, measured on the Windows HD package (2026-12-04):
 * mods/Original/movies (110 files) and music (148), hd-text/c1, c2, c3, and
 * the HD texture pack (the larger, AI-upscaled one; build-pack --fast writes
 * 2.33 GiB) plus the work folder build-pack fills while it runs (hd-tex.work:
 * 8,546 files read from the disc, deleted at the end). */
#define NEED_MOVIES     6101598420LL
#define NEED_MUSIC      225667565LL
#define NEED_HD_TEXT    330302219LL
#define NEED_HD_TEX     (2644846855LL + 1205556320LL)
/* 1 when dir can be written and its drive has need bytes plus a margin free.
 * Otherwise 0 and msg says, for the step named by what ("convert the movies
 * and music"), what is wrong: the folder, or the space needed and free.
 * XENO_LAUNCHER_FREE_MB=<n> pretends n MiB are free (testing). */
int space_check(const char *dir, long long need, const char *what, char *msg, size_t n);

/* ---- hdprep.c: the HD package's first-run steps ---- */
typedef struct HdPrep HdPrep;
typedef struct HdPrepStatus {
    int started, finished, failed;
    double fraction;            /* 0..1 over the steps planned */
    char what[200];             /* the renderer's current step */
    char error[800];
    unsigned seconds;
} HdPrepStatus;
int hdprep_text_ready(const char *root);   /* <root>/hd-text/c1, c2, c3 exist */
int hdprep_tex_ready(const char *root);    /* <root>/hd-tex/pack.json exists */
/* Plans the steps still missing in <root>: HD text always, the texture pack when want_tex. */
HdPrep *hdprep_plan(const char *xrender, const char *iso, const char *root, int want_tex, const char *log);
int hdprep_missing(const HdPrep *h);
void hdprep_start(HdPrep *h);
void hdprep_status(HdPrep *h, HdPrepStatus *s);
void hdprep_free(HdPrep *h);    /* cancels (kills the running step) and waits */
/* "xrender gpu-check": 1 when this PC can run the HD renderer; msg gets the adapter or the reason. */
int hd_gpu_check(const char *xrender, char *msg, size_t n);

/* PS2 ADPCM (the SPU2's 16-byte frames of 28 samples) into s16. */
typedef struct AdpcmState { int h1, h2, ended; } AdpcmState;
int adpcm_decode(AdpcmState *st, const uint8_t *in, size_t frames, int16_t *out, int stride);

#endif
