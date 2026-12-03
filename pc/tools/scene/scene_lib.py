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
                                 ("refl_rot_y", "<f4"), ("pad3", "<u4", 12)])     # v3: 256 bytes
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

    def __getattr__(self, k):   # header fields
        return self.h[k]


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
