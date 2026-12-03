"""Writes the phase 3 battle script (scene c): New Game to the tutorial battle, frame-gated, with
control-file shots every 300 frames. Usage: scene_script_battle.py out.txt [shots]"""
import sys
L = [(3300, "START"), (3400, "TRIANGLE"), (3500, "CIRCLE")]
L += [(f, "CIRCLE") for f in range(4100, 5701, 400)]
L += [(6000, "LSRIGHT+LSDOWN/40"), (6100, "CIRCLE"), (6190, "CIRCLE"), (6280, "CIRCLE"), (6370, "CIRCLE"),
      (6450, "LSUP/80"), (6600, "fight")]
btn = ["CIRCLE", "SQUARE"]
L += [(f, btn[k % 2]) for k, f in enumerate(range(7200, 16001, 60))]
if len(sys.argv) > 2:
    L += [(f + 1, f"shot c{f:05d}") for f in range(600, 16001, 300)]   # +1: never on a button frame
L.sort(key=lambda x: x[0])
open(sys.argv[1], "w", newline="\n").write("\n".join(f"@{f} {c}" for f, c in L) + "\n")
