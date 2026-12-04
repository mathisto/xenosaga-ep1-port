"""Reads what scene_reader -o wrote (ticks.bin, assets.bin): pc/src/pc_scene_format.h.

Phase 3 spike tooling. numpy only.
"""
import struct
import numpy as np

SLOT = np.dtype([("seq", "<u8"), ("size", "<u4"), ("tick", "<u4"), ("t_publish_ns", "<u8"), ("arena_head", "<u8")])
TICK_V1 = np.dtype([
    ("magic", "S4"), ("version", "<u4"), ("tick", "<u4"), ("game_frame", "<u4"), ("vsync", "<u4"), ("present", "<u4"),
    ("flush_in_frame", "<u4"),
    ("n_views", "<u4"), ("n_inst", "<u4"), ("n_draw", "<u4"), ("n_matrix", "<u4"), ("n_light", "<u4"), ("n_fog", "<u4"),
    ("n_miss", "<u4"), ("n_device", "<u4"), ("n_raw", "<u4"),
    ("off_views", "<u4"), ("off_inst", "<u4"), ("off_draw", "<u4"), ("off_matrix", "<u4"), ("off_light", "<u4"),
    ("off_fog", "<u4"), ("off_miss", "<u4"), ("off_device", "<u4"), ("off_raw", "<u4"),
    ("cnt_parts", "<u4"), ("cnt_execprog", "<u4"), ("cnt_progs", "<u4"), ("cnt_transdata", "<u4"),
    ("cnt_entries", "<u4"), ("cnt_culled", "<u4"), ("packet_base", "<u4"), ("assets_sent", "<u4"),
    ("asset_bytes", "<u4"), ("matrix_tables_sent", "<u4"), ("matrix_tables_reused", "<u4"),
    ("ee_ns_hooks", "<u8"), ("ee_ns_serialize", "<u8"), ("t_flush_begin_ns", "<u8"), ("t_flush_end_ns", "<u8"),
    ("delta_base_seq", "<u8"), ("flags", "<u4"), ("pad", "<u4")])     # flags: v2 (0 in v1); v1, v2: 192 bytes
TICK = np.dtype(TICK_V1.descr + [("n_proreal", "<u4"), ("off_proreal", "<u4"), ("refl_rot_x", "<f4"),
                                 ("refl_rot_y", "<f4"), ("gs_bytes", "<u4"), ("off_gs", "<u4"),
                                 ("ws_aspect", "<f4"), ("tick_flags", "<u4"),
                                 ("pad3", "<u4", 8)])     # v3-v5: 256 bytes (gs_* 0 in v3, ws_* 0 before v5)
VIEW = np.dtype([("viewport", "<u4"), ("camera_addr", "<u4"), ("view_matrix", "<f4", (4, 4)),
                 ("camera_to_world", "<f4", (4, 4)), ("position", "<f4", 4), ("rotation", "<f4", 4),
                 ("screen_scale", "<f4", 4), ("screen_offset", "<f4", 4), ("near", "<f4"), ("far", "<f4"),
                 ("fov", "<f4"), ("pad", "<f4"), ("pad2", "<u4", 2)])
INST = np.dtype([
    ("instance_id", "<u8"), ("model_key", "<u8"), ("texture_key", "<u8"), ("kind", "<u4"), ("entry_index", "<u4"),
    ("owner", "<u4"), ("callsite", "<u4"), ("model_addr", "<u4"), ("nth", "<u4"), ("render_status", "<u4"),
    ("render_level", "<u4"), ("window", "<u4"), ("light", "<u4"), ("fog", "<u4"), ("matrix_first", "<u4"),
    ("matrix_count", "<u4"), ("transparency_bits", "<u4"), ("matrix_hash", "<u8"), ("alpha", "<u8"),
    ("place", "<f4", (4, 4)), ("multiply_color", "<f4", 4), ("point_position", "<f4", 12),
    ("point_color", "<f4", 12), ("view_alpha", "<f4", 4), ("view_flags", "<f4", 4),
    ("owner_kind", "<u4"), ("owner_serial", "<u4"), ("refl_transparency", "<f4"), ("default_block_alpha", "<f4"),
    ("alpha_limit", "<f4"), ("pixel_alpha", "<i4"), ("special_block_alpha", "<f4"), ("part_pixel_alpha_count", "<u4"),
    ("part_pixel_alpha", "<u4", 4)])       # v3: 352 bytes
INST_V1 = np.dtype([(n, INST.fields[n][0]) for n in INST.names[:INST.names.index("owner_kind")]])   # v1, v2
OWNER_NAMES = {0: "none", 1: "actor", 2: "map unit", 3: "map", 4: "effect", 5: "battle map"}
DRAW = np.dtype([
    ("mesh_key", "<u8"), ("draw_id", "<u8"), ("inst", "<u4"), ("block_index", "<u2"), ("pass", "u1"),
    ("viewport", "u1"), ("family", "u1"), ("row", "u1"), ("n_exec", "u1"), ("pad0", "u1"), ("program", "<u2"),
    ("proreal", "<u2"), ("block_flags", "<u4"), ("material_flags", "<u4"), ("uv_scroll", "<f4", 2),
    ("block_multiply", "<f4", 4)])
LIGHT = np.dtype([("color", "<f4", (4, 4)), ("direction", "<f4", (4, 4))])
FOG = np.dtype([("color", "<f4", 4), ("para", "<f4", 4), ("intensity", "<f4", 4)])
MISS = np.dtype([("what", "<u4"), ("callsite", "<u4"), ("block_addr", "<u4"), ("pad", "<u4")])
DEV = np.dtype([("chain_start", "<u4"), ("tick", "<u4"), ("mscal_model", "<u4"), ("mscal_kick", "<u4"),
                ("direct_codes", "<u4"), ("verts_path", "<u4", 4), ("present", "<u4")])
PROREAL = np.dtype([("addr", "<u4"), ("pad", "<u4"), ("texture_key", "<u8"), ("param", "u1", 0x1d0)])    # v3
RAW = np.dtype([("chokepoint", "<u4"), ("callsite", "<u4"), ("count", "<u4"), ("qwords", "<u4")])
ASSET = np.dtype([("kind", "<u4"), ("size", "<u4"), ("key", "<u8"), ("aux0", "<u4"), ("aux1", "<u4"),
                  ("tick", "<u4"), ("pad", "<u4")])
for dt, n in ((SLOT, 32), (TICK, 256), (TICK_V1, 192), (PROREAL, 480), (VIEW, 224), (INST, 352), (INST_V1, 304), (DRAW, 64), (DEV, 40), (ASSET, 32)):
    assert dt.itemsize == n, (dt, dt.itemsize, n)

PASS_NAMES = {1: "opaque", 2: "alpha-depth", 3: "alpha", 4: "shadow-tex", 5: "proreal", 6: "drop"}
FAMILY_NAMES = {1: "ENV", 2: "PLAIN", 3: "PROREAL", 4: "ADD_ENV", 5: "ADD", 6: "TEX_ENV", 7: "DROP"}


class Tick:
    def __init__(self, slot, buf):
        self.slot = slot
        self.buf = buf
        v = int(np.frombuffer(buf, "<u4", 1, 4)[0])
        h = np.frombuffer(buf, TICK if v >= 3 else TICK_V1, 1)[0]
        self.h = h

        def sec(off, n, dt):
            return np.frombuffer(buf, dt, int(h[n]), int(h[off])) if h[n] else np.zeros(0, dt)
        self.views = sec("off_views", "n_views", VIEW)
        self.inst = sec("off_inst", "n_inst", INST if int(h["version"]) >= 3 else INST_V1)
        self.draws = sec("off_draw", "n_draw", DRAW)
        self.matrix = (np.frombuffer(buf, "<f4", int(h["n_matrix"]) * 16, int(h["off_matrix"])).reshape(-1, 4, 4)
                       if h["n_matrix"] else np.zeros((0, 4, 4), "<f4"))
        self.lights = sec("off_light", "n_light", LIGHT)
        self.fogs = sec("off_fog", "n_fog", FOG)
        self.misses = sec("off_miss", "n_miss", MISS)
        self.device = sec("off_device", "n_device", DEV)
        self.raw = sec("off_raw", "n_raw", RAW)
        self.proreal = sec("off_proreal", "n_proreal", PROREAL) if v >= 3 else np.zeros(0, PROREAL)
        self.gs = buf[int(h["off_gs"]):int(h["off_gs"]) + int(h["gs_bytes"])] if v >= 4 and h["gs_bytes"] else b""

    def gs_segments(self):
        """the v4 GS section: [(segment header, [(kind, record bytes)])]"""
        return gs_segments(self.gs)

    def __getattr__(self, k):   # header fields
        return self.h[k]


# ---- v4: the raw GS stream (ScnGs*) ----
GS_SEG = np.dtype([("magic", "S4"), ("size", "<u4"), ("chain_tick", "<u4"), ("chain_start", "<u4"), ("serial", "<u4"),
                   ("records", "<u4"), ("flags", "<u4"), ("model_progs", "<u4")])
GS_KINDS = {1: "state", 2: "prim", 3: "upload", 4: "copy", 5: "clut", 6: "model", 7: "display", 8: "reset",
            9: "anchor"}
GS_STATE = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("flags", "<u4"),
                     ("fbp", "<u4"), ("fbw", "<u4"), ("fpsm", "<u4"), ("fbmsk", "<u4"),
                     ("zbp", "<u4"), ("zpsm", "<u4"), ("ztst", "<u4"), ("atst", "<u4"), ("aref", "<u4"), ("afail", "<u4"),
                     ("a_a", "<u4"), ("a_b", "<u4"), ("a_c", "<u4"), ("a_d", "<u4"), ("a_fix", "<u4"), ("tfx", "<u4"),
                     ("tbp", "<u4"), ("tbw", "<u4"), ("tpsm", "<u4"), ("tw", "<u4"), ("th", "<u4"),
                     ("cbp", "<u4"), ("cpsm", "<u4"), ("csm", "<u4"), ("csa", "<u4"),
                     ("wms", "<u4"), ("wmt", "<u4"), ("minu", "<u4"), ("maxu", "<u4"), ("minv", "<u4"), ("maxv", "<u4"),
                     ("ta0", "<u4"), ("ta1", "<u4"), ("fogcol", "<u4"), ("scx0", "<i4"), ("scx1", "<i4"),
                     ("scy0", "<i4"), ("scy1", "<i4"), ("prim", "<u4"), ("tex0", "<u8")])
GS_STATE_V4 = GS_STATE      # 176 bytes; v5 appends the widescreen squeeze (192)
GS_STATE = np.dtype(GS_STATE_V4.descr + [("ws_sq", "<f4"), ("ws_shift", "<f4"), ("pre_scx0", "<i4"),
                                         ("pre_scx1", "<i4")])
GS_ANCHOR = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("op", "<u4"), ("cls", "<u4"),
                      ("param", "<u4"), ("pad2", "<u4")])     # v5
GS_VERT = np.dtype([("x", "<f4"), ("y", "<f4"), ("z", "<u4"), ("rgba", "u1", 4), ("s", "<f4"), ("t", "<f4"),
                    ("q", "<f4"), ("f", "<u4")])
GS_PRIM = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("type", "<u4"), ("count", "<u4")])
GS_UPLOAD = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("dbp", "<u4"), ("dbw", "<u4"), ("dpsm", "<u4"),
                      ("dsx", "<u4"), ("dsy", "<u4"), ("w", "<u4"), ("h", "<u4"), ("bytes", "<u4"), ("flags", "<u4"),
                      ("pad2", "<u4"), ("key", "<u8")])
GS_COPY = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("bitbltbuf", "<u8"), ("trxpos", "<u8"),
                    ("trxreg", "<u8")])
GS_CLUT = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("tex0", "<u8"), ("texclut", "<u8")])
GS_MODEL = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("progs", "<u4"), ("prims", "<u4"),
                     ("fbp", "<u4"), ("fbw", "<u4"), ("fpsm", "<u4"), ("zbp", "<u4"),
                     ("scx0", "<i4"), ("scx1", "<i4"), ("scy0", "<i4"), ("scy1", "<i4")])
GS_DISPLAY = np.dtype([("kind", "<u2"), ("pad", "<u2"), ("size", "<u4"), ("pmode", "<u8"), ("dispfb", "<u8"),
                       ("display", "<u8")])
GS_REC = {1: GS_STATE, 2: GS_PRIM, 3: GS_UPLOAD, 4: GS_COPY, 5: GS_CLUT, 6: GS_MODEL, 7: GS_DISPLAY, 9: GS_ANCHOR}
for dt, n in ((GS_SEG, 32), (GS_STATE_V4, 176), (GS_STATE, 192), (GS_ANCHOR, 24), (GS_VERT, 32), (GS_PRIM, 16), (GS_UPLOAD, 56), (GS_COPY, 32),
              (GS_CLUT, 24), (GS_MODEL, 48), (GS_DISPLAY, 32)):
    assert dt.itemsize == n, (dt, dt.itemsize, n)


def gs_segments(buf):
    out, pos = [], 0
    while pos + 32 <= len(buf):
        h = np.frombuffer(buf, GS_SEG, 1, pos)[0]
        size = int(h["size"])
        assert h["magic"] == b"GSEG" and size >= 32, (pos, h)
        recs, p = [], pos + 32
        while p + 8 <= pos + size:
            kind, rsize = struct.unpack_from("<HxxI", buf, p)
            recs.append((kind, buf[p:p + rsize]))
            p += rsize
        out.append((h, recs))
        pos += size
    return out


def gs_record(kind, b):
    """a record as a numpy struct; prims also return their vertices"""
    if kind == 2:
        h = np.frombuffer(b, GS_PRIM, 1)[0]
        return h, np.frombuffer(b, GS_VERT, int(h["count"]), 16)
    if kind == 1 and len(b) < GS_STATE.itemsize:     # v4
        return np.frombuffer(b, GS_STATE_V4, 1)[0]
    if kind in GS_REC:
        return np.frombuffer(b, GS_REC[kind], 1)[0]
    return None


def read_ticks(path):
    data = open(path, "rb").read()
    pos, out = 0, []
    while pos + 32 <= len(data):
        s = np.frombuffer(data, SLOT, 1, pos)[0]
        size = int(s["size"])
        if pos + 32 + size > len(data):     # a run still being written
            break
        out.append(Tick(s, data[pos + 32:pos + 32 + size]))
        pos += 32 + size
    return out


def read_assets(path):
    """key -> (kind, aux0, payload bytes)"""
    data = open(path, "rb").read()
    pos, out = 0, {}
    while pos + 32 <= len(data):
        a = np.frombuffer(data, ASSET, 1, pos)[0]
        size = int(a["size"])
        out[int(a["key"])] = (int(a["kind"]), int(a["aux0"]), data[pos + 32:pos + 32 + size])
        pos += 32 + size
    return out


class MatrixTables:
    """Resolves each instance's matrix table across ticks. A table marked "same"
    is the one of the snapshot the writer names (delta_base_seq: the tick the
    reader had consumed); captures from before that field fall back to the
    previous tick."""

    def __init__(self, keep=8):
        self.maps = {}          # seq -> {hash: table}
        self.order = []
        self.keep = keep

    def step(self, t):
        cur, out = {}, []
        base = self.maps.get(int(t.h["delta_base_seq"]))
        if base is None and self.order:
            base = self.maps[self.order[-1]]
        for i in t.inst:
            if i["matrix_count"] == 0:
                out.append(None)
                continue
            if i["matrix_first"] != 0xFFFFFFFF:
                m = t.matrix[i["matrix_first"]:i["matrix_first"] + i["matrix_count"]].copy()
            else:
                m = (base or {}).get(int(i["matrix_hash"]))
                if m is None:
                    m = cur.get(int(i["matrix_hash"]))
            if m is not None:
                cur[int(i["matrix_hash"])] = m
            out.append(m)
        seq = int(t.slot["seq"])
        self.maps[seq] = cur
        self.order.append(seq)
        while len(self.order) > self.keep:
            self.maps.pop(self.order.pop(0), None)
        return out


def image_frames(ticks):
    """Tick number -> the first displayed frame that shows the tick's image.

    The tick header's present is the displayed-frame counter when the tick
    was built (pc_video_frame_no() at the nml flush), not the frame its image
    is in. The VIF1 chain the tick built runs on the device thread during a
    later frame; its ScnDeviceStat (in a later tick's device section, tick =
    the building tick) records the counter when the walk ended, and in
    deterministic mode the GS has drawn the chain by then, so the image is
    displayed from frame device.present + 1 until the next tick's image.
    Measured over a 9,100-frame det run (v3s-a): 4,444 of 4,451 ticks show
    at present + 3 and 7 at present + 2 (after a slow game frame); of the
    3,071 ticks with model draws, the image changed at exactly
    device.present + 1 for 3,070 (the other one drew the same picture). Ticks whose chain record is not in the list (the last
    one or two of a piece) are missing from the result. A paused game re-sends
    its last chains every frame (records with mscal_model 0 naming old ticks);
    only the first record of a tick counts.
    """
    out = {}
    for t in ticks:
        for d in t.device:
            k = int(d['tick'])
            if k and k not in out:      # the first walk of its chain
                out[k] = int(d['present']) + 1
    return out
