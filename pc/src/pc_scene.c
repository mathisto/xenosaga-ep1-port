/*
 * PC port: scene capture at the nml model flush (phase 3 spike).
 *
 * Off unless XENO_PC_SCENE_CAPTURE names a shared-memory ring
 * (Linux: POSIX shm "/name"; Windows: a named file mapping "Local\name").
 * When it is on, hooks in nml_model_set.c and nml_packet_add.c report each
 * model entry and each block the flush sends to VU1; at the end of the
 * flush this file writes one snapshot of the tick into the ring: views
 * (cameras), instances (one per entered model: placement, lights, fog, its
 * matrix table), draws (block, pass, VU1 program, material flags), and the
 * counters that check completeness. Mesh blocks, model headers and texture
 * sets go once each into the ring's asset arena, keyed by content hash.
 * The format is pc_scene_format.h; a reader is pc/tools/scene/scene_reader.c.
 *
 * The recorder only reads game memory. With it off, the hooks are a load
 * and a branch (pc_scene_on), and nothing here runs.
 *
 * Environment:
 *   XENO_PC_SCENE_CAPTURE=<name>   ring name (on Linux /dev/shm/<name>)
 *   XENO_PC_SCENE_SLOTS=<n>        snapshot slots (default 8)
 *   XENO_PC_SCENE_SLOT_MB=<n>      bytes per slot (default 4 MiB)
 *   XENO_PC_SCENE_ARENA_MB=<n>     asset arena (default 128 MiB)
 *   XENO_PC_SCENE_VERIFY=<n>       every n ticks re-hash every drawn block and
 *                                  texture and log content that changed
 *   XENO_PC_SCENE_LOCKSTEP=1       wait for the reader at every snapshot: no
 *                                  drops, deterministic deltas (pc_scene_format.h)
 */
#include "pc_platform.h"
#include "pc_scene_format.h"
#include <time.h>
#include <x86intrin.h>
#define XXH_INLINE_ALL
#include <xxhash.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/mman.h>
#include <unistd.h>
#endif

_Static_assert(sizeof(ScnRingHeader) == 4096, "ring header");
_Static_assert(sizeof(ScnSlotHeader) == 32, "slot header");
_Static_assert(sizeof(ScnAsset) == 32, "asset header");
_Static_assert(sizeof(ScnTickHeader) == 256, "tick header");
_Static_assert(sizeof(ScnProReal) == 480, "proreal");
_Static_assert(sizeof(ScnGsSegment) == 32, "gs segment");
_Static_assert(sizeof(ScnGsRec) == 8, "gs record");
_Static_assert(sizeof(ScnGsState) == 192, "gs state");
_Static_assert(sizeof(ScnGsAnchor) == 24, "gs anchor");
_Static_assert(sizeof(ScnGsVertex) == 32, "gs vertex");
_Static_assert(sizeof(ScnGsPrim) == 16, "gs prim");
_Static_assert(sizeof(ScnGsUpload) == 56, "gs upload");
_Static_assert(sizeof(ScnGsCopy) == 32, "gs copy");
_Static_assert(sizeof(ScnGsClut) == 24, "gs clut");
_Static_assert(sizeof(ScnGsModel) == 48, "gs model");
_Static_assert(sizeof(ScnGsDisplay) == 32, "gs display");

/* the raw GS stream (pc_gs_tap.inc) */
extern int gstap_on;
extern uint32_t pc_gs_vu1_tag;
void gstap_init(void);
void gstap_chain(int end, uint32_t tick, uint32_t start);
uint32_t gstap_drain(uint8_t *w, uint8_t *lim, void (*put)(uint64_t key, const void *p, uint32_t n));
void gstap_forget_sent(void);
uint32_t gstap_dropped(void);
_Static_assert(sizeof(ScnView) == 224, "view");
_Static_assert(sizeof(ScnInstance) == 352, "instance");
/* pc_scene_owner_kind takes the PC_SCENE_OWNER_* values of pc_prelude.h, which equal SCN_OWNER_* */
_Static_assert(sizeof(ScnDraw) == 64, "draw");

int pc_scene_on;
unsigned int pc_scene_owner, pc_scene_owner_kind;

/* ---- game structure offsets (checked by _Static_assert in nml_model_set.c) ---- */
#define LAY_LIGHT_COLOR 0x000
#define LAY_LIGHT_NORMAL 0x040
#define LAY_PLACE 0x080
#define LAY_POINT_POS 0x100
#define LAY_POINT_COL 0x140
#define LAY_FOG_COLOR 0x1c0
#define LAY_FOG_PARA 0x1d0
#define LAY_MULCOL 0x200
#define LAY_TRANSPARENCY 0x220
#define LAY_REFL_TRANSPARENCY 0x224
#define LAY_PIXEL_ALPHA 0x238
#define LAY_PART_ALPHA_COUNT 0x2b4
#define LAY_SPECIAL_ALPHA 0x2bc
#define LAY_PART_ALPHA 0x2d0
#define LAY_TEXTURE 0x240
#define LAY_ALPHA 0x248
#define LAY_STATUS 0x250
#define LAY_MODEL 0x254
#define LAY_MATRICES 0x258
#define LAY_WINDOW 0x27c
#define LAY_PROREAL 0x260
#define LAY_PROREAL_OVERRIDE 0x264
#define PROREAL_SIZE 0x1d0
#define PROREAL_TEXTURE 0x1c0
#define LAY_LEVEL 0x2b0
#define LAY_FOG_INT 0x2f0
#define LAY_VIEW_ALPHA 0x300
#define LAY_VIEW_FLAGS 0x310
#define BLK_FLAGS 0x20
#define BLK_DATA_OFFSET 0x24
#define BLK_DATA_SIZE 0x28
#define BLK_INDICES 0x30
#define BLK_MATFLAGS 0xc0
#define BLK_MULCOL 0x100
#define BLK_TRANSLATION 0x110
#define BLK_HEADER 0x190
#define MDL_PARTS 0x40
#define MDL_BLOCKS 0x44
#define MDL_SAMPLES 0x48
#define MDL_MATRIX_OFF 0x50
#define MDL_BLOCK_OFFS 0xb0
#define CAM_NEAR 0x20
#define CAM_FAR 0x24
#define CAM_SCREEN_OFFSET 0x70
#define CAM_SCREEN_SCALE 0x80
#define CAM_FOV 0x94
#define CAM_ROTATION 0xa0
#define CAM_POSITION 0xd0
#define CAM_TO_WORLD 0x170
#define CAM_VIEW 0x470

#define G8(p, o) (*(const uint8_t *)((const uint8_t *)(p) + (o)))
#define G16(p, o) (*(const uint16_t *)((const uint8_t *)(p) + (o)))
#define G32(p, o) (*(const uint32_t *)((const uint8_t *)(p) + (o)))
#define G64(p, o) (*(const uint64_t *)((const uint8_t *)(p) + (o)))
#define GF(p, o) ((const float *)((const uint8_t *)(p) + (o)))
#define PTR(a) ((const uint8_t *)(uintptr_t)(a))

/* ---- the ring ---- */
static ScnRingHeader *hdr;
static uint8_t *ring_base;
static uint64_t slot_size;
static uint32_t verify_every;
static uint32_t writer_flags;   /* SCN_WRITER_* */

static uint64_t now_ns(void)
{
#ifdef _WIN32
    static LARGE_INTEGER f;
    LARGE_INTEGER c;

    if (!f.QuadPart)
        QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (uint64_t)((double)c.QuadPart * 1e9 / (double)f.QuadPart);
#else
    struct timespec t;

    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}

/* TSC calibration: ticks per ns, measured against the monotonic clock */
static double tsc_per_ns;
static uint64_t cal_tsc0, cal_ns0;

static void tsc_calibrate(void)
{
    uint64_t t = __rdtsc(), n = now_ns();

    if (!cal_ns0) {
        cal_tsc0 = t;
        cal_ns0 = n;
        tsc_per_ns = 3.0;
        return;
    }
    if (n - cal_ns0 > 100000000ull)
        tsc_per_ns = (double)(t - cal_tsc0) / (double)(n - cal_ns0);
}

static int ring_open(const char *name)
{
    uint32_t slots = getenv("XENO_PC_SCENE_SLOTS") ? (uint32_t)atoi(getenv("XENO_PC_SCENE_SLOTS")) : 8;
    uint32_t slot_mb = getenv("XENO_PC_SCENE_SLOT_MB") ? (uint32_t)atoi(getenv("XENO_PC_SCENE_SLOT_MB")) : 4;
    uint32_t arena_mb = getenv("XENO_PC_SCENE_ARENA_MB") ? (uint32_t)atoi(getenv("XENO_PC_SCENE_ARENA_MB")) : 128;
    uint64_t total;
    void *p;

    if (slots < 2)
        slots = 2;
    slot_size = (uint64_t)slot_mb << 20;
    total = 4096 + slots * slot_size + ((uint64_t)arena_mb << 20);
#ifdef _WIN32
    {
        char full[256];
        HANDLE h;

        snprintf(full, sizeof(full), "Local\\%s", name[0] == '/' ? name + 1 : name);
        h = CreateFileMappingA(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, (DWORD)(total >> 32), (DWORD)total, full);
        if (!h)
            return 0;
        p = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, (SIZE_T)total);
        if (!p)
            return 0;
    }
#else
    {
        char full[256];
        int fd;

        snprintf(full, sizeof(full), "%s%s", name[0] == '/' ? "" : "/", name);
        fd = shm_open(full, O_CREAT | O_RDWR, 0600);
        if (fd < 0)
            return 0;
        if (ftruncate(fd, (off_t)total) != 0) {
            close(fd);
            return 0;
        }
        p = mmap(NULL, (size_t)total, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        close(fd);
        if (p == MAP_FAILED)
            return 0;
    }
#endif
    ring_base = p;
    hdr = p;
    memset(hdr, 0, sizeof(*hdr));
    hdr->version = SCN_VERSION;
    hdr->header_size = sizeof(ScnRingHeader);
    hdr->slot_count = slots;
    hdr->slot_size = (uint32_t)slot_size;
    hdr->slots_offset = 4096;
    hdr->arena_offset = 4096 + slots * slot_size;
    hdr->arena_size = (uint64_t)arena_mb << 20;
#ifdef _WIN32
    hdr->writer_pid = (uint32_t)GetCurrentProcessId();
#else
    hdr->writer_pid = (uint32_t)getpid();
#endif
    hdr->writer_start_ns = now_ns();
    hdr->reader_seq = ~0ull;
    {
        uint32_t k;

        for (k = 0; k < slots; k++)
            ((ScnSlotHeader *)(ring_base + hdr->slots_offset + k * slot_size))->seq = ~0ull;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    memcpy(hdr->magic, SCN_MAGIC, 8);
    pc_log("scene capture: ring %s, %u slots x %u MiB, arena %u MiB (%.0f MiB mapped)", name, slots, slot_mb, arena_mb,
           total / 1048576.0);
    return 1;
}

/* Called once at start-up (pc_core.c). */
void pc_scene_init(void)
{
    const char *name = getenv("XENO_PC_SCENE_CAPTURE");

    if (!name || !*name)
        return;
    if (!ring_open(name)) {
        pc_log("scene capture: cannot open ring %s; capture stays off", name);
        return;
    }
    verify_every = getenv("XENO_PC_SCENE_VERIFY") ? (uint32_t)atoi(getenv("XENO_PC_SCENE_VERIFY")) : 0;
    if (getenv("XENO_PC_SCENE_LOCKSTEP") && *getenv("XENO_PC_SCENE_LOCKSTEP") == '1')
        writer_flags |= SCN_WRITER_LOCKSTEP;
    if (pc_det_on)
        writer_flags |= SCN_WRITER_DETERMINISTIC;
    writer_flags |= SCN_WRITER_STABLE_IDS;
    {
        extern int pc_widescreen;   /* pc_gs.c */

        if (pc_widescreen)
            writer_flags |= SCN_WRITER_WIDESCREEN;
    }
    hdr->writer_flags = writer_flags;
    if (writer_flags & SCN_WRITER_LOCKSTEP)
        pc_log("scene capture: lockstep (XENO_PC_SCENE_LOCKSTEP=1): every snapshot waits for the reader");
    tsc_calibrate();
    gstap_init();
    pc_scene_on = 1;
}

/* ---- small open-addressing maps ---- */
typedef struct {
    uint64_t key;       /* 0 = empty */
    uint64_t val;
    uint32_t check, aux;
} Slot64;

#define SET_BITS 16
static Slot64 sent[1 << SET_BITS];         /* asset keys already in the arena */
static uint32_t sent_n, sent_resets;

/* Past three quarters full the set starts over: those assets go out again
 * when next used (the reader keeps the first copy). It used to fill and then
 * probe forever: the GS stream's uploads are new content every frame while a
 * movie plays through the GS (the prologue), and that hung the game there. */
static int sent_test_set(uint64_t key)
{
    uint32_t i = (uint32_t)(key ^ (key >> 29)) & ((1 << SET_BITS) - 1);

    if (!key)
        key = 1;
    while (sent[i].key) {
        if (sent[i].key == key)
            return 1;
        i = (i + 1) & ((1 << SET_BITS) - 1);
    }
    if (sent_n >= (3u << SET_BITS) / 4) {
        memset(sent, 0, sizeof(sent));
        sent_n = 0;
        if (sent_resets++ < 5)
            pc_log("scene capture: the sent-asset set filled (%u keys): starting it over", (3u << SET_BITS) / 4);
        i = (uint32_t)(key ^ (key >> 29)) & ((1 << SET_BITS) - 1);
    }
    sent[i].key = key;
    sent_n++;
    return 0;
}

/* ---- per-model cache: content keys of the model and of each block ---- */
typedef struct ModelInfo {
    uint32_t addr;          /* 0 = empty slot */
    uint32_t check;         /* XXH32 of the 0xb0 header */
    uint64_t key;
    uint32_t nblocks, maxref;
    uint64_t *block_keys;
    uint32_t *block_offs;   /* blockOffsets, for block index lookup */
} ModelInfo;

#define MODEL_SLOTS 2048
static ModelInfo models[MODEL_SLOTS];

typedef struct {
    uint32_t addr, check;
    uint64_t key;
} PtrKey;
#define PTRKEY_SLOTS 4096
static PtrKey tex_cache[PTRKEY_SLOTS];
static PtrKey loose_blocks[PTRKEY_SLOTS];   /* blocks not inside an entered model */

static uint64_t block_key(const uint8_t *b)
{
    XXH64_state_t s;
    uint32_t off = G32(b, BLK_DATA_OFFSET), size = G32(b, BLK_DATA_SIZE);

    XXH64_reset(&s, 0x5c3e);
    XXH64_update(&s, b, 0x20);                  /* name */
    XXH64_update(&s, b + 0x24, 0xd0 - 0x24);    /* data span, part, indices, bounds, GIF tag, material flags */
    XXH64_update(&s, b + 0x120, BLK_HEADER - 0x120);  /* texture registers, names, shape bytes */
    if (size < (64u << 20))
        XXH64_update(&s, b + off, size);
    return XXH64_digest(&s) | 1;
}

static uint32_t asset_bytes_tick, assets_tick, cur_tick;
/* Asset resends (a reader the arena lapped asks for them) happen at most once
 * every RESEND_MIN_TICKS, and not at all once a single tick has sent more
 * than half the arena: resending then laps the reader again (a livelock,
 * phase 3 slow2). */
#define RESEND_MIN_TICKS 60
static uint32_t burst_max, last_resend_tick, resends_done, resends_deferred, resends_refused;
static void arena_put(uint32_t kind, uint64_t key, uint32_t aux0, const void *a, uint32_t na, const void *b, uint32_t nb);

static ModelInfo *model_info(const uint8_t *m)
{
    uint32_t addr = (uint32_t)(uintptr_t)m, i, check, k;
    ModelInfo *mi;

    if (!m || memcmp(m, "lex", 3) != 0)
        return NULL;
    check = XXH32(m, MDL_BLOCK_OFFS, 7);
    i = (addr >> 4) & (MODEL_SLOTS - 1);
    while (models[i].addr && models[i].addr != addr)
        i = (i + 1) & (MODEL_SLOTS - 1);
    mi = &models[i];
    if (mi->addr == addr && mi->check == check)
        return mi;
    /* new, or a different model loaded at the same address */
    free(mi->block_keys);
    free(mi->block_offs);
    mi->addr = addr;
    mi->check = check;
    mi->nblocks = G32(m, MDL_BLOCKS);
    if (mi->nblocks > 8192)
        mi->nblocks = 0;
    mi->block_keys = calloc(mi->nblocks + 1, sizeof(uint64_t));
    mi->block_offs = calloc(mi->nblocks + 1, sizeof(uint32_t));
    mi->maxref = 0;
    {
        XXH64_state_t s;

        XXH64_reset(&s, 0x10de1);
        XXH64_update(&s, m, MDL_BLOCK_OFFS);
        for (k = 0; k < mi->nblocks; k++) {
            const uint8_t *b = m + G32(m, MDL_BLOCK_OFFS + 4 * k);
            int j;

            mi->block_offs[k] = G32(m, MDL_BLOCK_OFFS + 4 * k);
            mi->block_keys[k] = block_key(b);
            XXH64_update(&s, &mi->block_keys[k], 8);
            for (j = 0; j < 32 && G16(b, BLK_INDICES + 2 * j); j++)
                if (G16(b, BLK_INDICES + 2 * j) > mi->maxref)
                    mi->maxref = G16(b, BLK_INDICES + 2 * j);
        }
        mi->key = XXH64_digest(&s) | 1;
    }
    return mi;
}

static int block_index_of(const ModelInfo *mi, const uint8_t *m, const uint8_t *b)
{
    uint32_t off = (uint32_t)(b - m);
    int lo = 0, hi = (int)mi->nblocks - 1, k;

    if (!mi->nblocks || b < m)
        return -1;
    while (lo <= hi) {      /* blocks are laid out in order on the disc; fall back to a scan */
        int mid = (lo + hi) / 2;

        if (mi->block_offs[mid] == off)
            return mid;
        if (mi->block_offs[mid] < off)
            lo = mid + 1;
        else
            hi = mid - 1;
    }
    for (k = 0; k < (int)mi->nblocks; k++)
        if (mi->block_offs[k] == off)
            return k;
    return -1;
}

static uint64_t texture_key(uint32_t addr)
{
    const uint8_t *t = PTR(addr);
    uint32_t i, check, size;

    if (!addr || memcmp(t, "XTX", 3) != 0)
        return 0;
    size = G32(t, 4);
    check = XXH32(t, 64, 3) ^ size;
    i = (addr >> 4) & (PTRKEY_SLOTS - 1);
    while (tex_cache[i].addr && tex_cache[i].addr != addr)
        i = (i + 1) & (PTRKEY_SLOTS - 1);
    if (tex_cache[i].addr == addr && tex_cache[i].check == check)
        return tex_cache[i].key;
    tex_cache[i].addr = addr;
    tex_cache[i].check = check;
    tex_cache[i].key = size < (32u << 20) ? XXH64(t, size, 0x7e7) | 1 : 0;
    return tex_cache[i].key;
}

/* ---- per-tick state ---- */
#define MAX_ENTRIES 1024
#define MAX_DRAWS 8192
#define MAX_VIEWS 8
#define MAX_LIGHTS 128
#define MAX_FOGS 128
#define MAX_MISSES 256
#define MAX_RAW 512

typedef struct {
    uint32_t kind, owner, callsite, layout, model, owner_kind, owner_serial;
} Entry;

/* effect pool slot -> times handed out (pc_scene_spawn, sef.c) */
#define SPAWN_SLOTS 4096
static uint32_t spawn_addr[SPAWN_SLOTS], spawn_serial[SPAWN_SLOTS];

static uint32_t *spawn_slot(uint32_t addr)
{
    uint32_t i = (addr >> 4) * 0x9E3779B1u >> (32 - 12);

    while (spawn_addr[i] && spawn_addr[i] != addr)
        i = (i + 1) & (SPAWN_SLOTS - 1);
    if (!spawn_addr[i])
        spawn_addr[i] = addr;
    return &spawn_serial[i];
}

/* Owners as build-independent keys (SCN_WRITER_STABLE_IDS). An owner in EE
 * RAM (0x00100000..0x02000000, mapped at the same host address in every
 * build) keeps its address: the game lays out its heap the same way. An
 * owner in the executable's own data (the actor pool, the effect pool) is
 * its pool tag plus its offset in the pool, since the pools themselves move
 * between builds. Any other host pointer stays as it is and is logged once:
 * a new owner tag site needs its pool added here. */
extern unsigned char actor[];           /* act_1.h: Actor actor[64], 64 x 0xa70 bytes */
#define ACTOR_POOL_BYTES (64u * 0xa70u)
#define EFFECT_POOL_BYTES 0xA0810u      /* sef.c _ptAlloc */
static uint32_t effect_pool;            /* _ptAlloc, from the first pc_scene_spawn */

static uint64_t owner_key(uint32_t owner)
{
    uint32_t a = (uint32_t)(uintptr_t)actor;
    static int warned;

    if (owner < 0x02000000u)
        return owner;
    if (owner - a < ACTOR_POOL_BYTES)
        return 0x100000000ull | (owner - a);
    if (effect_pool && owner - effect_pool < EFFECT_POOL_BYTES)
        return 0x200000000ull | (owner - effect_pool);
    if (!warned++)
        pc_log("scene capture: owner %#x is a host pointer outside the known pools: its instance ids hold "
               "within this build only", owner);
    return 0xF00000000ull | owner;
}

void pc_scene_spawn(const void *item, const void *pool)
{
    effect_pool = (uint32_t)(uintptr_t)pool;
    if (item)
        ++*spawn_slot((uint32_t)(uintptr_t)item);
}

typedef struct {
    ScnDraw d;
    uint32_t block, layout, entry;
} PendingDraw;

static Entry entries[MAX_ENTRIES];
static uint32_t n_entries, n_culled;
static PendingDraw draws[MAX_DRAWS];
static uint32_t n_draws, draws_dropped;
static PendingDraw *pending;
static ScnView views[MAX_VIEWS];
static uint32_t n_views, cur_viewport;
static ScnMiss misses[MAX_MISSES];
static uint32_t n_misses, misses_total;
static ScnRawStat raws[MAX_RAW];
static uint32_t n_raws;
static uint32_t cnt_parts, cnt_execprog, cnt_progs, cnt_transdata;
static uint32_t last_family, last_row, last_program, last_added;
static uint64_t hook_tsc, flush_begin_ns;
#define MAX_PROREAL 64
static ScnProReal prtab[MAX_PROREAL];
static uint32_t n_proreal;
static float reflrot[2];
static uint32_t flushes_this_frame, last_frame_seen;

/* layout address -> entry index, rebuilt per tick */
#define LMAP_SLOTS 2048
static uint32_t lmap_key[LMAP_SLOTS], lmap_val[LMAP_SLOTS], lmap_gen[LMAP_SLOTS], lmap_cur = 1;

static void lmap_put(uint32_t layout, uint32_t idx)
{
    uint32_t i = (layout >> 4) & (LMAP_SLOTS - 1);

    while (lmap_gen[i] == lmap_cur && lmap_key[i] != layout)
        i = (i + 1) & (LMAP_SLOTS - 1);
    lmap_gen[i] = lmap_cur;
    lmap_key[i] = layout;
    lmap_val[i] = idx;
}

static int lmap_get(uint32_t layout)
{
    uint32_t i = (layout >> 4) & (LMAP_SLOTS - 1);

    while (lmap_gen[i] == lmap_cur) {
        if (lmap_key[i] == layout)
            return (int)lmap_val[i];
        i = (i + 1) & (LMAP_SLOTS - 1);
    }
    return -1;
}

/* ---- hooks (game thread) ---- */
void pc_scene_entry(int kind, int index, const void *layout, const void *model, const void *callsite)
{
    uint64_t t0 = __rdtsc();

    (void)index;
    if (n_entries < MAX_ENTRIES) {
        Entry *e = &entries[n_entries];

        e->kind = (uint32_t)kind;
        e->owner = pc_scene_owner;
        e->owner_kind = pc_scene_owner_kind;
        e->owner_serial = pc_scene_owner_kind == SCN_OWNER_EFFECT && pc_scene_owner ? *spawn_slot(pc_scene_owner) : 0;
        e->callsite = (uint32_t)(uintptr_t)callsite;
        e->layout = (uint32_t)(uintptr_t)layout;
        e->model = (uint32_t)(uintptr_t)model;
        if (G32(layout, LAY_STATUS) & 0x20000)
            n_culled++;
        n_entries++;
    }
    hook_tsc += __rdtsc() - t0;
}

void pc_scene_view(int viewport, const void *camera)
{
    const uint8_t *c = camera;
    ScnView *v;
    uint32_t k;

    cur_viewport = (uint32_t)viewport;
    for (k = 0; k < n_views; k++)
        if (views[k].viewport == (uint32_t)viewport)
            break;
    if (k == n_views) {
        if (n_views >= MAX_VIEWS)
            return;
        n_views++;
    }
    v = &views[k];
    v->viewport = (uint32_t)viewport;
    v->camera_addr = (uint32_t)(uintptr_t)camera;
    memcpy(v->view_matrix, c + CAM_VIEW, 64);
    memcpy(v->camera_to_world, c + CAM_TO_WORLD, 64);
    memcpy(v->position, c + CAM_POSITION, 16);
    memcpy(v->rotation, c + CAM_ROTATION, 16);
    memcpy(v->screen_scale, c + CAM_SCREEN_SCALE, 16);
    memcpy(v->screen_offset, c + CAM_SCREEN_OFFSET, 16);
    v->near_clip = *GF(c, CAM_NEAR);
    v->far_clip = *GF(c, CAM_FAR);
    v->fov = *GF(c, CAM_FOV);
}

/* nml_packet_add.c, once per frame: the type-2 reflection rotation angles */
void pc_scene_reflrot(float x, float y)
{
    reflrot[0] = x;
    reflrot[1] = y;
}

/* the projector parameters a pass-5 draw uses, copied once per tick */
static uint16_t proreal_index(uint32_t addr)
{
    uint32_t k;

    for (k = 0; k < n_proreal; k++)
        if (prtab[k].addr == addr)
            return (uint16_t)k;
    if (n_proreal >= MAX_PROREAL)
        return 0xFFFF;
    prtab[k].addr = addr;
    prtab[k].pad = 0;
    memcpy(prtab[k].param, PTR(addr), PROREAL_SIZE);
    prtab[k].texture_key = texture_key(G32(PTR(addr), PROREAL_TEXTURE));
    return (uint16_t)n_proreal++;
}

void pc_scene_draw(int pass, int viewport, const void *block, const void *layout)
{
    uint64_t t0 = __rdtsc();
    const uint8_t *b = block;
    PendingDraw *p;

    if (n_draws >= MAX_DRAWS) {
        draws_dropped++;
        pending = NULL;
        return;
    }
    p = &draws[n_draws++];
    memset(p, 0, sizeof(*p));
    p->block = (uint32_t)(uintptr_t)block;
    p->layout = (uint32_t)(uintptr_t)layout;
    p->d.pass = (uint8_t)pass;
    p->d.viewport = (uint8_t)viewport;
    p->d.block_flags = G32(b, BLK_FLAGS);
    p->d.material_flags = G32(b, BLK_MATFLAGS);
    memcpy(p->d.uv_scroll, b + BLK_TRANSLATION, 8);
    memcpy(p->d.block_multiply, b + BLK_MULCOL, 16);
    p->d.proreal = 0xFFFF;
    if (pass == SCN_PASS_PROREAL) {     /* nmlModelRenderProreal: the projector's parameters */
        uint32_t a = G32(layout, LAY_PROREAL_OVERRIDE) ? G32(layout, LAY_PROREAL_OVERRIDE) : G32(layout, LAY_PROREAL);

        if (a)
            p->d.proreal = proreal_index(a);
    }
    pending = p;
    hook_tsc += __rdtsc() - t0;
}

void pc_scene_prog(int family, int row, unsigned int program, int added)
{
    last_family = (uint32_t)family;
    last_row = (uint32_t)row;
    last_program = program >> 3;
    last_added = added != 0;
    if (added && program)
        cnt_progs++;
}

static void add_miss(uint32_t what, const void *callsite, const void *block)
{
    misses_total++;
    if (n_misses < MAX_MISSES) {
        misses[n_misses].what = what;
        misses[n_misses].callsite = (uint32_t)(uintptr_t)callsite;
        misses[n_misses].block_addr = (uint32_t)(uintptr_t)block;
        n_misses++;
    }
}

void pc_scene_transdata(const void *block, const void *callsite)
{
    uint64_t t0 = __rdtsc();

    cnt_transdata++;
    if (pending && pending->block == (uint32_t)(uintptr_t)block) {
        pending->d.n_exec++;
        pending->d.family = (uint8_t)last_family;
        pending->d.row = (uint8_t)last_row;
        pending->d.program = (uint16_t)last_program;
    } else {
        add_miss(1, callsite, block);
    }
    hook_tsc += __rdtsc() - t0;
}

void pc_scene_count(int what)
{
    if (what == 1)
        cnt_parts++;
    else if (what == 2)
        cnt_execprog++;
}

void pc_scene_raw(int chokepoint, const void *callsite, int qwords)
{
    uint32_t cs = (uint32_t)(uintptr_t)callsite, k;

    for (k = 0; k < n_raws; k++)
        if (raws[k].callsite == cs && raws[k].chokepoint == (uint32_t)chokepoint) {
            raws[k].count++;
            raws[k].qwords += (uint32_t)qwords;
            return;
        }
    if (n_raws < MAX_RAW) {
        raws[n_raws].chokepoint = (uint32_t)chokepoint;
        raws[n_raws].callsite = cs;
        raws[n_raws].count = 1;
        raws[n_raws].qwords = (uint32_t)qwords;
        n_raws++;
    }
}

/* ---- device thread: one record per VIF1 packet chain ---- */
static volatile uint32_t buffer_tick[2];       /* tick that built the packet at 0xC00000 / 0xE00000 */
static ScnDeviceStat dev_ring[256];
static volatile uint32_t dev_w, dev_r;
static ScnDeviceStat dev_cur;
static uint32_t dev_kicks_last[4];
volatile uint32_t pc_scene_kicks[4];            /* pc_gs.c: GS vertex kicks by GIF path */
uint32_t pc_scene_dev_mscal_model, pc_scene_dev_mscal_kick, pc_scene_dev_direct;
static uint32_t dev_mscal_hist[2048];            /* entry points seen, for the log */

void pc_scene_dev_mscal(uint32_t pairs)
{
    static uint32_t model_serial;

    if (pairs == 0 || pairs == 5) {
        pc_scene_dev_mscal_kick++;
        pc_gs_vu1_tag = 0;
    } else {
        pc_scene_dev_mscal_model++;
        /* the GS stream leaves out what model programs draw (pc_gs_tap.inc) */
        model_serial = (model_serial + 1) & 0x7FFFFFFFu;
        if (!model_serial)
            model_serial = 1;
        pc_gs_vu1_tag = 0x80000000u | model_serial;
    }
    dev_mscal_hist[pairs & 2047]++;
}

void pc_scene_dev_chain(int end, uint32_t start)
{
    if (!end) {
        memset(&dev_cur, 0, sizeof(dev_cur));
        dev_cur.chain_start = start;
        if ((start & 0x0FE00000u) == 0x00C00000u)
            dev_cur.tick = buffer_tick[0];
        else if ((start & 0x0FE00000u) == 0x00E00000u)
            dev_cur.tick = buffer_tick[1];
        pc_scene_dev_mscal_model = pc_scene_dev_mscal_kick = pc_scene_dev_direct = 0;
        gstap_chain(0, dev_cur.tick, start);
        return;
    }
    {
        extern unsigned int pc_video_frame_no(void);
        uint32_t k;

        dev_cur.mscal_model = pc_scene_dev_mscal_model;
        dev_cur.mscal_kick = pc_scene_dev_mscal_kick;
        dev_cur.direct_codes = pc_scene_dev_direct;
        for (k = 0; k < 4; k++) {
            uint32_t now = pc_scene_kicks[k];

            dev_cur.verts_path[k] = now - dev_kicks_last[k];
            dev_kicks_last[k] = now;
        }
        dev_cur.present = pc_video_frame_no();
        gstap_chain(1, dev_cur.tick, dev_cur.chain_start);     /* closes the chain's GS segment */
        if (pc_det_on) {
            /* deterministic test mode: the GIF thread's vertex counts are
             * complete for this chain only once the GS has caught up */
            extern void gs_flush(void);

            gs_flush();
            for (k = 0; k < 4; k++) {
                uint32_t now = pc_scene_kicks[k];

                dev_cur.verts_path[k] += now - dev_kicks_last[k];
                dev_kicks_last[k] = now;
            }
        }
        if (dev_w - dev_r < 256) {
            dev_ring[dev_w & 255] = dev_cur;
            __atomic_store_n(&dev_w, dev_w + 1, __ATOMIC_RELEASE);
        }
    }
}

/* ---- arena ---- */
static void arena_write(uint64_t pos, const void *src, uint32_t n)
{
    uint8_t *a = ring_base + hdr->arena_offset;
    uint64_t off = pos % hdr->arena_size;

    memcpy(a + off, src, n);    /* callers never split a record across the end */
}

static void arena_put(uint32_t kind, uint64_t key, uint32_t aux0, const void *a, uint32_t na, const void *b, uint32_t nb)
{
    ScnAsset h;
    uint64_t head = hdr->arena_head;
    uint32_t size = (uint32_t)sizeof(h) + ((na + nb + 15u) & ~15u);
    uint64_t off = head % hdr->arena_size;

    if (size > hdr->arena_size / 4)
        return;
    if (off + size > hdr->arena_size) {         /* pad to the end, start over */
        memset(&h, 0, sizeof(h));
        h.kind = SCN_ASSET_PAD;
        h.size = (uint32_t)(hdr->arena_size - off - sizeof(h));
        arena_write(head, &h, sizeof(h));
        head += hdr->arena_size - off;
    }
    memset(&h, 0, sizeof(h));
    h.kind = kind;
    h.size = size - (uint32_t)sizeof(h);
    h.key = key;
    h.aux0 = aux0;
    h.tick = cur_tick;
    arena_write(head, &h, sizeof(h));
    if (na)
        arena_write(head + sizeof(h), a, na);
    if (nb)
        arena_write(head + sizeof(h) + na, b, nb);
    __atomic_store_n(&hdr->arena_head, head + size, __ATOMIC_RELEASE);
    assets_tick++;
    asset_bytes_tick += size;
}

/* an upload's bytes from the GS stream, once per content */
static void gs_asset_put(uint64_t key, const void *p, uint32_t n)
{
    if (!sent_test_set(key))
        arena_put(SCN_ASSET_GSDATA, key, 0, p, n, NULL, 0);
}

/* ---- snapshot ---- */
typedef struct {
    uint32_t id_lo, id_hi;
    uint64_t hash;
} PrevTable;
/* Matrix tables are sent as a delta against the snapshot the reader last
 * consumed (hdr->reader_seq), not the one published last: a reader that
 * skips ticks still holds every table a "same as before" entry names.
 * One hash set per slot, tagged with its seq + 1. */
#define PREV_SLOTS 4096
#define PREV_SETS 8
static uint64_t prev_hash_key[PREV_SETS][PREV_SLOTS];
static uint64_t prev_tag[PREV_SETS][PREV_SLOTS];
static uint64_t prev_base_seq = ~0ull;  /* the consumed seq this tick deltas against */
static uint64_t prev_cur_seq;

static int prevset_has(uint64_t h)
{
    uint32_t set = (uint32_t)(prev_base_seq % PREV_SETS), i = (uint32_t)(h ^ (h >> 31)) & (PREV_SLOTS - 1);

    if (prev_base_seq == ~0ull)
        return 0;
    while (prev_tag[set][i] == prev_base_seq + 1) {
        if (prev_hash_key[set][i] == h)
            return 1;
        i = (i + 1) & (PREV_SLOTS - 1);
    }
    return 0;
}

static void prevset_add(uint64_t h)  /* into this tick's set */
{
    uint32_t set = (uint32_t)(prev_cur_seq % PREV_SETS), i = (uint32_t)(h ^ (h >> 31)) & (PREV_SLOTS - 1);

    while (prev_tag[set][i] == prev_cur_seq + 1) {
        if (prev_hash_key[set][i] == h)
            return;
        i = (i + 1) & (PREV_SLOTS - 1);
    }
    prev_tag[set][i] = prev_cur_seq + 1;
    prev_hash_key[set][i] = h;
}

/* start of a snapshot: deltas go against what the reader has, if it is recent
 * enough that its set still exists (and never after a resend request) */
static void prevset_begin(uint64_t seq, int resend)
{
    uint64_t r = __atomic_load_n(&hdr->reader_seq, __ATOMIC_ACQUIRE);

    prev_cur_seq = seq;
    prev_base_seq = (!resend && r < seq && seq - r < PREV_SETS) ? r : ~0ull;
}

static ScnLightSet light_tab[MAX_LIGHTS];
static ScnFog fog_tab[MAX_FOGS];
static uint32_t verify_mismatch_total;

static void verify_assets(void)
{
    uint32_t k, n = 0, bad = 0;

    for (k = 0; k < MODEL_SLOTS; k++) {
        ModelInfo *mi = &models[k];
        uint32_t j;

        if (!mi->addr)
            continue;
        if (memcmp(PTR(mi->addr), "lex", 3) != 0 || XXH32(PTR(mi->addr), MDL_BLOCK_OFFS, 7) != mi->check)
            continue;   /* unloaded: not a mutation */
        for (j = 0; j < mi->nblocks; j++) {
            uint64_t now = block_key(PTR(mi->addr) + mi->block_offs[j]);

            n++;
            if (now != mi->block_keys[j]) {
                bad++;
                if (verify_mismatch_total++ < 20)
                    pc_log("scene capture verify: block %u of model %08x (%.32s) changed content after first sight",
                           j, mi->addr, (const char *)PTR(mi->addr + mi->block_offs[j]));
            }
        }
    }
    pc_log("scene capture verify at tick %u: %u blocks re-hashed, %u changed", cur_tick, n, bad);
}

static int reader_alive(uint32_t pid)
{
#ifdef _WIN32
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    int alive;

    if (!h)
        return 0;
    alive = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return alive;
#else
    return kill((pid_t)pid, 0) == 0 || errno != ESRCH;
#endif
}

static void lockstep_off(const char *why)
{
    writer_flags &= ~(uint32_t)SCN_WRITER_LOCKSTEP;
    hdr->writer_flags = writer_flags;
    pc_log("scene capture: lockstep off at tick %u: %s", cur_tick, why);
}

/* Lockstep: before snapshot seq, wait until a reader is attached and has
 * consumed snapshot seq - 1. A reader that exits or stalls for 10 s (30 s to
 * attach) ends lockstep; the stream goes on latest-wins. */
static void lockstep_wait(uint64_t seq)
{
    uint64_t t0 = now_ns(), limit = (hdr->reader_pid ? 10ull : 30ull) * 1000000000ull;
    uint32_t spins = 0;

    while (writer_flags & SCN_WRITER_LOCKSTEP) {
        uint32_t pid = __atomic_load_n(&hdr->reader_pid, __ATOMIC_ACQUIRE);

        if (pid && __atomic_load_n(&hdr->reader_seq, __ATOMIC_ACQUIRE) + 1 == seq)
            return;
        if (pid ? !reader_alive(pid) : seq > 0) {
            lockstep_off(pid ? "the reader exited" : "the reader detached");
            return;
        }
        if (now_ns() - t0 > limit) {
            lockstep_off(pid ? "the reader stalled for 10 s" : "no reader attached in 30 s");
            return;
        }
        if (++spins < 64)
            continue;
#ifdef _WIN32
        Sleep(0);
#else
        {
            struct timespec ts = { 0, 20000 };

            nanosleep(&ts, NULL);
        }
#endif
    }
}

static void reset_tick(void)
{
    n_entries = n_culled = n_draws = n_views = n_misses = n_raws = n_proreal = 0;
    draws_dropped = 0;
    pending = NULL;
    cnt_parts = cnt_execprog = cnt_progs = cnt_transdata = 0;
    hook_tsc = 0;
    assets_tick = asset_bytes_tick = 0;
}

void pc_scene_flush(int end, const void *packet)
{
    if (!end) {
        extern unsigned int FrameCount;

        flush_begin_ns = now_ns();
        if (FrameCount == last_frame_seen)
            flushes_this_frame++;
        else
            flushes_this_frame = 0;
        last_frame_seen = FrameCount;
        /* entries were made by the control thread before the flush; keep them */
        n_draws = n_views = n_misses = n_proreal = 0;
        pending = NULL;
        return;
    }
    {
        extern unsigned int FrameCount;
        extern unsigned int pc_vsync_counter(void);
        extern unsigned int pc_video_frame_no(void);
        uint64_t t0 = now_ns();
        uint64_t seq = hdr->write_seq;
        uint8_t *slot = ring_base + hdr->slots_offset + (seq % hdr->slot_count) * slot_size;
        ScnSlotHeader *sh = (ScnSlotHeader *)slot;
        uint8_t *pay = slot + sizeof(ScnSlotHeader), *w;
        uint8_t *lim = slot + slot_size;
        ScnTickHeader *th = (ScnTickHeader *)pay;
        ScnInstance *inst;
        ScnLightSet *lights;
        ScnFog *fogs;
        float *mat;
        uint32_t k, n_light = 0, n_fog = 0, n_mat = 0, tables_sent = 0, tables_reused = 0;
        uint32_t packet_base = packet ? ((const uint32_t *)packet)[1] : 0;
        static uint32_t inst_of_entry[MAX_ENTRIES];
        static uint64_t base_ids[MAX_ENTRIES];

        cur_tick++;
        lockstep_wait(seq);
        tsc_calibrate();
        {
            uint32_t resend = hdr->resend_request, keep = 0;

            if (resend & 1) {
                if (burst_max > hdr->arena_size / 2) {
                    resend &= ~1u;
                    if (resends_refused++ < 5)
                        pc_log("scene capture: asset resend refused at tick %u: a %u-byte tick is more than half "
                               "the %llu MiB arena, a resend would lap the reader again (XENO_PC_SCENE_ARENA_MB)",
                               cur_tick, burst_max, (unsigned long long)(hdr->arena_size >> 20));
                } else if (resends_done && cur_tick - last_resend_tick < RESEND_MIN_TICKS) {
                    resend &= ~1u;
                    keep = 1;   /* asked again too soon: later */
                    resends_deferred++;
                } else {
                    memset(sent, 0, sizeof(sent));
                    sent_n = 0;
                    gstap_forget_sent();
                    last_resend_tick = cur_tick;
                    if (resends_done++ < 20)
                        pc_log("scene capture: reader asked for an asset resend at tick %u", cur_tick);
                }
            }
            if (hdr->resend_request)
                hdr->resend_request = keep;
            prevset_begin(seq, resend != 0);
        }
        if (verify_every && cur_tick % verify_every == 0)
            verify_assets();
        sh->seq = ~0ull;
        __atomic_thread_fence(__ATOMIC_SEQ_CST);

        lmap_cur++;
        for (k = 0; k < n_entries; k++)
            lmap_put(entries[k].layout, k);

        memset(th, 0, sizeof(*th));
        memcpy(th->magic, "TICK", 4);
        th->version = SCN_VERSION;
        th->tick = cur_tick;
        th->game_frame = FrameCount;
        th->vsync = pc_vsync_counter();
        th->present = pc_video_frame_no();
        th->flush_in_frame = flushes_this_frame;
        {
            /* XENO_PC_SCENE_TICKLOG=N: "tick T at frame F" every N ticks, so a test
             * harness can match the renderer's shots (named by tick) to game frames */
            static int ticklog = -1;

            if (ticklog < 0)
                ticklog = getenv("XENO_PC_SCENE_TICKLOG") ? atoi(getenv("XENO_PC_SCENE_TICKLOG")) : 0;
            if (ticklog > 0 && cur_tick % (unsigned)ticklog == 0)
                pc_log("scene: tick %u at frame %u", (unsigned)cur_tick, (unsigned)th->present);
        }
        w = pay + sizeof(*th);

        /* views */
        th->off_views = (uint32_t)(w - pay);
        th->n_views = n_views;
        memcpy(w, views, n_views * sizeof(ScnView));
        w += n_views * sizeof(ScnView);

        lights = light_tab;
        fogs = fog_tab;

        /* instances: every model entered this frame */
        th->off_inst = (uint32_t)(w - pay);
        inst = (ScnInstance *)w;
        th->n_inst = n_entries;
        w += n_entries * sizeof(ScnInstance);
        th->off_matrix = (uint32_t)(w - pay);
        mat = (float *)w;
        for (k = 0; k < n_entries; k++) {
            const Entry *e = &entries[k];
            const uint8_t *L = PTR(e->layout);
            const uint8_t *M = PTR(G32(L, LAY_MODEL));
            ModelInfo *mi = model_info(M);
            ScnInstance *in = &inst[k];
            ScnLightSet ls;
            ScnFog fg;
            uint32_t j, n;
            uint64_t idv[4];

            memset(in, 0, sizeof(*in));
            in->kind = e->kind;
            in->entry_index = k;
            in->owner = e->owner;
            in->owner_kind = e->owner_kind;
            in->owner_serial = e->owner_serial;
            memcpy(&in->refl_transparency, L + LAY_REFL_TRANSPARENCY, 12);     /* +0x224..+0x22f */
            in->pixel_alpha = (int32_t)G32(L, LAY_PIXEL_ALPHA);
            memcpy(&in->special_block_alpha, L + LAY_SPECIAL_ALPHA, 4);
            in->part_pixel_alpha_count = G32(L, LAY_PART_ALPHA_COUNT);
            memcpy(in->part_pixel_alpha, L + LAY_PART_ALPHA, 16);
            in->callsite = e->callsite;
            in->model_addr = G32(L, LAY_MODEL);
            in->model_key = mi ? mi->key : 0;
            in->texture_key = texture_key(G32(L, LAY_TEXTURE));
            in->render_status = G32(L, LAY_STATUS);
            in->render_level = G32(L, LAY_LEVEL);
            in->window = G32(L, LAY_WINDOW);
            in->transparency_bits = G32(L, LAY_TRANSPARENCY);
            in->alpha = G64(L, LAY_ALPHA);
            memcpy(in->place, L + LAY_PLACE, 64);
            memcpy(in->multiply_color, L + LAY_MULCOL, 16);
            for (j = 0; j < 3; j++) {
                memcpy(in->point_position + 4 * j, L + LAY_POINT_POS + 16 * j, 16);
                memcpy(in->point_color + 4 * j, L + LAY_POINT_COL + 16 * j, 16);
            }
            memcpy(in->view_alpha, L + LAY_VIEW_ALPHA, 16);
            memcpy(in->view_flags, L + LAY_VIEW_FLAGS, 16);
            /* light set and fog, deduplicated within the tick */
            memcpy(ls.color, L + LAY_LIGHT_COLOR, 64);
            memcpy(ls.direction, L + LAY_LIGHT_NORMAL, 64);
            for (j = 0; j < n_light && memcmp(&lights[j], &ls, sizeof(ls)); j++)
                ;
            if (j == n_light && n_light < MAX_LIGHTS)
                lights[n_light++] = ls;
            in->light = j;
            memcpy(fg.color, L + LAY_FOG_COLOR, 16);
            fg.color[3] = (float)(int)G32(L, LAY_FOG_COLOR + 12);
            memcpy(fg.para, L + LAY_FOG_PARA, 16);
            memcpy(fg.intensity, L + LAY_FOG_INT, 16);
            for (j = 0; j < n_fog && memcmp(&fogs[j], &fg, sizeof(fg)); j++)
                ;
            if (j == n_fog && n_fog < MAX_FOGS)
                fogs[n_fog++] = fg;
            in->fog = j;
            /* instance id (SCN_WRITER_STABLE_IDS): owner key and kind, model content, entry kind and
             * the owner's spawn serial; nth repeat. The entry call site is a host return address, so
             * it stays out: entries of one owner and model are told apart by their order (nth) */
            idv[0] = owner_key(e->owner);
            idv[1] = e->owner_kind;
            idv[2] = in->model_key;
            idv[3] = e->kind | (uint64_t)e->owner_serial << 32;
            base_ids[k] = XXH64(idv, sizeof(idv), 0x1d);
            for (j = 0, n = 0; j < k; j++)
                if (base_ids[j] == base_ids[k])
                    n++;
            in->nth = n;
            in->instance_id = base_ids[k] + 0x9E3779B97F4A7C15ull * n;
            /* matrix table: rows 0 .. maxref-1 of the weighted matrices */
            in->matrix_first = ~0u;
            in->matrix_count = mi ? mi->maxref : 0;
            if (mi && mi->maxref && G32(L, LAY_MATRICES)) {
                const uint8_t *T = PTR(G32(L, LAY_MATRICES));
                uint32_t bytes = mi->maxref * 64u;

                in->matrix_hash = XXH64(T, bytes, 0x3a7);
                if (prevset_has(in->matrix_hash)) {
                    tables_reused++;    /* the reader has it from the tick it last consumed */
                } else if ((uint8_t *)(mat + (n_mat + mi->maxref) * 16) < lim - (MAX_DRAWS * sizeof(ScnDraw) + 65536)) {
                    memcpy(mat + n_mat * 16, T, bytes);
                    in->matrix_first = n_mat;
                    n_mat += mi->maxref;
                    tables_sent++;
                }
                prevset_add(in->matrix_hash);
            }
            /* assets: the model, its texture set */
            if (mi && !sent_test_set(mi->key))
                arena_put(SCN_ASSET_MODEL, mi->key, mi->nblocks, M, MDL_BLOCK_OFFS + 4 * mi->nblocks,
                          M + G32(M, MDL_MATRIX_OFF), (mi->maxref + 1) * 64u);
            if (in->texture_key && !sent_test_set(in->texture_key)) {
                const uint8_t *t = PTR(G32(L, LAY_TEXTURE));

                arena_put(SCN_ASSET_TEXTURE, in->texture_key, 0, t, G32(t, 4), NULL, 0);
            }
            inst_of_entry[k] = k;
        }
        th->n_matrix = n_mat;
        w = (uint8_t *)(mat + n_mat * 16);
        th->n_light = n_light;
        th->n_fog = n_fog;

        /* draws */
        th->off_draw = (uint32_t)(w - pay);
        {
            ScnDraw *dd = (ScnDraw *)w;
            uint32_t nd = 0;

            for (k = 0; k < n_draws; k++) {
                PendingDraw *p = &draws[k];
                int ei = lmap_get(p->layout);
                const uint8_t *b = PTR(p->block);
                uint64_t key = 0;
                int bi = -1;

                if (ei >= 0) {
                    const uint8_t *M = PTR(entries[ei].model);
                    ModelInfo *mi = model_info(PTR(G32(PTR(p->layout), LAY_MODEL)));

                    (void)M;
                    if (mi) {
                        bi = block_index_of(mi, PTR(mi->addr), b);
                        if (bi >= 0)
                            key = mi->block_keys[bi];
                    }
                }
                if (!key) {     /* a block outside its model (ProReal receiver copies...) */
                    uint32_t i = (p->block >> 4) & (PTRKEY_SLOTS - 1), chk = XXH32(b + 0x24, 12, 1);

                    while (loose_blocks[i].addr && loose_blocks[i].addr != p->block)
                        i = (i + 1) & (PTRKEY_SLOTS - 1);
                    if (loose_blocks[i].addr != p->block || loose_blocks[i].check != chk) {
                        loose_blocks[i].addr = p->block;
                        loose_blocks[i].check = chk;
                        loose_blocks[i].key = block_key(b);
                    }
                    key = loose_blocks[i].key;
                }
                if (!sent_test_set(key)) {
                    uint32_t size = G32(b, BLK_DATA_SIZE), off = G32(b, BLK_DATA_OFFSET);

                    arena_put(SCN_ASSET_BLOCK, key, (uint32_t)bi, b, BLK_HEADER, b + off, size < (16u << 20) ? size : 0);
                }
                if (G32(b, BLK_FLAGS) & 0x10) {
                    /* indexed block: nmlPacketAddParts uploads vertex vectors
                     * from the model's geometry table, which is not captured.
                     * No disc model has one (phase 4 scan); flag it if one shows up. */
                    static int warned;

                    if (n_misses < MAX_MISSES) {
                        misses[n_misses].what = 3;
                        misses[n_misses].callsite = 0;
                        misses[n_misses].block_addr = p->block;
                        misses[n_misses].pad = 0;
                        n_misses++;
                    }
                    if (!warned++)
                        pc_log("scene capture: tick %u drew an indexed block (flag 0x10) %.32s: its geometry table is "
                               "not captured", cur_tick, (const char *)b);
                }
                p->d.mesh_key = key;
                p->d.inst = ei >= 0 ? (uint32_t)ei : ~0u;
                p->d.block_index = (uint16_t)bi;
                {
                    uint64_t v[3];

                    v[0] = ei >= 0 ? inst[ei].instance_id : 0;
                    v[1] = (uint64_t)(uint16_t)bi | ((uint64_t)p->d.pass << 16) | ((uint64_t)p->d.viewport << 24);
                    v[2] = key;
                    p->d.draw_id = XXH64(v, sizeof(v), 0xd1);
                }
                dd[nd++] = p->d;
            }
            th->n_draw = nd;
            w += nd * sizeof(ScnDraw);
        }

        th->off_light = (uint32_t)(w - pay);
        memcpy(w, lights, n_light * sizeof(ScnLightSet));
        w += n_light * sizeof(ScnLightSet);
        th->off_fog = (uint32_t)(w - pay);
        memcpy(w, fogs, n_fog * sizeof(ScnFog));
        w += n_fog * sizeof(ScnFog);

        th->off_miss = (uint32_t)(w - pay);
        th->n_miss = n_misses;
        memcpy(w, misses, n_misses * sizeof(ScnMiss));
        w += n_misses * sizeof(ScnMiss);

        th->off_device = (uint32_t)(w - pay);
        if (pc_det_on) {
            /* deterministic test mode: the chains started so far are walked
             * before their records are taken */
            extern void pc_dma_quiesce(void);

            pc_dma_quiesce();
        }
        {
            uint32_t r = dev_r, wr = __atomic_load_n(&dev_w, __ATOMIC_ACQUIRE), n = 0;

            while (r != wr && n < 64) {
                memcpy(w + n * sizeof(ScnDeviceStat), &dev_ring[r & 255], sizeof(ScnDeviceStat));
                r++;
                n++;
            }
            dev_r = r;
            th->n_device = n;
            w += n * sizeof(ScnDeviceStat);
        }

        th->off_raw = (uint32_t)(w - pay);
        th->n_raw = n_raws;
        memcpy(w, raws, n_raws * sizeof(ScnRawStat));
        w += n_raws * sizeof(ScnRawStat);

        th->off_proreal = (uint32_t)(w - pay);
        th->n_proreal = n_proreal;
        memcpy(w, prtab, n_proreal * sizeof(ScnProReal));
        w += n_proreal * sizeof(ScnProReal);
        for (k = 0; k < n_proreal; k++)
            if (prtab[k].texture_key && !sent_test_set(prtab[k].texture_key)) {
                const uint8_t *t = PTR(G32(prtab[k].param, PROREAL_TEXTURE));

                arena_put(SCN_ASSET_TEXTURE, prtab[k].texture_key, 0, t, G32(t, 4), NULL, 0);
            }
        th->refl_rot_x = reflrot[0];
        th->refl_rot_y = reflrot[1];

        /* v4: the GS segments of the chains finished since the last snapshot */
        th->off_gs = (uint32_t)(w - pay);
        th->gs_bytes = gstap_on ? gstap_drain(w, lim - 4096, gs_asset_put) : 0;
        w += th->gs_bytes;

        th->cnt_parts = cnt_parts;
        th->cnt_execprog = cnt_execprog;
        th->cnt_progs = cnt_progs;
        th->cnt_transdata = cnt_transdata;
        th->cnt_entries = n_entries;
        th->cnt_culled = n_culled;
        th->packet_base = packet_base;
        th->assets_sent = assets_tick;
        th->asset_bytes = asset_bytes_tick;
        th->matrix_tables_sent = tables_sent;
        th->matrix_tables_reused = tables_reused;
        th->ee_ns_hooks = (uint64_t)((double)hook_tsc / tsc_per_ns);
        th->t_flush_begin_ns = flush_begin_ns;
        th->t_flush_end_ns = t0;
        th->delta_base_seq = prev_base_seq;
        {   /* v5 */
            extern float pc_ws_aspect;  /* pc_ws.c */
            extern int pc_ws_event;     /* game.c */
            extern int pc_widescreen;   /* pc_gs.c: read after pc_scene_init, so per tick here */

            th->flags = writer_flags | (pc_widescreen ? SCN_WRITER_WIDESCREEN : 0);
            th->ws_aspect = pc_ws_aspect;
            th->tick_flags = pc_ws_event ? SCN_TICK_EVENT : 0;
        }
        if (draws_dropped)
            pc_log("scene capture: tick %u dropped %u draws (more than %d)", cur_tick, draws_dropped, MAX_DRAWS);

        /* the packet this tick built, for the device thread's records */
        if ((packet_base & 0x0FE00000u) == 0x00C00000u)
            buffer_tick[0] = cur_tick;
        else if ((packet_base & 0x0FE00000u) == 0x00E00000u)
            buffer_tick[1] = cur_tick;

        if (asset_bytes_tick > burst_max) {
            if (asset_bytes_tick > hdr->arena_size / 2 && burst_max <= hdr->arena_size / 2)
                pc_log("scene capture: tick %u sent %u bytes of assets, more than half the %llu MiB arena; a reader "
                       "that falls behind will lose assets for good (set XENO_PC_SCENE_ARENA_MB to at least %u)",
                       cur_tick, asset_bytes_tick, (unsigned long long)(hdr->arena_size >> 20),
                       (asset_bytes_tick >> 19) + 1);
            burst_max = asset_bytes_tick;
        }
        th->ee_ns_serialize = now_ns() - t0;
        sh->size = (uint32_t)(w - pay);
        sh->tick = cur_tick;
        sh->arena_head = hdr->arena_head;
        sh->t_publish_ns = now_ns();
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        sh->seq = seq;
        __atomic_store_n(&hdr->write_seq, seq + 1, __ATOMIC_RELEASE);
        (void)inst_of_entry;
        reset_tick();
        if (cur_tick == 600) {
            uint32_t top[8] = { 0 }, j, m;

            for (j = 0; j < 8; j++) {
                for (m = 0, k = 1; k < 2048; k++)
                    if (dev_mscal_hist[k] > dev_mscal_hist[m])
                        m = k;
                top[j] = m;
                pc_log("scene capture: MSCAL entry %u (pairs) x%u", m, dev_mscal_hist[m]);
                dev_mscal_hist[m] = 0;
            }
            (void)top;
            pc_log("scene capture: MSCAL to 0 (GsKick) x%u", dev_mscal_hist[0]);
        }
    }
}
