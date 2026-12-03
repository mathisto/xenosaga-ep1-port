"""Phase 3 measurements over one capture: completeness, ID stability, throughput.

    scene_analyze.py <capture dir> [--scene NAME:FROM-TO ...] [--json out.json]

FROM-TO are displayed-frame numbers (tick.present). Without --scene the
whole capture is one scene.
"""
import argparse
import collections
import json
import os
import sys
import numpy as np

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import scene_lib as sl          # noqa: E402


def pct(a, q):
    return float(np.percentile(a, q)) if len(a) else 0.0


def analyze(ticks, dev_by_tick, raw_total):
    out = {}
    n = len(ticks)
    out["ticks"] = n
    if not n:
        return out
    # ---- completeness ----
    draws = np.array([int(t.n_draw) for t in ticks])
    nexec = np.array([int(t.draws["n_exec"].sum()) for t in ticks])
    execprog = np.array([int(t.cnt_execprog) for t in ticks])
    progs = np.array([int(t.cnt_progs) for t in ticks])
    transd = np.array([int(t.cnt_transdata) for t in ticks])
    parts = np.array([int(t.cnt_parts) for t in ticks])
    miss = np.array([int(t.n_miss) for t in ticks])
    dev = []
    for t in ticks:
        d = dev_by_tick.get(int(t.tick))
        if d is not None:
            dev.append((int(t.draws["n_exec"].sum()), d))
    dev_model = np.array([d for _, d in dev]) if dev else np.zeros(0)
    dev_rec = np.array([r for r, _ in dev]) if dev else np.zeros(0)
    out["completeness"] = dict(
        draws_per_tick_mean=float(draws.mean()), draws_per_tick_max=int(draws.max()),
        execprog_calls=int(execprog.sum()), draw_records=int(draws.sum()),
        records_vs_execprog=float(draws.sum() / max(1, execprog.sum())),
        transdata_calls=int(transd.sum()), recorded_execs=int(nexec.sum()),
        execs_vs_transdata=float(nexec.sum() / max(1, transd.sum())),
        mscal_progs=int(progs.sum()), parts_calls=int(parts.sum()),
        misses=int(miss.sum()), ticks_with_miss=int((miss > 0).sum()),
        device_matched_ticks=len(dev),
        device_mscal_model=int(dev_model.sum()) if len(dev) else 0,
        device_vs_recorded=float(dev_model.sum() / max(1, dev_rec.sum())) if len(dev) else None,
        device_ticks_equal=int((dev_model == dev_rec).sum()) if len(dev) else 0)
    misses = collections.Counter()
    for t in ticks:
        for m in t.misses:
            misses[(int(m["what"]), int(m["callsite"]))] += 1
    out["miss_sites"] = [dict(what=w, callsite=hex(c), count=k) for (w, c), k in misses.most_common(20)]
    # pass and family mix
    pf = collections.Counter()
    for t in ticks:
        for p, f in zip(t.draws["pass"], t.draws["family"]):
            pf[(int(p), int(f))] += 1
    out["pass_family"] = {f"{sl.PASS_NAMES.get(p, p)}/{sl.FAMILY_NAMES.get(f, f)}": c / n
                          for (p, f), c in sorted(pf.items())}
    # ---- IDs ----
    same_c, same_a, same_b, same_d = [], [], [], []
    collide, enter, leave, jumps, deltas = 0, [], [], 0, []
    prev = None
    for t in ticks:
        ids = [int(x) for x in t.inst["instance_id"]]
        if len(set(ids)) != len(ids):
            collide += len(ids) - len(set(ids))
        a_ids = [(int(i["entry_index"]), int(i["model_key"])) for i in t.inst]
        b_ids = [(int(i["model_addr"]), int(i["nth"])) for i in t.inst]
        d_ids = set(int(x) for x in t.draws["draw_id"])
        pos = {int(i["instance_id"]): i["place"][3, :3].astype(np.float64) for i in t.inst}
        if prev is not None and len(ids):
            p_ids, p_a, p_b, p_d, p_pos = prev
            s = set(ids)
            same_c.append(len(s & p_ids) / len(s))
            same_a.append(len(set(a_ids) & p_a) / max(1, len(set(a_ids))))
            same_b.append(len(set(b_ids) & p_b) / max(1, len(set(b_ids))))
            if d_ids:
                same_d.append(len(d_ids & p_d) / len(d_ids))
            enter.append(len(s - p_ids))
            leave.append(len(p_ids - s))
            for k in s & p_ids:
                dl = float(np.linalg.norm(pos[k] - p_pos[k]))
                deltas.append(dl)
        prev = (set(ids), set(a_ids), set(b_ids), d_ids, pos)
    deltas = np.array(deltas)
    out["ids"] = dict(
        inst_per_tick_mean=float(np.mean([len(t.inst) for t in ticks])),
        same_id_C_mean=float(np.mean(same_c)) if same_c else None,
        same_id_C_min=float(np.min(same_c)) if same_c else None,
        same_id_C_ticks_100pct=float(np.mean(np.array(same_c) == 1.0)) if same_c else None,
        same_id_A_entryidx_mean=float(np.mean(same_a)) if same_a else None,
        same_id_B_addr_mean=float(np.mean(same_b)) if same_b else None,
        same_draw_id_mean=float(np.mean(same_d)) if same_d else None,
        collisions=collide, enter_per_tick=float(np.mean(enter)) if enter else 0,
        leave_per_tick=float(np.mean(leave)) if leave else 0,
        move_p50=pct(deltas, 50), move_p99=pct(deltas, 99), move_max=float(deltas.max()) if len(deltas) else 0)
    # ---- throughput ----
    size = np.array([int(t.slot["size"]) for t in ticks])
    ab = np.array([int(t.asset_bytes) for t in ticks])
    hooks = np.array([int(t.ee_ns_hooks) for t in ticks]) / 1e6
    ser = np.array([int(t.ee_ns_serialize) for t in ticks]) / 1e6
    total = size + ab
    load = ab > 0
    out["throughput"] = dict(
        snapshot_bytes_p50=pct(size, 50), snapshot_bytes_max=int(size.max()),
        steady_bytes_p50=pct(total[~load], 50) if (~load).any() else None,
        load_ticks=int(load.sum()), load_bytes_p50=pct(total[load], 50) if load.any() else None,
        load_bytes_max=int(total.max()), asset_bytes_total=int(ab.sum()),
        ee_ms_hooks_p50=pct(hooks, 50), ee_ms_hooks_p99=pct(hooks, 99),
        ee_ms_serialize_p50=pct(ser, 50), ee_ms_serialize_p99=pct(ser, 99),
        ee_ms_total_p99=pct(hooks + ser, 99), ee_ms_total_max=float((hooks + ser).max()),
        matrix_tables_sent=int(sum(int(t.matrix_tables_sent) for t in ticks)),
        matrix_tables_reused=int(sum(int(t.matrix_tables_reused) for t in ticks)))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("capture")
    ap.add_argument("--scene", action="append", default=[])
    ap.add_argument("--json")
    a = ap.parse_args()
    ticks = sl.read_ticks(os.path.join(a.capture, "ticks.bin"))
    # device chains carry the tick that built them; the model MSCALs of every chain for that tick
    dev_by_tick = collections.defaultdict(int)
    raw = collections.Counter()
    raw_ticks = collections.Counter()
    chains_per_tick = collections.Counter()
    verts = collections.defaultdict(lambda: np.zeros(4))
    for t in ticks:
        for d in t.device:
            if d["tick"]:
                dev_by_tick[int(d["tick"])] += int(d["mscal_model"])
                chains_per_tick[int(d["tick"])] += 1
        for r in t.raw:
            raw[(int(r["chokepoint"]), int(r["callsite"]))] += int(r["count"])
            raw_ticks[(int(r["chokepoint"]), int(r["callsite"]))] += 1
    scenes = []
    for s in a.scene:
        name, rng = s.split(":")
        lo, hi = (int(x) for x in rng.split("-"))
        scenes.append((name, lo, hi))
    if not scenes:
        scenes = [("all", 0, 1 << 31)]
    res = {}
    for name, lo, hi in scenes:
        sub = [t for t in ticks if lo <= int(t.present) <= hi]
        r = analyze(sub, dev_by_tick, raw)
        rawsc = collections.Counter()
        rawq = collections.Counter()
        devk = np.zeros(4)
        dmodel = dkick = ddirect = 0
        for t in sub:
            for rr in t.raw:
                rawsc[(int(rr["chokepoint"]), int(rr["callsite"]))] += int(rr["count"])
                rawq[(int(rr["chokepoint"]), int(rr["callsite"]))] += int(rr["qwords"])
            for d in t.device:
                devk += d["verts_path"]
                dmodel += int(d["mscal_model"])
                dkick += int(d["mscal_kick"])
                ddirect += int(d["direct_codes"])
        nt = max(1, len(sub))
        r["raw_inventory"] = [dict(chokepoint=c, callsite=hex(cs), per_tick=k / nt, qwords_per_tick=rawq[(c, cs)] / nt)
                              for (c, cs), k in rawsc.most_common(40)]
        r["device_per_tick"] = dict(verts_path=(devk / nt).tolist(), mscal_model=dmodel / nt,
                                    mscal_kick=dkick / nt, direct_codes=ddirect / nt)
        r["present_range"] = [int(sub[0].present), int(sub[-1].present)] if sub else None
        res[name] = r
    print(json.dumps(res, indent=1))
    if a.json:
        json.dump(res, open(a.json, "w"), indent=1)


if __name__ == "__main__":
    main()
