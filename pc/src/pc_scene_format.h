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
 *   1  phase 3 (scene-capture e63a47a).
 *   2  phase 4: ScnRingHeader gains reader_pid and writer_flags (from its
 *      padding; the header stays 4 KiB); ScnTickHeader.pad[0] becomes flags
 *      (SCN_WRITER_*). A version 1 stream reads as version 2 with all three 0.
 *   3  phase 4: ScnInstance grows from 304 to 352 bytes, appending at 304:
 *      owner_kind, owner_serial (the instance id hashes the serial in: an
 *      effect pool slot handed out again gets a new id), and the layout's
 *      alpha state the packet builders read (nml_packet_add.c):
 *      refl_transparency, default_block_alpha, alpha_limit, pixel_alpha,
 *      special_block_alpha, part_pixel_alpha_count, part_pixel_alpha[4].
 *      ScnTickHeader grows from 192 to 256 bytes, appending at 192:
 *      n_proreal, off_proreal (a new section of ScnProReal records, laid
 *      out after the raw-GS records), refl_rot_x, refl_rot_y. ScnDraw.pad1
 *      becomes proreal (pass-5 draws: index of their projector's ScnProReal),
 *      and pass-4 and pass-5 draws carry their real viewport (was 0xFF).
 *      ScnMiss.what gains 3. Streams of versions 1 and 2 read as version 3
 *      with ScnTickHeader at 192 bytes, ScnInstance at 304 bytes, no
 *      ProReal section, and the new fields 0.
 *   4  hd-window: the raw GS stream. ScnTickHeader.pad3[0..1] become gs_bytes
 *      and off_gs: a section of ScnGsSegment records, each the GS work of one
 *      VIF1 packet chain as the game's GS saw it (every primitive not drawn
 *      by an nml model program, texture uploads, local copies, CLUT loads,
 *      display changes, and markers where the model programs ran), in GS
 *      order. Like ScnDeviceStat it describes a chain an earlier tick built
 *      (chain_tick). Upload data goes into the arena as SCN_ASSET_GSDATA,
 *      keyed by content. A version 3 stream reads as version 4 with no GS
 *      section.
 *   5  widescreen (research 35): ScnTickHeader.pad3[0..1] become ws_aspect
 *      (the aspect the 512 x 448 frame stands for: 4/3, or the widescreen
 *      aspect XENO_PC_WIDESCREEN chose) and tick_flags (SCN_TICK_*).
 *      ScnGsState grows from 176 to 192 bytes, appending ws_sq and ws_shift
 *      (the widescreen squeeze the GS applied to the primitives that follow)
 *      and pre_scx0, pre_scx1 (their scissor before it), so a reader can
 *      place 2D itself. A new record, SCN_GS_ANCHOR, carries the game's
 *      placement tags in GS order. A version 4 stream reads as version 5
 *      with ws_aspect 0 (16:9 when SCN_WRITER_WIDESCREEN is set, else 4:3),
 *      no anchors and ws_sq 0 (unknown).
 */
#ifndef PC_SCENE_FORMAT_H
#define PC_SCENE_FORMAT_H

#include <stdint.h>

#define SCN_MAGIC "XSCNRNG1"
#define SCN_VERSION 5

enum {                          /* ScnRingHeader.writer_flags, ScnTickHeader.flags */
    SCN_WRITER_LOCKSTEP = 1,    /* the writer waits for the reader (see above) */
    SCN_WRITER_DETERMINISTIC = 2,   /* the game runs in deterministic test mode */
    SCN_WRITER_STABLE_IDS = 4,  /* v3: instance_id and draw_id are build-independent (see ScnInstance);
                                   without it they hash host addresses and hold within one build only */
    SCN_WRITER_WIDESCREEN = 8   /* v4: XENO_PC_WIDESCREEN: the camera's frustum is k = 4/3 wider (v5: any
                                   k, ScnTickHeader.ws_aspect = k x 4/3), so the
                                   projection squeezes a 16:9 view into the 512-pixel frame, and the GS
                                   squeezes most 2D to match (ScnGsState SCN_GSF_SQUEEZED) */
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
    SCN_ASSET_GSDATA = 4,   /* v4: the bytes of a GS host-to-local upload (ScnGsUpload names it) */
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
    uint32_t present;           /* displayed-frame counter (shot file numbers) when the tick was
                                   built. Not the frame its image is in: that is the
                                   ScnDeviceStat.present + 1 of the first device record naming
                                   this tick (in a later tick), in det mode present + 3 in steady
                                   play, present + 2 after a slow game frame (scene_lib.image_frames) */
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
    /* v3 (versions 1 and 2 end here, at 192 bytes) */
    uint32_t n_proreal, off_proreal;    /* +192 the tick's ScnProReal table */
    float refl_rot_x, refl_rot_y;       /* +200 the reflection rotation of materials with
                                           material flag 0x2000 (nmlPacketAddReflRot type 2):
                                           RotY(refl_rot_y) then RotX(refl_rot_x), rows 0-2 at
                                           VU1 1004; other reflecting materials use identity */
    /* v4 */
    uint32_t gs_bytes, off_gs;          /* +208 the GS section: ScnGsSegment records, gs_bytes in all */
    /* v5 */
    float ws_aspect;                    /* +216 the aspect the 512 x 448 frame stands for (4/3 unless
                                           widescreen; 0 in older streams) */
    uint32_t tick_flags;                /* +220 SCN_TICK_* */
    uint32_t pad3[8];
} ScnTickHeader;                /* v3, v4, v5: 256 bytes */

enum {                          /* ScnTickHeader.tick_flags (v5) */
    SCN_TICK_EVENT = 1          /* an event scene plays (GAME_MODE_CF_EVENT): a reader may cap the
                                   width it shows (research 35, events past 16:9) */
};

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

enum {                          /* ScnInstance.owner_kind (v3) */
    SCN_OWNER_NONE = 0,
    SCN_OWNER_ACTOR = 1,        /* field/event actor (act_2.c) */
    SCN_OWNER_MAP_UNIT = 2,     /* field map unit (map_2.c) */
    SCN_OWNER_MAP = 3,          /* field map resource (map_1.c) */
    SCN_OWNER_EFFECT = 4,       /* effect pool item (sv_get_image_item.c) */
    SCN_OWNER_BATTLE_MAP = 5    /* battle map data (ov01 map_disp.c) */
};

typedef struct ScnInstance {
    uint64_t instance_id;       /* stable id. With SCN_WRITER_STABLE_IDS: hash(owner key, owner_kind,
                                   model key, kind, owner_serial) + nth, where the owner key is the
                                   owner's EE RAM address, or its offset in the actor or effect pool:
                                   the same in every build of the game. Without the flag (v1 to v3
                                   writers before it): hash(owner, entry call site, model key, kind,
                                   owner_serial) + nth, which hashes host addresses */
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
    /* v3 (versions 1 and 2 end here, at 304 bytes) */
    uint32_t owner_kind;        /* +304 SCN_OWNER_* */
    uint32_t owner_serial;      /* +308 times the owner's pool slot was handed out since capture
                                   began (effect items; 0 for other owners) */
    float refl_transparency;    /* +312 layout +0x224 (nmlModelSetReflTransparency): reflection
                                   strip alpha; the game uses 2.0 for "eye" blocks of face models */
    float default_block_alpha;  /* +316 layout +0x228: block alpha in the entry's own window
                                   (view_alpha[viewport] in the others) */
    float alpha_limit;          /* +320 layout +0x22c */
    int32_t pixel_alpha;        /* +324 layout +0x238: the alpha-test reference (GS TEST AREF) */
    float special_block_alpha;  /* +328 layout +0x2bc: block alpha of "lenz"/"eye" blocks of
                                   face models (the glasses-lens highlight) */
    uint32_t part_pixel_alpha_count;    /* +332 layout +0x2b4: entries used of the next */
    uint32_t part_pixel_alpha[4];       /* +336 layout +0x2d0: per part, low 16 bits the
                                           alpha-test reference, high 16 the part id (a block
                                           whose partId matches uses that reference) */
} ScnInstance;                  /* v3: 352 bytes */

typedef struct ScnDraw {
    uint64_t mesh_key;          /* content hash of the block (SCN_ASSET_BLOCK) */
    uint64_t draw_id;           /* instance_id + block index + pass family: the motion-vector key */
    uint32_t inst;              /* index into the tick's instance table */
    uint16_t block_index;       /* index of the block in its model */
    uint8_t pass;               /* SCN_PASS_* */
    uint8_t viewport;           /* passes 4 and 5: the viewport whose camera they use (v1/v2: 0xFF) */
    uint8_t family;             /* VU1 microcode family (NmlMicrocode 1..7) */
    uint8_t row;                /* program row (0 Zbuf, 1 Face, 2 Back, 3 normal, 4/5 extended) */
    uint8_t n_exec;             /* programs this draw ran (2 for two-sided blocks) */
    uint8_t pad0;
    uint16_t program;           /* last VU1 entry point (pairs) */
    uint16_t proreal;           /* v3: pass 5: index of the projector's ScnProReal in this tick,
                                   0xFFFF = none (v1/v2: padding) */
    uint32_t block_flags;       /* block->flags at draw time (hidden bit etc.) */
    uint32_t material_flags;
    float uv_scroll[2];         /* block translationX/Y at draw time */
    float block_multiply[4];    /* block multiplyColor at draw time */
} ScnDraw;                      /* 64 bytes */

typedef struct ScnMiss {        /* a packet-add call the recorder could not tie to a draw */
    uint32_t what;              /* 1 TransData without a pending draw, 2 Parts without a hook,
                                   3 (v3) an indexed block (flag 0x10): its geometry table is not captured */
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
    uint32_t present;           /* displayed-frame counter when the walk ended; in det mode the
                                   GS has drawn the chain then, and frame present + 1 shows it */
} ScnDeviceStat;

typedef struct ScnRawStat {     /* a raw-GS producer seen this tick: return address and count */
    uint32_t chokepoint;        /* 1 nmlModelDirectSend, 2 sceVif1PkOpenDirectCode,
                                   3 sceVif1PkOpenDirectHLCode, 4 DMA start (game side),
                                   5 sceGifPkInit / GIF packet */
    uint32_t callsite;
    uint32_t count;
    uint32_t qwords;
} ScnRawStat;

/* v3: the ProReal parameters a projected-texture pass (5) used: the
 * projector layout's NmlProRealParam (include/main/nml_model_set.h) as it was
 * when the pass drew. Notable fields of param: projection_transform (+0x40, a
 * 4x4 the receiver's placement is multiplied by: VU1 0x3ec gets
 * projection_transform x place), normal_transform (+0x80, replaces the light
 * normal matrix), block_material_data (+0xc0, 4 qwords to VU1 0x3d1 in place
 * of the light colors), projection_entry (+0x11c), texture_gs_parameters
 * (+0x130: TEX0 and CLAMP values), +0x140 (one qword to VU1, as is),
 * reference_point (+0x190), bounds_min / bounds_max (+0x1a0 / +0x1b0, the
 * culling box), texture (+0x1c0), GS ALPHA (+0x1c8). */
typedef struct ScnProReal {
    uint32_t addr;              /* identity within a tick */
    uint32_t pad;
    uint64_t texture_key;       /* SCN_ASSET_TEXTURE key when param's texture is an XTX set, else 0 */
    uint8_t param[0x1d0];
} ScnProReal;                   /* 480 bytes */

/* ---- v4: the raw GS stream (pc/src/pc_gs_tap.inc) ----
 *
 * A GS segment is everything the game's GS did for one VIF1 packet chain (and
 * what reached it between that chain's end and the next chain's start: GIF
 * DMA, display readouts), in the order the GS did it, minus the vertex data
 * of nml model programs (the renderer draws those from the scene snapshot).
 * A segment is a ScnGsSegment header and `records` records, each starting
 * with a ScnGsRec; `size` is the header and its records in bytes, a multiple
 * of 4. Vertices are after the GS's own set-up: window coordinates (pixels,
 * XYOFFSET removed) and, in widescreen, after the 2D squeeze. */
enum {                          /* ScnGsRec.kind */
    SCN_GS_STATE = 1,           /* ScnGsState: the drawing state of the primitives that follow */
    SCN_GS_PRIM = 2,            /* ScnGsPrim + count ScnGsVertex: primitives of one type */
    SCN_GS_UPLOAD = 3,          /* ScnGsUpload: a host-to-local transfer, its bytes an arena asset */
    SCN_GS_COPY = 4,            /* ScnGsCopy: a local-to-local transfer */
    SCN_GS_CLUT = 5,            /* ScnGsClut: a CLUT load (TEX0 or TEX2 write with CLD) */
    SCN_GS_MODEL = 6,           /* ScnGsModel: nml model programs drew here */
    SCN_GS_DISPLAY = 7,         /* ScnGsDisplay: the display registers at a vsync readout */
    SCN_GS_RESET = 8,           /* GIF reset (no payload) */
    SCN_GS_ANCHOR = 9           /* v5, ScnGsAnchor: a placement tag of the game's (pc/src/pc_ws.c) */
};

typedef struct ScnGsSegment {
    char magic[4];              /* "GSEG" */
    uint32_t size;              /* header + records, bytes */
    uint32_t chain_tick;        /* recorder tick that built the chain (0 = unknown) */
    uint32_t chain_start;       /* the chain's first tag address */
    uint32_t serial;            /* segments since capture began */
    uint32_t records;
    uint32_t flags;             /* 1: records were dropped (the segment outgrew its buffer) */
    uint32_t model_progs;       /* nml model programs that drew in this chain */
} ScnGsSegment;                 /* 32 bytes */

typedef struct ScnGsRec {
    uint16_t kind;              /* SCN_GS_* */
    uint16_t pad;
    uint32_t size;              /* this record with its payload, bytes (multiple of 4) */
} ScnGsRec;                     /* 8 bytes */

enum {                          /* ScnGsState.flags */
    SCN_GSF_IIP = 1, SCN_GSF_TME = 2, SCN_GSF_FGE = 4, SCN_GSF_ABE = 8, SCN_GSF_FST = 0x10,
    SCN_GSF_CTXT = 0x20, SCN_GSF_LINEAR = 0x40, SCN_GSF_COLCLAMP = 0x80, SCN_GSF_PABE = 0x100,
    SCN_GSF_FBA = 0x200, SCN_GSF_ZTE = 0x400, SCN_GSF_ZMSK = 0x800, SCN_GSF_ATE = 0x1000,
    SCN_GSF_DATE = 0x2000, SCN_GSF_DATM = 0x4000, SCN_GSF_TCC = 0x8000, SCN_GSF_AEM = 0x10000,
    SCN_GSF_SQUEEZED = 0x20000  /* widescreen: the GS squeezed this 2D by 3/4 about the centre */
};

typedef struct ScnGsState {     /* the GS's DrawState for the primitives that follow (decoded) */
    ScnGsRec r;
    uint32_t flags;             /* SCN_GSF_* */
    uint32_t fbp, fbw, fpsm, fbmsk;     /* FRAME: base in blocks (FBP x 32), width in 64 px */
    uint32_t zbp, zpsm, ztst;           /* ZBUF base in blocks, PSM (0x30..0x3A), TEST.ZTST */
    uint32_t atst, aref, afail;
    uint32_t a_a, a_b, a_c, a_d, a_fix; /* ALPHA */
    uint32_t tfx;
    uint32_t tbp, tbw, tpsm, tw, th;    /* texture base (blocks), width (64 px), PSM, size */
    uint32_t cbp, cpsm, csm, csa;       /* CLUT fields of TEX0 */
    uint32_t wms, wmt, minu, maxu, minv, maxv;  /* CLAMP (after any widescreen narrowing) */
    uint32_t ta0, ta1;                  /* TEXA */
    uint32_t fogcol;
    int32_t scx0, scx1, scy0, scy1;     /* SCISSOR (after any widescreen narrowing) */
    uint32_t prim;              /* the PRIM bits in force (for reference) */
    uint64_t tex0;              /* TEX0 as written (the CLUT and texture fields above come from it) */
    /* v5: the widescreen squeeze of the primitives that follow: the GS drew x = cx + (x0 - cx) ws_sq
       + ws_shift with cx = fbw x 32, x0 being the game's own coordinate (ws_sq 0: unknown, v4) */
    float ws_sq;
    float ws_shift;
    int32_t pre_scx0, pre_scx1;         /* SCISSOR x before the squeeze */
} ScnGsState;                   /* v5: 192 bytes (v4: 176) */

typedef struct ScnGsVertex {
    float x, y;                 /* window coordinates, pixels (12.4 GS units / 16, XYOFFSET removed) */
    uint32_t z;                 /* GS Z (32-bit as kicked) */
    uint8_t r, g, b, a;         /* RGBAQ colour */
    float s, t, q;              /* STQ, or with FST: U, V in texels and q = 1 */
    uint32_t f;                 /* fog value (FOG / XYZF) */
} ScnGsVertex;                  /* 32 bytes */

typedef struct ScnGsPrim {
    ScnGsRec r;
    uint32_t type;              /* 0 point, 1 line, 3 triangle, 6 sprite */
    uint32_t count;             /* vertices that follow: 1, 2 or 3 per primitive */
} ScnGsPrim;                    /* 16 bytes, then count ScnGsVertex */

typedef struct ScnGsUpload {
    ScnGsRec r;
    uint32_t dbp, dbw, dpsm, dsx, dsy, w, h;    /* BITBLTBUF destination, TRXPOS, TRXREG */
    uint32_t bytes;             /* data bytes (fewer than w x h x bpp when the transfer was cut short) */
    uint32_t flags;             /* 1: a full-frame 4:3 picture the GS squeezes in widescreen */
    uint32_t pad;
    uint64_t key;               /* SCN_ASSET_GSDATA key (XXH3-64 of the bytes) */
} ScnGsUpload;                  /* 56 bytes */

typedef struct ScnGsCopy {
    ScnGsRec r;
    uint64_t bitbltbuf, trxpos, trxreg;
} ScnGsCopy;                    /* 32 bytes */

typedef struct ScnGsClut {
    ScnGsRec r;
    uint64_t tex0, texclut;
} ScnGsClut;                    /* 24 bytes */

typedef struct ScnGsModel {
    ScnGsRec r;
    uint32_t progs;             /* nml model programs that drew since the last record */
    uint32_t prims;             /* their primitives */
    uint32_t fbp, fbw, fpsm, zbp;   /* FRAME and ZBUF of the last of them */
    int32_t scx0, scx1, scy0, scy1;
} ScnGsModel;                   /* 48 bytes */

/* v5: placement tags (research 35). The game brackets 2D whose place on a wide screen it
 * knows with a push and a pop (GS NOP writes, pc/src/pc_ws.c); a reader keeps a stack per
 * segment. Untagged primitives keep the GS's own placement (SCN_ANCHOR_DEFAULT). */
enum {                          /* ScnGsAnchor.cls */
    SCN_ANCHOR_DEFAULT = 0,     /* the GS's verdict: squeezed 2D centered, the rest as the 3D */
    SCN_ANCHOR_CENTER = 1,      /* the 4:3 shape, centered */
    SCN_ANCHOR_LEFT = 2,        /* the 4:3 shape at its distance from the HUD area's left edge */
    SCN_ANCHOR_RIGHT = 3,       /* ... from its right edge */
    SCN_ANCHOR_STRETCH = 4,     /* the 4:3 frame stretched over the whole width (fades, tints) */
    SCN_ANCHOR_FRAME = 5,       /* screen copies and passes: the whole frame, copies included */
    SCN_ANCHOR_WORLD = 6,       /* placed by the 3D projection (particles, shadows) */
    SCN_ANCHOR_FOLLOW = 7       /* 2D around a projected point (placed by the game: as Default) */
};
enum {                          /* ScnGsAnchor.op */
    SCN_ANCHOR_PUSH = 0,
    SCN_ANCHOR_POP = 1,
    SCN_ANCHOR_FRAMEMODE = 2    /* cls is a SCN_FRAME_* for the frame being drawn */
};
enum {
    SCN_FRAME_FULL = 0,         /* the whole width */
    SCN_FRAME_PILLARBOX = 1     /* a 4:3-only screen: black outside the 4:3 middle */
};
typedef struct ScnGsAnchor {
    ScnGsRec r;
    uint32_t op, cls;
    uint32_t param, pad;        /* reserved, 0 */
} ScnGsAnchor;                  /* 24 bytes */

typedef struct ScnGsDisplay {
    ScnGsRec r;
    uint64_t pmode, dispfb, display;
} ScnGsDisplay;                 /* 32 bytes */

#endif
