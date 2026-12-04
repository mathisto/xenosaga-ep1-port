/* PC port: the raw GS stream for the HD renderer (included by pc_gs.c).
 *
 * With the scene recorder on (XENO_PC_SCENE_CAPTURE, pc_scene.c) the GS also
 * records what it does for each VIF1 packet chain, in GS order, as one
 * segment of the capture's GS section (format 4, pc_scene_format.h):
 * the drawing state and vertices of every primitive that an nml model
 * program did not draw (2D, text, windows, particles, drop shadows, fades,
 * screen copies), host-to-local uploads (their bytes go into the asset arena
 * once per content), local copies, CLUT loads, display readouts, and a
 * marker wherever nml model programs drew, with how many ran. The HD renderer
 * replays the segment around its own 3D (src/gs/gs_layer.* there).
 *
 * Which primitives belong to the model programs: VU1 tags every XGKICK with
 * the program it came from (pc_gs_vu1_tag, set at MSCAL in pc_vu1.c: GsKick
 * and GsKickWide, entries 0 and 5, are raw; every other entry is a model
 * program and gets a serial). The tag travels with the data through the GIF
 * queue, so the GIF thread knows it when it assembles each primitive.
 *
 * Threads: the device thread marks chain starts and ends in the GIF queue
 * (gstap_chain); everything else runs on the GIF thread, which closes a
 * segment at its chain's end and hands it to the scene writer (gstap_drain,
 * on the EE thread at the next snapshot). In deterministic mode the device
 * thread waits for the GS at every chain end (pc_scene_dev_chain), so the
 * segment is complete before the chain's device record is taken and the
 * stream is the same in every run.
 *
 * XENO_PC_SCENE_GS=0 turns the tap off while the recorder stays on.
 */
#ifndef XXH_INLINE_ALL
#define XXH_INLINE_ALL
#endif
#include <xxhash.h>

int gstap_on;
static volatile int gstap_forget;          /* EE: the writer forgot its assets (a resend): so do we */

/* ---- the open segment (GIF thread) ---- */
#define TAP_SEG_MAX (3u << 20)              /* records beyond this are dropped (flag 1) */
static uint8_t *tap_buf;
static uint32_t tap_n, tap_cap, tap_records, tap_flags, tap_tick, tap_start, tap_serial;
static uint32_t tap_model_progs;
/* new upload bytes of this segment: (key, size) then the bytes, 16-aligned */
static uint8_t *tap_blob;
static uint32_t tap_blob_n, tap_blob_cap;
static uint32_t tap_tag;                    /* the GIF queue entry being parsed: TAP_MODEL | serial */
#define TAP_MODEL 0x80000000u
static uint32_t tap_model_seen, tap_model_said;  /* last model serial parsed / reported */
static uint32_t tap_model_prims;
static ScnGsModel tap_model_last;           /* FRAME etc. of the last model primitive */
static ScnGsState tap_state_last;
static int tap_state_valid;
static int tap_clut_dirty = 1;              /* local memory may have changed since the last CLUT record */
static uint32_t tap_last_at;                /* offset and kind of the newest record (0: none) */
static uint16_t tap_last_kind;

/* uploads seen (content keys): their bytes go out once */
#define TAP_KNOWN_BITS 15
static uint64_t tap_known[1u << TAP_KNOWN_BITS];
static uint32_t tap_known_n;

static int tap_known_test_set(uint64_t k)
{
    uint32_t i = (uint32_t)(k ^ (k >> 31)) & ((1u << TAP_KNOWN_BITS) - 1);

    if (!k)
        k = 1;
    while (tap_known[i]) {
        if (tap_known[i] == k)
            return 1;
        i = (i + 1) & ((1u << TAP_KNOWN_BITS) - 1);
    }
    if (tap_known_n > (3u << TAP_KNOWN_BITS) / 4) {    /* full: forget, and send again */
        memset(tap_known, 0, sizeof(tap_known));
        tap_known_n = 0;
        i = (uint32_t)(k ^ (k >> 31)) & ((1u << TAP_KNOWN_BITS) - 1);
    }
    tap_known[i] = k;
    tap_known_n++;
    return 0;
}

static void *tap_grow(uint8_t **buf, uint32_t *n, uint32_t *cap, uint32_t add)
{
    if (*n + add > *cap) {
        uint32_t c = *cap ? *cap : 65536;
        uint8_t *nb;

        while (c < *n + add)
            c *= 2;
        nb = realloc(*buf, c);
        if (!nb)
            return NULL;
        *buf = nb;
        *cap = c;
    }
    *n += add;
    return *buf + *n - add;
}

/* a record of `size` bytes (multiple of 4), its ScnGsRec filled in */
static void *tap_rec(uint16_t kind, uint32_t size)
{
    ScnGsRec *r;

    if (tap_n + size > TAP_SEG_MAX) {
        tap_flags |= 1;
        return NULL;
    }
    if (!tap_n)
        tap_grow(&tap_buf, &tap_n, &tap_cap, sizeof(ScnGsSegment));
    r = tap_grow(&tap_buf, &tap_n, &tap_cap, size);
    if (!r)
        return NULL;
    memset(r, 0, size);
    r->kind = kind;
    r->size = size;
    tap_records++;
    tap_last_at = (uint32_t)((uint8_t *)r - tap_buf);
    tap_last_kind = kind;
    return r;
}

/* model programs drew since the last record: say so before anything else */
static void tap_model_flush(void)
{
    ScnGsModel *m;

    if (tap_model_seen == tap_model_said)
        return;
    m = tap_rec(SCN_GS_MODEL, sizeof(*m));
    if (m) {
        ScnGsRec r = m->r;

        *m = tap_model_last;
        m->r = r;
        m->progs = (tap_model_seen - tap_model_said) & 0x7FFFFFFFu;
        m->prims = tap_model_prims;
    }
    tap_model_progs += (tap_model_seen - tap_model_said) & 0x7FFFFFFFu;
    tap_model_said = tap_model_seen;
    tap_model_prims = 0;
}

/* ---- the GIF thread's hooks ---- */

/* a GIF queue entry starts: which program it came from (model serials count up from 1) */
static void tap_entry(uint32_t tag)
{
    tap_tag = tag;
    if (tag & TAP_MODEL)
        tap_model_seen = tag & ~TAP_MODEL;
}

static void tap_state(const DrawState *d, int squeezed, float sq, float shift, int pre_scx0, int pre_scx1)
{
    ScnGsState s;

    memset(&s, 0, sizeof(s));
    s.flags = (d->iip ? SCN_GSF_IIP : 0) | (d->tme ? SCN_GSF_TME : 0) | (d->fge ? SCN_GSF_FGE : 0) |
              (d->abe ? SCN_GSF_ABE : 0) | (d->fst ? SCN_GSF_FST : 0) | (d->ctxt ? SCN_GSF_CTXT : 0) |
              (d->linear ? SCN_GSF_LINEAR : 0) | (d->colclamp ? SCN_GSF_COLCLAMP : 0) |
              (d->pabe ? SCN_GSF_PABE : 0) | (BITS(d->cx.fba, 0, 1) ? SCN_GSF_FBA : 0) |
              (d->zte ? SCN_GSF_ZTE : 0) | (d->zmsk ? SCN_GSF_ZMSK : 0) | (d->ate ? SCN_GSF_ATE : 0) |
              (d->date ? SCN_GSF_DATE : 0) | (d->datm ? SCN_GSF_DATM : 0) | (d->tcc ? SCN_GSF_TCC : 0) |
              (d->aem ? SCN_GSF_AEM : 0) | (squeezed ? SCN_GSF_SQUEEZED : 0);
    s.fbp = d->fbp; s.fbw = d->fbw; s.fpsm = d->fpsm; s.fbmsk = d->fbmsk;
    s.zbp = d->zbp; s.zpsm = d->zpsm; s.ztst = d->ztst;
    s.atst = d->atst; s.aref = d->aref; s.afail = d->afail;
    s.a_a = d->a_a; s.a_b = d->a_b; s.a_c = d->a_c; s.a_d = d->a_d; s.a_fix = d->a_fix;
    s.tfx = d->tfx;
    s.tbp = d->tbp; s.tbw = d->tbw; s.tpsm = d->tpsm; s.tw = (uint32_t)d->tw; s.th = (uint32_t)d->th;
    s.cbp = BITS(d->cx.tex0, 37, 14); s.cpsm = BITS(d->cx.tex0, 51, 4); s.csm = BITS(d->cx.tex0, 55, 1);
    s.csa = d->csa;
    s.wms = d->wms; s.wmt = d->wmt; s.minu = (uint32_t)d->minu; s.maxu = (uint32_t)d->maxu;
    s.minv = (uint32_t)d->minv; s.maxv = (uint32_t)d->maxv;
    s.ta0 = d->ta0; s.ta1 = d->ta1;
    s.fogcol = (uint32_t)d->fogcol;
    s.scx0 = d->scx0; s.scx1 = d->scx1; s.scy0 = d->scy0; s.scy1 = d->scy1;
    s.prim = (uint32_t)(r_prmodecont ? r_prim : (r_prmode | (r_prim & 7)));
    s.tex0 = d->cx.tex0;
    s.ws_sq = sq;               /* v5: how the GS squeezed what follows, and its scissor before */
    s.ws_shift = shift;
    s.pre_scx0 = pre_scx0;
    s.pre_scx1 = pre_scx1;
    if (tap_state_valid && memcmp(&s.flags, &tap_state_last.flags, sizeof(s) - sizeof(ScnGsRec)) == 0)
        return;
    tap_state_last = s;
    tap_state_valid = 1;
    {
        ScnGsState *o = tap_rec(SCN_GS_STATE, sizeof(*o));

        if (o) {
            ScnGsRec r = o->r;

            *o = s;
            o->r = r;
        } else {
            tap_state_valid = 0;    /* dropped: say it again next time */
        }
    }
}

#define TAP_U8(c) ((uint8_t)((c) <= 0 ? 0 : (c) >= 255 ? 255 : (c)))

/* a primitive the GS is about to draw (after the widescreen squeeze sq, shift) */
static void tap_prim(const GsCmd *cmd, int n, int squeezed, float sq, float shift, int pre_scx0, int pre_scx1)
{
    ScnGsPrim *open;
    ScnGsVertex *v;
    int k;

    if (tap_tag & TAP_MODEL) {
        tap_model_prims++;
        tap_model_last.fbp = cmd->st.fbp;
        tap_model_last.fbw = cmd->st.fbw;
        tap_model_last.fpsm = cmd->st.fpsm;
        tap_model_last.zbp = cmd->st.zbp;
        tap_model_last.scx0 = cmd->st.scx0;
        tap_model_last.scx1 = cmd->st.scx1;
        tap_model_last.scy0 = cmd->st.scy0;
        tap_model_last.scy1 = cmd->st.scy1;
        return;
    }
    tap_model_flush();
    tap_state(&cmd->st, squeezed, sq, shift, pre_scx0, pre_scx1);
    open = tap_last_kind == SCN_GS_PRIM ? (ScnGsPrim *)(tap_buf + tap_last_at) : NULL;
    if (!open || open->type != (uint32_t)cmd->type || tap_last_at + open->r.size != tap_n) {
        open = tap_rec(SCN_GS_PRIM, sizeof(ScnGsPrim));
        if (!open)
            return;
        open->type = (uint32_t)cmd->type;
    }
    if (tap_n + (uint32_t)n * sizeof(ScnGsVertex) > TAP_SEG_MAX) {
        tap_flags |= 1;
        return;
    }
    {
        uint32_t at = tap_last_at;

        v = tap_grow(&tap_buf, &tap_n, &tap_cap, (uint32_t)n * sizeof(ScnGsVertex));
        open = (ScnGsPrim *)(tap_buf + at);     /* the buffer may have moved */
    }
    if (!v) {
        tap_flags |= 1;
        return;
    }
    for (k = 0; k < n; k++) {
        const GsVertex *g = &cmd->v[k];
        double z = g->z;

        v[k].x = g->x;
        v[k].y = g->y;
        v[k].z = z <= 0 ? 0 : z >= 4294967295.0 ? 0xFFFFFFFFu : (uint32_t)z;
        v[k].r = TAP_U8(g->r); v[k].g = TAP_U8(g->g); v[k].b = TAP_U8(g->b); v[k].a = TAP_U8(g->a);
        if (cmd->st.fst) {
            v[k].s = g->u; v[k].t = g->v; v[k].q = 1.0f;
        } else {
            v[k].s = g->s; v[k].t = g->t; v[k].q = g->q;
        }
        v[k].f = (uint32_t)g->f;
    }
    open->count += (uint32_t)n;
    open->r.size += (uint32_t)n * sizeof(ScnGsVertex);
}

/* host-to-local uploads, gathered until complete */
static struct {
    int active;
    ScnGsUpload u;
    uint8_t *data;
    uint32_t got, expected, cap;
} tap_up;

static void tap_upload_end(void)
{
    ScnGsUpload *o;

    if (!tap_up.active)
        return;
    tap_up.active = 0;
    if (!tap_up.got)
        return;
    tap_model_flush();
    tap_up.u.bytes = tap_up.got;
    tap_up.u.key = XXH3_64bits(tap_up.data, tap_up.got);
    if (!tap_up.u.key)
        tap_up.u.key = 1;
    if (!tap_known_test_set(tap_up.u.key)) {
        uint32_t pad = (16u - (tap_up.got & 15u)) & 15u;
        uint8_t *b = tap_grow(&tap_blob, &tap_blob_n, &tap_blob_cap, 16u + tap_up.got + pad);

        if (b) {
            memcpy(b, &tap_up.u.key, 8);
            memcpy(b + 8, &tap_up.got, 4);
            memset(b + 12, 0, 4);
            memcpy(b + 16, tap_up.data, tap_up.got);
            memset(b + 16 + tap_up.got, 0, pad);
        }
    }
    o = tap_rec(SCN_GS_UPLOAD, sizeof(*o));
    if (o) {
        ScnGsRec r = o->r;

        *o = tap_up.u;
        o->r = r;
    }
}

static void tap_upload_begin(const TrxState *t, uint32_t expected, int ws)
{
    tap_upload_end();
    tap_clut_dirty = 1;
    memset(&tap_up.u, 0, sizeof(tap_up.u));
    tap_up.u.dbp = t->bp; tap_up.u.dbw = t->bw; tap_up.u.dpsm = t->psm;
    tap_up.u.dsx = t->sx; tap_up.u.dsy = t->sy; tap_up.u.w = t->w; tap_up.u.h = t->h;
    tap_up.u.flags = ws ? 1u : 0u;
    tap_up.expected = expected;
    tap_up.got = 0;
    if (expected > tap_up.cap) {
        uint8_t *nb = realloc(tap_up.data, expected);

        if (!nb)
            return;
        tap_up.data = nb;
        tap_up.cap = expected;
    }
    tap_up.active = 1;
}

static void tap_upload_data(const uint8_t *p, uint32_t bytes)
{
    uint32_t n;

    if (!tap_up.active)
        return;
    n = tap_up.expected - tap_up.got;
    if (n > bytes)
        n = bytes;
    memcpy(tap_up.data + tap_up.got, p, n);
    tap_up.got += n;
    if (tap_up.got >= tap_up.expected)
        tap_upload_end();
}

static void tap_copy(uint64_t bitbltbuf, uint64_t trxpos, uint64_t trxreg)
{
    ScnGsCopy *o;

    tap_upload_end();
    tap_model_flush();
    tap_clut_dirty = 1;
    o = tap_rec(SCN_GS_COPY, sizeof(*o));
    if (o) {
        o->bitbltbuf = bitbltbuf;
        o->trxpos = trxpos;
        o->trxreg = trxreg;
    }
}

/* CLUT loads: the game writes TEX0 with CLD on nearly every draw; a load that
 * repeats the last one (same CLUT fields, same TEXCLUT, local memory not
 * written since) changes nothing, so only the first is recorded */
static uint64_t tap_clut_last, tap_clut_last_texclut;

static void tap_clut(uint64_t tex0, uint64_t texclut)
{
    ScnGsClut *o;
    /* the fields a CLUT load depends on: PSM (20-25) and CBP..CLD (37-63) */
    uint64_t key = tex0 & ~((1ull << 20) - 1) & ~(((1ull << 11) - 1) << 26);

    if (!tap_clut_dirty && key == tap_clut_last && texclut == tap_clut_last_texclut)
        return;
    tap_clut_last = key;
    tap_clut_last_texclut = texclut;
    tap_clut_dirty = 0;
    tap_model_flush();
    o = tap_rec(SCN_GS_CLUT, sizeof(*o));
    if (o) {
        o->tex0 = tex0;
        o->texclut = texclut;
    }
}

static void tap_display(uint64_t pmode, uint64_t dispfb, uint64_t display)
{
    ScnGsDisplay *o;

    tap_model_flush();
    o = tap_rec(SCN_GS_DISPLAY, sizeof(*o));
    if (o) {
        o->pmode = pmode;
        o->dispfb = dispfb;
        o->display = display;
    }
}

/* v5: an anchor tag of the game's (pc_ws.c), in GS order */
static void tap_anchor(uint32_t lo)
{
    ScnGsAnchor *o;

    tap_upload_end();
    tap_model_flush();
    o = tap_rec(SCN_GS_ANCHOR, sizeof(*o));
    if (o) {
        o->op = (lo >> 28) & 3;
        o->cls = (lo >> 24) & 15;
    }
}

static void tap_reset(void)
{
    tap_model_flush();
    tap_rec(SCN_GS_RESET, sizeof(ScnGsRec));
}

/* ---- segments: GIF thread -> scene writer ---- */
#define TAP_QUEUE 64
static uint8_t *tap_q[TAP_QUEUE];          /* closed segments: ScnGsSegment + records, then blobs */
static uint32_t tap_q_size[TAP_QUEUE], tap_q_blobs[TAP_QUEUE];
static uint32_t tap_q_w, tap_q_r;
static pthread_mutex_t tap_q_lock = PTHREAD_MUTEX_INITIALIZER;
static uint32_t tap_q_dropped;

static void tap_close(void)
{
    ScnGsSegment *h;
    uint8_t *seg;

    tap_upload_end();
    tap_model_flush();
    if (!tap_n)
        tap_grow(&tap_buf, &tap_n, &tap_cap, sizeof(ScnGsSegment));
    h = (ScnGsSegment *)tap_buf;
    memcpy(h->magic, "GSEG", 4);
    h->size = tap_n;
    h->chain_tick = tap_tick;
    h->chain_start = tap_start;
    h->serial = tap_serial++;
    h->records = tap_records;
    h->flags = tap_flags;
    h->model_progs = tap_model_progs;
    seg = malloc((size_t)tap_n + tap_blob_n);
    if (seg) {
        memcpy(seg, tap_buf, tap_n);
        memcpy(seg + tap_n, tap_blob, tap_blob_n);
        pthread_mutex_lock(&tap_q_lock);
        if (tap_q_w - tap_q_r >= TAP_QUEUE) {     /* nobody drains: drop the oldest */
            free(tap_q[tap_q_r % TAP_QUEUE]);
            tap_q_r++;
            tap_q_dropped++;
        }
        tap_q[tap_q_w % TAP_QUEUE] = seg;
        tap_q_size[tap_q_w % TAP_QUEUE] = tap_n;
        tap_q_blobs[tap_q_w % TAP_QUEUE] = tap_blob_n;
        tap_q_w++;
        pthread_mutex_unlock(&tap_q_lock);
    }
    tap_n = tap_records = tap_flags = tap_blob_n = tap_model_progs = 0;
    tap_tick = tap_start = 0;
    tap_state_valid = 0;
    tap_clut_dirty = 1;     /* every segment states its own CLUT */
    tap_last_at = 0;
    tap_last_kind = 0;
}

/* chain markers, in GIF order */
static void tap_chain_mark(int end, uint32_t tick, uint32_t start)
{
    if (gstap_forget) {
        memset(tap_known, 0, sizeof(tap_known));
        tap_known_n = 0;
        gstap_forget = 0;
    }
    if (!end) {
        tap_tick = tick;
        tap_start = start;
        return;
    }
    if (!tap_tick) {
        tap_tick = tick;
        tap_start = start;
    }
    tap_close();
}

/* ---- the device thread's side ---- */

void gstap_chain(int end, uint32_t tick, uint32_t start)
{
    if (!gstap_on)
        return;
    if (gif_threaded)
        gq_put_special(GQ_TAP, (uint64_t)tick | (uint64_t)start << 32, (uint64_t)end);
    else
        tap_chain_mark(end, tick, start);
}

/* ---- the scene writer's side (EE thread, pc_scene.c) ----
 * Moves closed segments into the snapshot at w (up to lim) and their new
 * upload bytes into the arena through put(key, bytes, n). Returns the bytes
 * written. Segments that do not fit wait for the next snapshot. */
uint32_t gstap_drain(uint8_t *w, uint8_t *lim, void (*put)(uint64_t key, const void *p, uint32_t n))
{
    uint8_t *w0 = w;

    for (;;) {
        uint8_t *seg;
        uint32_t size, blobs, off;

        pthread_mutex_lock(&tap_q_lock);
        if (tap_q_r == tap_q_w) {
            pthread_mutex_unlock(&tap_q_lock);
            break;
        }
        size = tap_q_size[tap_q_r % TAP_QUEUE];
        if (w + size > lim && w != w0) {
            pthread_mutex_unlock(&tap_q_lock);
            break;
        }
        seg = tap_q[tap_q_r % TAP_QUEUE];
        blobs = tap_q_blobs[tap_q_r % TAP_QUEUE];
        tap_q_r++;
        pthread_mutex_unlock(&tap_q_lock);
        for (off = 0; off + 16 <= blobs;) {
            uint64_t key;
            uint32_t n;

            memcpy(&key, seg + size + off, 8);
            memcpy(&n, seg + size + off + 8, 4);
            put(key, seg + size + off + 16, n);
            off += 16 + ((n + 15u) & ~15u);
        }
        if (w + size <= lim) {
            memcpy(w, seg, size);
            w += size;
        } else {
            tap_q_dropped++;    /* larger than a whole snapshot: lost */
        }
        free(seg);
    }
    return (uint32_t)(w - w0);
}

void gstap_forget_sent(void)
{
    gstap_forget = 1;
}

uint32_t gstap_dropped(void)
{
    return tap_q_dropped;
}

void gstap_init(void)
{
    const char *e = getenv("XENO_PC_SCENE_GS");

    gstap_on = !(e && *e == '0');
    if (gstap_on)
        pc_log("scene capture: GS stream on (XENO_PC_SCENE_GS=0 turns it off)");
}
