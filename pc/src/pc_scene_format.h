/*
 * PC port: scene-capture stream format (phase 3 spike).
 *
 * Shared by the writer in the 32-bit game (pc/src/pc_scene.c) and any reader
 * (pc/tools/scene/scene_reader.c, 64-bit). Plain C, fixed-width fields,
 * little-endian, no pointers: the same bytes work over a POSIX shm segment
 * on Linux and a named file mapping on Windows.
 *
 * Shared memory layout:
 *
 *   ScnRingHeader           at 0 (4 KiB reserved)
 *   slot[0..slot_count)     at slots_offset, slot_size bytes each: one tick
 *                           snapshot per slot (ScnSlotHeader + payload)
 *   asset arena             at arena_offset, arena_size bytes: a byte ring of
 *                           ScnAsset records (mesh blocks, models, textures)
 *                           sent once each, keyed by content hash
 *
 * Snapshots are latest-wins by default: the writer never waits. A reader
 * that falls behind by more than slot_count - 1 ticks loses the oldest ones
 * (it sees a gap in seq); a slot overwritten while it is being copied is
 * detected by its seq changing (seqlock). Assets are never resent unless the
 * reader asks (resend_request) after the writer lapped it in the arena.
 *
 * Lockstep (writer_flags & SCN_WRITER_LOCKSTEP, XENO_PC_SCENE_LOCKSTEP=1):
 * the writer waits for a reader to attach (reader_pid) before the first
 * snapshot and, before each later one, until the reader has consumed the
 * previous one (reader_seq == seq - 1). Nothing is dropped or lapped, and
 * every delta_base_seq is seq - 1, so two deterministic runs
 * (XENO_PC_DETERMINISTIC=1) write the same stream apart from timing fields.
 * The writer gives up lockstep (and logs it) when the reader exits or stalls
 * for 10 s.
 *
 * Version history:
 *   1  phase 3 (scene-capture fb96104).
 *   2  phase 4: ScnRingHeader gains reader_pid and writer_flags (from its
 *      padding; the header stays 4 KiB); ScnTickHeader.pad[0] becomes flags
 *      (SCN_WRITER_*). A version 1 stream reads as version 2 with all three 0.
 */
#ifndef PC_SCENE_FORMAT_H
#define PC_SCENE_FORMAT_H

#include <stdint.h>

#define SCN_MAGIC "XSCNRNG1"
#define SCN_VERSION 2

enum {                          /* ScnRingHeader.writer_flags, ScnTickHeader.flags */
    SCN_WRITER_LOCKSTEP = 1,    /* the writer waits for the reader (see above) */
    SCN_WRITER_DETERMINISTIC = 2/* the game runs in deterministic test mode */
};

typedef struct ScnRingHeader {
    char magic[8];
    uint32_t version;
    uint32_t header_size;
    uint32_t slot_count;
    uint32_t slot_size;
    uint64_t slots_offset;
    uint64_t arena_offset;
    uint64_t arena_size;
    volatile uint64_t write_seq;        /* snapshots published (seq of the next one) */
    volatile uint64_t arena_head;       /* asset bytes ever written (monotonic) */
    volatile uint64_t reader_seq;       /* written by the reader: last seq consumed (~0 = none) */
    volatile uint64_t reader_arena;     /* written by the reader: arena bytes consumed */
    volatile uint32_t resend_request;   /* reader sets 1: writer forgets the assets and
                                           tables it sent; 2: the tables only */
    uint32_t writer_pid;
    uint64_t writer_start_ns;           /* CLOCK_MONOTONIC (Windows: QPC in ns) */
    volatile uint32_t reader_pid;       /* v2, written by the reader once attached; 0 again when it exits */
    uint32_t writer_flags;              /* v2, SCN_WRITER_* */
    uint8_t pad[4096 - 104];
} ScnRingHeader;

typedef struct ScnSlotHeader {
    volatile uint64_t seq;              /* ~0 while being written */
    uint32_t size;                      /* payload bytes after this header */
    uint32_t tick;                      /* the recorder's flush counter */
    uint64_t t_publish_ns;
    uint64_t arena_head;                /* arena_head when published: every asset
                                           the snapshot names is below it */
} ScnSlotHeader;                        /* 32 bytes */

/* ---- asset records in the arena ---- */
enum {
    SCN_ASSET_BLOCK = 1,    /* NmlModelBlock header (0x190 bytes) + its VIF stream */
    SCN_ASSET_MODEL = 2,    /* NmlModel header (0xb0) + block offsets + matrix table as on disc */
    SCN_ASSET_TEXTURE = 3,  /* an XTX texture set, whole */
    SCN_ASSET_PAD = 0xFFFF  /* filler up to the arena's end; skip to the start */
};

typedef struct ScnAsset {
    uint32_t kind;
    uint32_t size;          /* payload bytes after this header; records are 16-aligned */
    uint64_t key;           /* content hash (XXH64) */
    uint32_t aux0, aux1;    /* BLOCK: model key low/high bits are in the payload; aux0 = block index */
    uint32_t tick;          /* tick that first sent it */
    uint32_t pad;
} ScnAsset;                 /* 32 bytes */

/* ---- tick snapshot payload ---- */
enum {
    SCN_PASS_OPAQUE = 1,
    SCN_PASS_ALPHA_DEPTH = 2,   /* alpha group depth pre-pass */
    SCN_PASS_ALPHA = 3,         /* alpha group color pass */
    SCN_PASS_SHADOW_TEXTURE = 4,/* nmlModelRenderTexture: silhouette into the texture area */
    SCN_PASS_PROREAL = 5,       /* nmlModelRenderProreal: projected texture receivers */
    SCN_PASS_DROP = 6           /* nmlModelRenderDrop: drop shadow casters */
};

enum {                          /* ScnInstance.kind */
    SCN_ENTRY_MODEL = 1,        /* nmlModelEntry */
    SCN_ENTRY_EFFECT = 2,       /* nmlModelEntryEffect */
    SCN_ENTRY_CARD = 3          /* nmlModelEntryCard */
};

typedef struct ScnTickHeader {
    char magic[4];              /* "TICK" */
    uint32_t version;
    uint32_t tick;              /* recorder flush counter */
    uint32_t game_frame;        /* the game's FrameCount (frames rendered) */
    uint32_t vsync;             /* pc_vsync_counter() at the flush */
    uint32_t present;           /* displayed frame number (shot file numbers) */
    uint32_t flush_in_frame;    /* >0 when the game flushed twice in one frame */
    uint32_t n_views, n_inst, n_draw, n_matrix, n_light, n_fog, n_miss, n_device, n_raw;
    uint32_t off_views, off_inst, off_draw, off_matrix, off_light, off_fog, off_miss, off_device, off_raw;
    /* packet-level counters for this flush (independent of the draw records) */
    uint32_t cnt_parts;         /* nmlPacketAddParts calls */
    uint32_t cnt_execprog;      /* nmlPacketAddExecProg calls */
    uint32_t cnt_progs;         /* add_exec_prog calls that added an MSCAL */
    uint32_t cnt_transdata;     /* nmlPacketAddTransData calls */
    uint32_t cnt_entries;       /* models entered this frame (nmlModelEntry*) */
    uint32_t cnt_culled;        /* of which rejected by every camera window */
    uint32_t packet_base;       /* the packet this flush wrote into */
    uint32_t assets_sent;       /* asset records appended for this tick */
    uint32_t asset_bytes;
    uint32_t matrix_tables_sent, matrix_tables_reused;
    uint64_t ee_ns_hooks;       /* time spent in the per-draw hooks this tick */
    uint64_t ee_ns_serialize;   /* time spent building and publishing the snapshot */
    uint64_t t_flush_begin_ns, t_flush_end_ns;
    uint64_t delta_base_seq;    /* matrix tables marked "same" are those of this
                                   snapshot (the one the reader last consumed);
                                   ~0 = none, every table is sent */
    uint32_t flags;             /* v2: SCN_WRITER_* in force for this tick */
    uint32_t pad;
} ScnTickHeader;

typedef struct ScnView {
    uint32_t viewport;          /* 0 main, 1..3 sub-windows */
    uint32_t camera_addr;       /* StudioCamera address (identity within a run) */
    float view_matrix[16];      /* camera->viewMatrix: frustum x inverse(cameraToWorld) */
    float camera_to_world[16];  /* camera->cameraToWorldMatrix */
    float position[4];
    float rotation[4];
    float screen_scale[4];      /* VU1 0x3c6 */
    float screen_offset[4];     /* VU1 0x3c7 (w lane: textures in the flip buffer) */
    float near_clip, far_clip, fov, pad;
    uint32_t pad2[2];
} ScnView;

typedef struct ScnLightSet {    /* the layout's light matrices as nmlModelSetLight stored them */
    float color[16];            /* rows 0-2 colors of the 3 directional lights, row 3 ambient */
    float direction[16];        /* rows 0-2 directions */
} ScnLightSet;

typedef struct ScnFog {
    float color[4];             /* rgb + integer intensity (as float) */
    float para[4];
    float intensity[4];         /* per viewport */
} ScnFog;

typedef struct ScnInstance {
    uint64_t instance_id;       /* proposed stable id: hash(owner, entry call site, model key, kind) + nth */
    uint64_t model_key;         /* content hash of the LEX model (SCN_ASSET_MODEL) */
    uint64_t texture_key;       /* content hash of the XTX set (SCN_ASSET_TEXTURE), 0 = none */
    uint32_t kind;              /* SCN_ENTRY_* */
    uint32_t entry_index;       /* s_nModel at entry (entry order this frame) */
    uint32_t owner;             /* actor / map unit / map / effect item address, 0 = unknown */
    uint32_t callsite;          /* return address of the nmlModelEntry* call */
    uint32_t model_addr;        /* LEX address (identity within a load) */
    uint32_t nth;               /* how many earlier entries this frame had the same base id */
    uint32_t render_status, render_level, window;
    uint32_t light, fog;        /* indices into the tick's light and fog tables */
    uint32_t matrix_first;      /* index into the tick's matrix pool, or ~0 = same as last tick */
    uint32_t matrix_count;
    uint32_t transparency_bits; /* float transparency */
    uint64_t matrix_hash;       /* XXH64 of the table rows sent */
    uint64_t alpha;             /* GS ALPHA for the color pass */
    float place[16];
    float multiply_color[4];
    float point_position[12];   /* 3 point lights (world space) */
    float point_color[12];
    float view_alpha[4], view_flags[4];
} ScnInstance;

typedef struct ScnDraw {
    uint64_t mesh_key;          /* content hash of the block (SCN_ASSET_BLOCK) */
    uint64_t draw_id;           /* instance_id + block index + pass family: the motion-vector key */
    uint32_t inst;              /* index into the tick's instance table */
    uint16_t block_index;       /* index of the block in its model */
    uint8_t pass;               /* SCN_PASS_* */
    uint8_t viewport;
    uint8_t family;             /* VU1 microcode family (NmlMicrocode 1..7) */
    uint8_t row;                /* program row (0 Zbuf, 1 Face, 2 Back, 3 normal, 4/5 extended) */
    uint8_t n_exec;             /* programs this draw ran (2 for two-sided blocks) */
    uint8_t pad0;
    uint16_t program;           /* last VU1 entry point (pairs) */
    uint16_t pad1;
    uint32_t block_flags;       /* block->flags at draw time (hidden bit etc.) */
    uint32_t material_flags;
    float uv_scroll[2];         /* block translationX/Y at draw time */
    float block_multiply[4];    /* block multiplyColor at draw time */
} ScnDraw;                      /* 64 bytes */

typedef struct ScnMiss {        /* a packet-add call the recorder could not tie to a draw */
    uint32_t what;              /* 1 TransData without a pending draw, 2 Parts without a hook */
    uint32_t callsite;
    uint32_t block_addr;
    uint32_t pad;
} ScnMiss;

typedef struct ScnDeviceStat {  /* from the device thread: one VIF1 packet chain it walked */
    uint32_t chain_start;
    uint32_t tick;              /* recorder tick that built it (0 = none known) */
    uint32_t mscal_model;       /* MSCALs into model programs (not GsKick/GsKickWide) */
    uint32_t mscal_kick;        /* MSCALs into GsKick / GsKickWide */
    uint32_t direct_codes;      /* VIF DIRECT/DIRECTHL codes (PATH2 GIF data) */
    uint32_t verts_path[4];     /* GS vertex kicks by GIF path (1 = VU1 XGKICK) since the last chain */
    uint32_t present;           /* displayed frame when the walk ended */
} ScnDeviceStat;

typedef struct ScnRawStat {     /* a raw-GS producer seen this tick: return address and count */
    uint32_t chokepoint;        /* 1 nmlModelDirectSend, 2 sceVif1PkOpenDirectCode,
                                   3 sceVif1PkOpenDirectHLCode, 4 DMA start (game side),
                                   5 sceGifPkInit / GIF packet */
    uint32_t callsite;
    uint32_t count;
    uint32_t qwords;
} ScnRawStat;

#endif
