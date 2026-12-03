#!/bin/bash
# Phase 4 headless run: software GS, no audio, movies skipped, scripted input by
# frame number, ends at a frame (XENO_PC_EXIT_FRAME) or a time limit.
# Copy of toolchains/_scripts/p4run.sh on decomp (phase 4).
# Usage: p4run.sh <name> <exit-frame> <seconds-limit> <autopad> [exe]
# Env: DET=1 (XENO_PC_DETERMINISTIC), TRACE=1 (state trace), CTRL_SRC (control file),
#      SHOT_EVERY/SHOT_FROM/SHOT_TO/SHOT_RANGES (PPM dumps), XENO_PC_SCENE_CAPTURE + READER (scene capture),
#      READER_ARGS, LOCKSTEP=1 (XENO_PC_SCENE_LOCKSTEP), DUMP_FRAMES (state dumps), RUNS (default runs/phase4),
#      NOASLR (default 1: setarch -R, so host pointers in game memory match between runs).
set -uo pipefail
NAME=$1 EXITF=$2 SECS=$3 PAD=$4 EXE=${5:-build-pc/xenosaga}
X=${XENO_ROOT:-$HOME/projects/xenosaga}   # holds game/, runs/ and this repo (xenosaga-ep1-port)
OUT=${RUNS:-$X/runs/phase4}/$NAME
if [ -e "$OUT" ]; then echo "refusing to reuse $OUT"; exit 1; fi
mkdir -p "$OUT/shots" "$OUT/save"
: > "$OUT/control"
[ -n "${CTRL_SRC:-}" ] && cp "$CTRL_SRC" "$OUT/control"
cd "$X/xenosaga-ep1-port"
export XENO_GAME_DIR=$X/game/ep1
export XENO_ISO=$X/game/iso/ep1-usa.iso
export XENO_PC_HEADLESS=1
export XENO_PC_NO_AUDIO=1
export XENO_PC_SKIP_MOVIES=1
export XENO_PC_SHOT_DIR=$OUT/shots
export XENO_PC_SHOT_EVERY=${SHOT_EVERY:-600}
export XENO_PC_SHOT_HASH=$OUT/frames.hash
[ -n "${SHOT_FROM:-}" ] && export XENO_PC_SHOT_FROM=$SHOT_FROM
[ -n "${SHOT_TO:-}" ] && export XENO_PC_SHOT_TO=$SHOT_TO
[ -n "${SHOT_RANGES:-}" ] && export XENO_PC_SHOT_RANGES=$SHOT_RANGES
export XENO_SAVE_DIR=$OUT/save
export XENO_PC_MODS_DIR=$OUT/mods
export XENO_PC_CONTROL=$OUT/control
export XENO_PC_AUTOPAD=$PAD
export XENO_PC_EXIT_FRAME=$EXITF
[ "${DET:-0}" = 1 ] && export XENO_PC_DETERMINISTIC=1
[ "${LOCKSTEP:-0}" = 1 ] && export XENO_PC_SCENE_LOCKSTEP=1
if [ "${TRACE:-0}" = 1 ]; then
  python3 pc/tools/det/det_ranges.py "$(dirname "$EXE")" > "$OUT/det_ranges.txt"
  export XENO_PC_DET_RANGES=$OUT/det_ranges.txt XENO_PC_DET_TRACE=$OUT/state.det
fi
if [ -n "${DUMP_FRAMES:-}" ]; then
  mkdir -p "$OUT/dumps"; export XENO_PC_DET_DUMP=$OUT/dumps XENO_PC_DET_DUMP_FRAMES=$DUMP_FRAMES
fi
env | grep "^XENO" | sort > "$OUT/env.txt"
git rev-parse HEAD > "$OUT/commit.txt"; git status --short >> "$OUT/commit.txt"
NORAND=
[ "${NOASLR:-1}" = 1 ] && NORAND="setarch i686 -R"     # host addresses the same every run
echo "aslr: ${NORAND:-on}" >> "$OUT/env.txt"
echo "run $NAME: exit frame $EXITF, limit ${SECS}s exe=$EXE start $(date +%s.%N)" > "$OUT/run.txt"
RPID=
if [ -n "${XENO_PC_SCENE_CAPTURE:-}" ] && [ -n "${READER:-}" ]; then
  rm -f "/dev/shm/$XENO_PC_SCENE_CAPTURE"; mkdir -p "$OUT/capture"
  $READER "$XENO_PC_SCENE_CAPTURE" -o "$OUT/capture" -t $((SECS + 60)) ${READER_ARGS:-} > "$OUT/reader.log" 2>&1 &
  RPID=$!
  echo "reader pid $RPID" >> "$OUT/run.txt"
fi
/usr/bin/time -v timeout --signal=INT --kill-after=10 "$SECS" $NORAND "$EXE" > "$OUT/game.log" 2> "$OUT/game.err"
echo "exit rc=$? at $(date +%s.%N)" >> "$OUT/run.txt"
cat "$OUT/game.err" >> "$OUT/game.log"; rm -f "$OUT/game.err"
ls "$OUT/shots" | wc -l >> "$OUT/run.txt"
if [ -n "$RPID" ]; then wait "$RPID"; echo "reader rc=$?" >> "$OUT/run.txt"; fi
[ -n "${XENO_PC_SCENE_CAPTURE:-}" ] && rm -f "/dev/shm/$XENO_PC_SCENE_CAPTURE"
exit 0
