"""Exports one captured tick as a posed glTF 2.0 binary (.glb).

    scene_gltf.py <capture dir> <out.glb> (--tick N | --present N) [--passes 1,3]

Every draw of the main viewport becomes one mesh node, its vertices posed
in world space with the tick's matrices (the same math as scene_overlay.py:
part x place, or the weighted bone sum x place for skinned blocks), and the
tick's camera becomes the glTF camera (checked: it reprojects every posed
vertex onto the game's own screen position). Vertex colors carry the baked
prelight; textures are not applied (see the phase 3 report).
"""
import argparse
import json
import os
import struct
import sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scene_lib as sl          # noqa: E402
import scene_mesh as sm         # noqa: E402
from scene_overlay import part_matrix, NML_RENDER_PLACE   # noqa: E402


def posed(inst, table, mesh):
    place = inst["place"].astype(np.float64) if inst["render_status"] & NML_RENDER_PLACE else np.eye(4)
    n = len(mesh.pos)
    vh = np.concatenate([mesh.pos.astype(np.float64), np.ones((n, 1))], 1)
    pb = mesh.bone_table[0]
    if pb == 0 or pb - 1 >= len(table):
        return None
    acc = np.zeros((n, 4))
    wsum = np.zeros(n)
    if (mesh.flags & 0x0F) in (1, 3, 5) and mesh.bones.any():
        for k in range(4):
            b, w = mesh.bones[:, k], mesh.weights[:, k].astype(np.float64)
            for bone in np.unique(b[(b > 0) & (w != 0)]):
                if bone - 1 < len(table):
                    sel = (b == bone) & (w != 0)
                    acc[sel] += w[sel, None] * (vh[sel] @ table[bone - 1].astype(np.float64))
                    wsum[sel] += w[sel]
    rigid = wsum == 0
    acc[rigid] = vh[rigid] @ part_matrix(table, pb)
    acc[:, 3] = 1.0
    return (acc @ place)[:, :3]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("out")
    ap.add_argument("--tick", type=int)
    ap.add_argument("--present", type=int)
    ap.add_argument("--passes", default="1,3")
    a = ap.parse_args()
    ticks = sl.read_ticks(os.path.join(a.capture, "ticks.bin"))
    assets = sl.read_assets(os.path.join(a.capture, "assets.bin"))
    mt = sl.MatrixTables()
    for t in ticks:
        tables = mt.step(t)
        if (a.tick is not None and t.tick == a.tick) or (a.present is not None and t.present == a.present):
            break
    else:
        sys.exit("tick not found")
    passes = {int(x) for x in a.passes.split(",")}
    bin_ = bytearray()
    views, accessors, meshes, nodes, materials = [], [], [], [], []

    def add(arr, target, comp, typ, minmax=False):
        nonlocal bin_
        while len(bin_) % 4:
            bin_ += b"\0"
        off = len(bin_)
        raw = arr.tobytes()
        bin_ += raw
        views.append(dict(buffer=0, byteOffset=off, byteLength=len(raw), target=target))
        acc = dict(bufferView=len(views) - 1, componentType=comp, count=int(arr.shape[0]), type=typ)
        if minmax:
            acc["min"] = arr.min(0).tolist()
            acc["max"] = arr.max(0).tolist()
        accessors.append(acc)
        return len(accessors) - 1

    materials.append(dict(name="vertex-color", pbrMetallicRoughness=dict(baseColorFactor=[1, 1, 1, 1],
                          metallicFactor=0.0, roughnessFactor=1.0), doubleSided=True))
    cache = {}
    allpos = []
    n_draw = n_tri = 0
    for d in t.draws:
        if d["pass"] not in passes or d["viewport"] != 0 or d["inst"] == 0xFFFFFFFF:
            continue
        key = int(d["mesh_key"])
        if key not in cache:
            asset = assets.get(key)
            cache[key] = sm.decode_block(asset[2]) if asset else None
        mesh = cache[key]
        table = tables[d["inst"]]
        if mesh is None or table is None or len(mesh.tris) == 0:
            continue
        inst = t.inst[d["inst"]]
        pos = posed(inst, table, mesh)
        if pos is None:
            continue
        tris = mesh.tris
        allpos.append(pos)
        p32 = pos.astype(np.float32)
        a0, a1, a2 = p32[tris[:, 0]], p32[tris[:, 1]], p32[tris[:, 2]]
        keep = np.linalg.norm(np.cross(a1 - a0, a2 - a0), axis=1) > 1e-9
        tris = tris[keep]
        if not len(tris):
            continue
        ia = add(p32, 34962, 5126, "VEC3", True)
        ic = add(np.clip(mesh.col, 0, 1).astype(np.float32), 34962, 5126, "VEC4")
        ii = add(tris.astype(np.uint32).reshape(-1), 34963, 5125, "SCALAR")
        meshes.append(dict(name=f"d{n_draw}_inst{int(d['inst'])}_blk{int(d['block_index'])}",
                           primitives=[dict(attributes=dict(POSITION=ia, COLOR_0=ic), indices=ii, material=0)]))
        nodes.append(dict(mesh=len(meshes) - 1, name=meshes[-1]["name"],
                          extras=dict(instance_id=hex(int(inst["instance_id"])), draw_id=hex(int(d["draw_id"])),
                                      pass_=int(d["pass"]), family=int(d["family"]))))
        n_draw += 1
        n_tri += len(tris)
    # camera: cameraToWorld is a row-vector matrix whose rows are the camera axes and
    # position; the camera looks down its local -z with +y up, as glTF's does, so
    # its row-major bytes are glTF's column-major node matrix as they stand
    v0 = next((v for v in t.views if v["viewport"] == 0), None)
    cams = []
    check = None
    if v0 is not None:
        c2w = v0["camera_to_world"].astype(np.float64).copy()
        c2w[:, 3] = (0, 0, 0, 1)
        V = v0["view_matrix"].astype(np.float64)
        # the projection inside viewMatrix: focal lengths along the camera axes
        P = c2w @ V                     # camera space -> clip
        fx, fy = abs(P[0, 0]), abs(P[1, 1])
        half_w = 256.0 / abs(float(v0["screen_scale"][0]))
        half_h = 224.0 / abs(float(v0["screen_scale"][1]))
        tan_x, tan_y = half_w / fx, half_h / fy
        yfov = 2 * np.arctan(tan_y)
        cams.append(dict(type="perspective", perspective=dict(yfov=float(yfov), aspectRatio=float(tan_x / tan_y),
                                                              znear=max(0.01, float(v0["near"])),
                                                              zfar=float(v0["far"]) or 100000.0)))
        nodes.append(dict(name="game-camera", camera=0, matrix=c2w.reshape(-1).tolist()))
        check = (c2w, tan_x, tan_y, V, v0)
    root = dict(name=f"tick{int(t.tick)}", children=list(range(len(nodes))))
    nodes.append(root)
    doc = dict(asset=dict(version="2.0", generator="xenosaga-ep1-port pc/tools/scene/scene_gltf.py"),
               scene=0, scenes=[dict(nodes=[len(nodes) - 1])], nodes=nodes, meshes=meshes, materials=materials,
               accessors=accessors, bufferViews=views, buffers=[dict(byteLength=len(bin_))])
    if cams:
        doc["cameras"] = cams
    js = json.dumps(doc).encode()
    js += b" " * (-len(js) % 4)
    bin_ += b"\0" * (-len(bin_) % 4)
    out = struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_))
    out += struct.pack("<II", len(js), 0x4E4F534A) + js + struct.pack("<II", len(bin_), 0x004E4942) + bytes(bin_)
    open(a.out, "wb").write(out)
    if check is not None and allpos:
        c2w, tan_x, tan_y, V, v0 = check
        X = np.concatenate(allpos)
        Xh = np.concatenate([X, np.ones((len(X), 1))], 1)
        cam = Xh @ np.linalg.inv(c2w)              # glTF camera space: looks down -z
        front = cam[:, 2] < -0.05
        gx = (cam[front, 0] / -cam[front, 2]) / tan_x * 256.0
        gy = -(cam[front, 1] / -cam[front, 2]) / tan_y * 224.0
        clip = Xh[front] @ V
        ex = clip[:, 0] / clip[:, 3] * v0["screen_scale"][0] + v0["screen_offset"][0] - 2048
        ey = clip[:, 1] / clip[:, 3] * v0["screen_scale"][1] + v0["screen_offset"][1] - 2048
        on = (np.abs(ex) < 256) & (np.abs(ey) < 224)
        err = np.hypot(gx - ex, gy - ey)[on]
        print(f"camera check: {on.sum()} on-screen vertices, glTF vs game projection max {err.max():.4f} px, "
              f"p99 {np.percentile(err, 99):.4f} px")
    print(f"tick {int(t.tick)} present {int(t.present)}: {n_draw} draws, {n_tri} triangles, {len(out)} bytes -> {a.out}")


if __name__ == "__main__":
    main()
