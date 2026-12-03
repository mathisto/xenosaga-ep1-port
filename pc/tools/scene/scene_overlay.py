"""Projects captured geometry onto the game's own frame for the same tick.

    scene_overlay.py <capture dir> <shots dir> <out.png> [--tick N | --present N]
                     [--shift K] [--skin MODE] [--xyoff X,Y]

Uses only the capture: decoded mesh blocks (assets.bin), the instance's
weightedMatrices table and placement, and the tick's camera (ticks.bin).
The math is the engine's own (nml_packet_add.c nmlPacketAddParts): row
vectors, clip = part x place x view (place only when render_status has
NML_RENDER_PLACE), screen = xyz / w x screenScale + screenOffset in
pixels of the GS drawing space, then the GS XYOFFSET.

Skin modes (vertices are model space per the extractor notes):
  part  - every vertex by the clip matrix (ignores weights)
  bones - sum_i w_i v B_i, then x place x view   (B_i = weightedMatrices[bone-1])
"""
import argparse
import os
import sys
import numpy as np
from PIL import Image, ImageDraw

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scene_lib as sl          # noqa: E402
import scene_mesh as sm         # noqa: E402

NML_RENDER_PLACE = 0x1
PALETTE = [(255, 64, 64), (64, 255, 64), (80, 160, 255), (255, 220, 40), (255, 64, 255), (40, 255, 255),
           (255, 140, 0), (180, 120, 255), (160, 255, 120), (255, 255, 255)]


def ppm(path):
    return Image.open(path).convert("RGB")


def part_matrix(table, bone):
    m = table[bone - 1].astype(np.float64).copy()
    m[0:3, 3] = 0.0
    return m


def project(tick, view, inst, table, mesh, skin):
    """Screen positions (GS pixels before XYOFFSET) and a valid mask per vertex."""
    V = view["view_matrix"].astype(np.float64)
    place = inst["place"].astype(np.float64)
    if inst["render_status"] & NML_RENDER_PLACE:
        PV = place @ V
    else:
        PV = V
    n = len(mesh.pos)
    vh = np.concatenate([mesh.pos.astype(np.float64), np.ones((n, 1))], 1)
    part_bone = mesh.bone_table[0]
    if part_bone == 0 or part_bone - 1 >= len(table):
        return None, None
    skinned = (mesh.flags & 0x0F) in (1, 3, 5) and skin == "bones" and mesh.bones.any()
    if skinned:
        acc = np.zeros((n, 4))
        wsum = np.zeros(n)
        for k in range(4):
            b = mesh.bones[:, k]
            w = mesh.weights[:, k].astype(np.float64)
            for bone in np.unique(b[(b > 0) & (w != 0)]):
                if bone - 1 >= len(table):
                    continue
                sel = (b == bone) & (w != 0)
                acc[sel] += w[sel, None] * (vh[sel] @ table[bone - 1].astype(np.float64))
                wsum[sel] += w[sel]
        rigid = wsum == 0
        acc[rigid] = vh[rigid] @ part_matrix(table, part_bone)
        acc[:, 3] = 1.0
        clip = acc @ PV
    else:
        clip = vh @ (part_matrix(table, part_bone) @ PV)
    w = clip[:, 3]
    ok = w > 1e-6
    s = view["screen_scale"].astype(np.float64)
    o = view["screen_offset"].astype(np.float64)
    with np.errstate(divide="ignore", invalid="ignore"):
        x = clip[:, 0] / w * s[0] + o[0]
        y = clip[:, 1] / w * s[1] + o[1]
    return np.stack([x, y], 1), ok


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("shots")
    ap.add_argument("out")
    ap.add_argument("--tick", type=int)
    ap.add_argument("--frame", type=int, help="shot frame number; the tick is the last one with present <= frame - shift")
    ap.add_argument("--shift", type=int, default=1, help="frames between a tick's flush and its display")
    ap.add_argument("--skin", default="bones")
    ap.add_argument("--xyoff", default="auto")
    ap.add_argument("--passes", default="1,3")
    ap.add_argument("--fill", action="store_true")
    ap.add_argument("--image", help="the frame to draw on, instead of <shots>/frame_<frame>.ppm")
    a = ap.parse_args()

    ticks = sl.read_ticks(os.path.join(a.capture, "ticks.bin"))
    assets = sl.read_assets(os.path.join(a.capture, "assets.bin"))
    mt = sl.MatrixTables()
    target = None
    for t in ticks:
        tables = mt.step(t)
        if a.tick is not None and t.tick == a.tick:
            target = (t, tables)
            break
        if a.frame is not None:
            if int(t.present) <= a.frame - a.shift:
                target = (t, tables)
            else:
                break
    if target is None:
        sys.exit("tick not found")
    t, tables = target
    fpath = a.image or os.path.join(a.shots, "frame_%05u.ppm" % (a.frame if a.frame is not None else int(t.present) + a.shift))
    img = ppm(fpath)
    W, H = img.size
    view0 = {int(v["viewport"]): v for v in t.views}
    passes = {int(x) for x in a.passes.split(",")}
    cache = {}
    pts_all, polys = [], []
    stats = dict(draws=0, drawn=0, tris=0, no_mesh=0, no_table=0, indexed=0, warn=0)
    for d in t.draws:
        if d["pass"] not in passes or d["inst"] == 0xFFFFFFFF:
            continue
        stats["draws"] += 1
        key = int(d["mesh_key"])
        if key not in cache:
            asset = assets.get(key)
            cache[key] = sm.decode_block(asset[2]) if asset else None
        mesh = cache[key]
        if mesh is None or len(mesh.pos) == 0:
            stats["no_mesh"] += 1
            continue
        if mesh.indexed:
            stats["indexed"] += 1
        if mesh.warnings:
            stats["warn"] += 1
        inst = t.inst[d["inst"]]
        table = tables[d["inst"]]
        if table is None:
            stats["no_table"] += 1
            continue
        view = view0.get(int(d["viewport"]), view0.get(0))
        xy, ok = project(t, view, inst, table, mesh, a.skin)
        if xy is None:
            stats["no_table"] += 1
            continue
        stats["drawn"] += 1
        pts_all.append(xy[ok])
        polys.append((xy, ok, mesh.tris, d["inst"]))
    allp = np.concatenate(pts_all) if pts_all else np.zeros((0, 2))
    if a.xyoff == "auto":
        # the VU programs write pixels x 16 (ftoi4); the GS XYOFFSET puts the frame's
        # top-left corner at 2048 - W/2, 2048 - H/2 of the 4096-pixel drawing space
        ox, oy = 2048 - W / 2, 2048 - H / 2
    else:
        ox, oy = (float(v) for v in a.xyoff.split(","))
    ov = Image.new("RGBA", img.size, (0, 0, 0, 0))
    dr = ImageDraw.Draw(ov)
    for xy, ok, tris, ii in polys:
        px = xy[:, 0] - ox
        py = xy[:, 1] - oy
        col = PALETTE[ii % len(PALETTE)]
        for tri in tris:
            if not ok[tri].all():
                continue
            x3, y3 = px[tri], py[tri]
            area = (x3[1] - x3[0]) * (y3[2] - y3[0]) - (x3[2] - x3[0]) * (y3[1] - y3[0])
            if abs(area) < 1e-6:
                continue
            if x3.max() < 0 or y3.max() < 0 or x3.min() > W or y3.min() > H:
                continue
            stats["tris"] += 1
            pts = list(zip(x3.tolist(), y3.tolist()))
            if a.fill:
                dr.polygon(pts, fill=col + (60,))
            dr.line(pts + [pts[0]], fill=col + (200,), width=1)
    out = Image.alpha_composite(img.convert("RGBA"), ov).convert("RGB")
    side = Image.new("RGB", (W * 2, H))
    side.paste(img, (0, 0))
    side.paste(out, (W, 0))
    side.save(a.out)
    rng = (allp.min(0).tolist(), allp.max(0).tolist()) if len(allp) else None
    print(f"tick {t.tick} present {t.present} frame {os.path.basename(fpath)} {stats} gs-range {rng} "
          f"xyoff {ox:.1f},{oy:.1f}")


if __name__ == "__main__":
    main()
