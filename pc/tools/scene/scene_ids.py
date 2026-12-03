"""Compares instance ID schemes by aliasing: an ID that persists while the object under it changes.

    scene_ids.py <capture dir> NAME:FROM-TO ...   (displayed-frame ranges)

A = entry index this tick, B = LEX address + nth, C = owner, call site, model, kind and nth (the v1
instance_id), D = the recorder's instance_id (v3: C plus the owner's spawn serial).
The object under an ID is (owner, owner_serial, model, call site): on a v3 capture a pool slot handed
out again is a new object, so C aliases where an effect slot is reused and D must not.
Also prints the share of instance-ticks without an owner and the owner kinds (v3).
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np, scene_lib as sl
cap = sys.argv[1]
T = sl.read_ticks(os.path.join(cap, "ticks.bin"))
for rng in sys.argv[2:]:
    name, r = rng.split(":"); lo, hi = map(int, r.split("-"))
    sub = [t for t in T if lo <= int(t.present) <= hi]
    stats = {s: [0, 0] for s in "ABCD"}   # persisted, aliased
    owner0 = n_inst = 0
    kinds = {}
    prev = None
    for t in sub:
        objs = []
        v2 = "owner_serial" in t.inst.dtype.names
        for i in t.inst:
            serial = int(i["owner_serial"]) if v2 else 0
            obj = (int(i["owner"]), serial, int(i["model_key"]), int(i["callsite"]))
            ids = {"A": (int(i["entry_index"]),), "B": (int(i["model_addr"]), int(i["nth"])),
                   "C": (int(i["owner"]), int(i["callsite"]), int(i["model_key"]), int(i["kind"]), int(i["nth"])),
                   "D": (int(i["instance_id"]),)}
            objs.append((ids, obj))
            n_inst += 1
            owner0 += int(i["owner"]) == 0
            k = sl.OWNER_NAMES.get(int(i["owner_kind"]), "?") if v2 else "v1"
            kinds[k] = kinds.get(k, 0) + 1
        if prev is not None:
            for s in "ABCD":
                pm = {}
                for ids, obj in prev:
                    pm.setdefault(ids[s], []).append(obj)
                for ids, obj in objs:
                    if ids[s] in pm:
                        stats[s][0] += 1
                        if obj not in pm[ids[s]]:
                            stats[s][1] += 1
        prev = objs
    print(name, len(sub), "ticks", n_inst, "instance-ticks", "owner unknown %.4f" % (owner0 / max(1, n_inst)),
          " ".join(f"{s}: persisted {p}, aliased {a} ({a / max(1, p):.4%})" for s, (p, a) in stats.items()))
    print("   owner kinds:", ", ".join(f"{k} {v / max(1, n_inst):.1%}" for k, v in sorted(kinds.items(), key=lambda kv: -kv[1])))
