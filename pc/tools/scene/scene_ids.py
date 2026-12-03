"""Compares instance ID schemes by aliasing: an ID that persists while the object under it changes.

    scene_ids.py <capture dir> NAME:FROM-TO ...   (displayed-frame ranges)

A = entry index this tick, B = LEX address + nth, C = the recorder's owner-based instance_id.
"""
import sys, os
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import numpy as np, scene_lib as sl
cap = sys.argv[1]
T = sl.read_ticks(os.path.join(cap, "ticks.bin"))
for rng in sys.argv[2:]:
    name, r = rng.split(":"); lo, hi = map(int, r.split("-"))
    sub = [t for t in T if lo <= int(t.present) <= hi]
    stats = {s: [0, 0] for s in "ABC"}   # persisted, aliased
    owner0 = n_inst = kinds = 0
    prev = None
    for t in sub:
        objs = []
        for i in t.inst:
            obj = (int(i["owner"]), int(i["model_key"]), int(i["callsite"]))
            objs.append(({"A": (int(i["entry_index"]),), "B": (int(i["model_addr"]), int(i["nth"])),
                          "C": (int(i["instance_id"]),)}, obj, int(i["owner"])))
            n_inst += 1
            owner0 += int(i["owner"]) == 0
        if prev is not None:
            for s in "ABC":
                pm = {}
                for ids, obj, _ in prev:
                    pm.setdefault(ids[s], []).append(obj)
                for ids, obj, _ in objs:
                    if ids[s] in pm:
                        stats[s][0] += 1
                        if obj not in pm[ids[s]]:
                            stats[s][1] += 1
        prev = objs
    print(name, len(sub), "ticks", n_inst, "instance-ticks", "owner unknown %.4f" % (owner0 / max(1, n_inst)),
          " ".join(f"{s}: persisted {p}, aliased {a} ({a / max(1, p):.4%})" for s, (p, a) in stats.items()))
