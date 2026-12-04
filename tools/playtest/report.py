"""Playtest harness: the report and the contact sheet for one hidden run (playtest.ps1).

    python -P report.py RUN_DIR [--sheet-dir DIR] [--baselines DIR] [--save-baseline]
    python -P report.py --summary OUT.md RUN_DIR [RUN_DIR ...]

Reads the run folder that playtest.ps1 wrote (run.txt, env.txt, scenario.json, game.log,
live/stats.json, live/stderr.log, frames.hash, the game's shots and the HD window's shots in hd/),
checks the run and writes report.md and report.json next to them, a contact sheet
(sheet.png: the HD window's shots over the run) and one PNG per mark (marks/), then deletes the
HD window's PPM shots, which are large. Needs Pillow.

Checks, each PASS, WARN or FAIL:
  exit        the game reached its exit frame and exited with code 0; the renderer exited 0
  windows     no visible window during the run
  crash       no crash text in the game's log or the renderer's
  ring        the renderer's ring stats: no missing meshes, models or textures, no torn copies
  pairing     gs_match: the share of frames that drew a tick's own 2D (research 34)
  fps         the game's frame rate from its "gs: ... game N fps" lines (rough: other work
              shares this PC)
  log         lines the scenario expects in the game's log ("log_has") or forbids ("log_lacks")
  movie       for "movies" runs: the "movie sync" lines (sound clock against wall time, picture
              against clock) and the sound file is not silent
  hash        optional: the game's frame hashes against a baseline (deterministic runs)
"""
import argparse
import json
import math
import os
import re
import shutil
import statistics
import struct
import sys

try:
    from PIL import Image, ImageDraw, ImageFont
except ImportError:  # the report still works without a sheet
    Image = None

CRASH = re.compile(r'(?i)(segmentation fault|access violation|unhandled exception|fatal error|'
                   r'assertion failed|abort\(\)|stack trace|exception code|crashed|\*\*\* crash: exception)')


def read(path, default=''):
    try:
        with open(path, encoding='utf-8', errors='replace') as f:
            return f.read()
    except OSError:
        return default


def read_ppm(path):
    with open(path, 'rb') as f:
        data = f.read()
    # P6 W H 255 + one whitespace byte
    parts = data.split(maxsplit=4)
    w, h = int(parts[1]), int(parts[2])
    pix = parts[4] if len(parts) > 4 else b''
    off = len(data) - w * h * 3
    return Image.frombytes('RGB', (w, h), data[off:])


def check(results, name, status, text):
    results.append({'check': name, 'status': status, 'text': text})


def tick_map(log):
    """(tick, frame) pairs from "scene: tick T at frame F" lines."""
    pts = [(int(a), int(b)) for a, b in re.findall(r'scene: tick (\d+) at frame (\d+)', log)]
    return sorted(pts)


def tick_to_frame(pts, tick):
    if not pts:
        return None
    if tick <= pts[0][0]:
        return pts[0][1] - 2 * (pts[0][0] - tick)
    for (t0, f0), (t1, f1) in zip(pts, pts[1:]):
        if t0 <= tick <= t1:
            return round(f0 + (f1 - f0) * (tick - t0) / max(1, t1 - t0))
    t, f = pts[-1]
    return f + 2 * (tick - t)


def hd_shots(run):
    d = os.path.join(run, 'hd')
    out = []
    for n in sorted(os.listdir(d)) if os.path.isdir(d) else []:
        m = re.match(r'hd_(\d+\.\d+)_(scene|picture)(?:_t(\d+))?\.(ppm|png)$', n)
        if m:
            out.append({'file': os.path.join(d, n), 'secs': float(m.group(1)), 'kind': m.group(2),
                        'tick': int(m.group(3)) if m.group(3) else None})
    return out


def label_font(size):
    for f in ('arialbd.ttf', 'arial.ttf', 'DejaVuSans-Bold.ttf'):
        try:
            return ImageFont.truetype(f, size)
        except OSError:
            continue
    return ImageFont.load_default()


def make_sheet(shots, out_png, title, max_tiles=30, tile_w=480, cols=None, show_secs=True):
    if not shots:
        return None
    step = max(1, math.ceil(len(shots) / max_tiles))
    pick = shots[::step]
    if shots[-1] not in pick:
        pick.append(shots[-1])
    # movie pictures (the theatre screen, the logos, movies) are rare and easy to lose to the
    # sampling: keep one every 2 s of them as well
    last = -9.0
    for s in shots:
        if s['kind'] == 'picture' and s['secs'] - last >= 2 and s not in pick:
            pick.append(s)
            last = s['secs']
        elif s['kind'] == 'picture' and s in pick:
            last = s['secs']
    pick.sort(key=lambda s: (s['secs'], s.get('frame') or 0))
    first = read_ppm(pick[0]['file'])
    aspect = first.width / first.height
    tw = tile_w if aspect < 2.5 else tile_w * 2
    th = round(tw / aspect)
    cols = cols or (4 if aspect < 2.5 else 2)
    if aspect >= 2.5 and cols > 2:
        cols //= 2
    rows = math.ceil(len(pick) / cols)
    head = 34
    sheet = Image.new('RGB', (cols * tw, head + rows * (th + 20)), (24, 24, 28))
    dr = ImageDraw.Draw(sheet)
    dr.text((8, 6), title, fill=(235, 235, 235), font=label_font(18))
    font = label_font(13)
    for i, s in enumerate(pick):
        im = first if i == 0 else read_ppm(s['file'])
        if im.width / im.height != aspect:  # a movie picture in its own aspect: letterbox it
            fit = im.copy()
            fit.thumbnail((tw, th))
            tile = Image.new('RGB', (tw, th))
            tile.paste(fit, ((tw - fit.width) // 2, (th - fit.height) // 2))
        else:
            tile = im.resize((tw, th), Image.LANCZOS)
        x, y = (i % cols) * tw, head + (i // cols) * (th + 20)
        sheet.paste(tile, (x, y))
        lab = f"{s['secs']:.0f} s  " if show_secs else ''
        if s.get('frame') is not None:
            lab += f"frame {s['frame']}"
        if s['kind'] == 'picture':
            lab += '  movie picture'
        if s.get('mark'):
            lab += f"  [{s['mark']}]"
        dr.text((x + 4, y + th + 2), lab, fill=(200, 200, 200), font=font)
    sheet.save(out_png, optimize=True)
    return out_png


def movie_check(run, log, results, summary):
    lines = re.findall(r'movie sync: (\S+) wall ([\d.]+) s, sound clock ([\d.]+) s \(([\d.]+) of wall\), picture to '
                       r'frame (-?\d+) \(([\d.]+) s at ([\d.]+) fps\), (\d+) shown, (\d+) skipped, picture minus '
                       r'clock ([-+\d.]+) to ([-+\d.]+) ms, (\d+) sound underruns, ([\d.]+) s run on', log)
    opened = re.findall(r'movie: (\S+) from (.+?): (\d+)x(\d+), ([\d.]+) fps, aspect ([\d.]+), (.+)', log)
    movies = []
    for (name, wall, clock, ratio, last, ptime, fps, shown, skipped, lo, hi, under, runon) in lines:
        m = {'name': name, 'wall_s': float(wall), 'clock_s': float(clock), 'clock_per_wall': float(ratio),
             'last_frame': int(last), 'picture_s': float(ptime), 'fps': float(fps), 'shown': int(shown),
             'skipped': int(skipped), 'picture_minus_clock_ms': [float(lo), float(hi)],
             'underruns': int(under), 'run_on_s': float(runon)}
        movies.append(m)
    summary['movies'] = movies
    summary['movies_opened'] = [{'name': o[0], 'source': o[1], 'size': f'{o[2]}x{o[3]}', 'fps': float(o[4]),
                                 'sound': o[6]} for o in opened]
    if not opened:
        check(results, 'movie', 'FAIL', 'no movie opened')
        return
    if not movies:
        check(results, 'movie', 'WARN', f'{len(opened)} movie(s) opened, none closed with a sync line')
    sound = {o[0]: o[6] for o in opened}
    for m in movies:
        if sound.get(m['name'], '').startswith('silent'):
            # a silent movie has no sound clock: it is clocked by the wall, so check its pace only
            pace = m['picture_s'] / m['wall_s'] if m['wall_s'] else 0
            st = 'PASS' if pace > 0.95 else 'WARN'
            check(results, 'movie', st,
                  f"{m['name']} (silent): {m['shown']} frames shown, {m['skipped']} skipped, last frame {m['last_frame']}; "
                  f"{m['picture_s']:.2f} s of picture in {m['wall_s']:.2f} s of wall time ({pace * 100:.0f}% pace)")
            continue
        drift = abs(m['clock_per_wall'] - 1)
        worst = max(abs(m['picture_minus_clock_ms'][0]), abs(m['picture_minus_clock_ms'][1]))
        st = 'PASS' if worst <= 1000 / m['fps'] * 1.5 and drift < 0.02 else 'WARN'
        check(results, 'movie', st,
              f"{m['name']}: {m['shown']} frames shown, {m['skipped']} skipped, last frame {m['last_frame']}; "
              f"picture minus sound clock {m['picture_minus_clock_ms'][0]:+.1f} to {m['picture_minus_clock_ms'][1]:+.1f} ms; "
              f"sound clock {m['clock_s']:.2f} s in {m['wall_s']:.2f} s of wall time ({(m['clock_per_wall'] - 1) * 100:+.2f}%); "
              f"{m['underruns']} sound underruns; {m['run_on_s']:.2f} s run on after the sound")
    raw = os.path.join(run, 'audio.raw')
    if os.path.exists(raw):
        # SDL's disk driver: the mixed output as written (the device format, s16 or f32 stereo)
        size = os.path.getsize(raw)
        with open(raw, 'rb') as f:
            data = f.read(min(size, 48000 * 4 * 600))
        n = len(data) // 2
        vals = struct.unpack(f'<{n}h', data[:n * 2]) if n else ()
        nz = sum(1 for v in vals[::97] if abs(v) > 64)
        share = nz / max(1, len(vals[::97]))
        summary['audio'] = {'bytes': size, 'nonsilent_share_s16': round(share, 4)}
        check(results, 'audio', 'PASS' if share > 0.05 else 'WARN',
              f'sound file {size / 1e6:.1f} MB, {share * 100:.1f}% of samples not silent (read as s16)')


def report(run, args):
    results, summary = [], {'run': os.path.basename(run)}
    scen = json.loads(read(os.path.join(run, 'scenario.json'), '{}') or '{}')
    runtxt = read(os.path.join(run, 'run.txt'))
    log = read(os.path.join(run, 'game.log'))
    rlog = read(os.path.join(run, 'live', 'stderr.log'))
    env = dict(l.split('=', 1) for l in read(os.path.join(run, 'env.txt')).splitlines() if '=' in l)
    summary['scenario'] = scen.get('name')
    summary['aspect'] = env.get('XENO_PC_WIDESCREEN')
    exit_frame = int(env.get('XENO_PC_EXIT_FRAME', '0') or 0)

    # exit
    m = re.search(r'game exited rc=(-?\d+) after (\d+)s', runtxt)
    reached = re.search(r'frame (\d+): exiting \(XENO_PC_EXIT_FRAME\)', log)
    rr = re.search(r'renderer \(cmd \d+\) exited rc=(-?\d+)', runtxt)
    summary['game_rc'] = int(m.group(1)) if m else None
    summary['seconds'] = int(m.group(2)) if m else None
    if m and m.group(1) == '0' and reached:
        check(results, 'exit', 'PASS', f'exited at frame {reached.group(1)} (rc 0) after {m.group(2)} s')
    elif m and m.group(1) == '0':
        check(results, 'exit', 'WARN', f'exited rc 0 after {m.group(2)} s, but not at the exit frame')
    else:
        last = re.findall(r'gs: frame (\d+)', log)
        check(results, 'exit', 'FAIL', ('game killed' if 'game killed' in runtxt else f'game rc {m.group(1) if m else "?"}')
              + (f', last frame logged {last[-1]}' if last else ''))
    if rr is None or rr.group(1) != '0':
        check(results, 'renderer-exit', 'FAIL', 'renderer killed or failed: ' + (rr.group(0) if rr else 'no exit line'))
    else:
        check(results, 'renderer-exit', 'PASS', 'renderer exited 0')

    # windows
    warn = len(re.findall(r'WARNING: \d+ visible window', runtxt))
    check(results, 'windows', 'PASS' if warn == 0 else 'FAIL', f'{warn} visible-window warnings')

    # crash text
    crash = [l for l in (log + '\n' + rlog).splitlines() if CRASH.search(l)]
    bt = re.search(r'\[pc\] backtrace: ([0-9a-f ]+)', log)
    check(results, 'crash', 'FAIL' if crash else 'PASS',
          (crash[0][:200] + (f'; backtrace {bt.group(1).strip()} (link addresses: i686-w64-mingw32-addr2line -f -e '
                             'xenosaga-game.exe)' if bt else '')) if crash else 'no crash text in the logs')
    hung = re.search(r'game hung at frame (\d+)', read(os.path.join(run, 'run.txt')))
    if hung:
        check(results, 'hang', 'FAIL', f'the game stopped at frame {hung.group(1)} for 150 s; stacks in hang-stacks.txt')
    missing = re.findall(r'call to missing overlay code \S+', log)
    if missing:
        check(results, 'missing-code', 'WARN', f'{len(missing)} calls to missing overlay code, e.g. {missing[0]}')

    # ring
    try:
        stats = json.loads(read(os.path.join(run, 'live', 'stats.json')))
    except ValueError:
        stats = {}
    ring = stats.get('ring', {})
    summary['ring'] = {k: ring.get(k) for k in ('ticks', 'dropped', 'torn', 'missing_meshes', 'missing_models',
                                                 'missing_textures', 'ticks_with_missing_assets', 'unresolved_tables')}
    if not ring:
        check(results, 'ring', 'FAIL', 'no renderer stats')
    else:
        miss = ring.get('missing_meshes', 0) + ring.get('missing_models', 0) + ring.get('missing_textures', 0)
        st = 'PASS' if miss == 0 and ring.get('ticks_with_missing_assets', 0) == 0 else 'FAIL'
        if st == 'PASS' and (ring.get('torn', 0) or ring.get('dropped', 0) > 20):
            st = 'WARN'
        check(results, 'ring', st, f"{ring.get('ticks')} ticks, {ring.get('dropped')} dropped, {ring.get('torn')} torn, "
              f"missing meshes/models/textures {ring.get('missing_meshes')}/{ring.get('missing_models')}/"
              f"{ring.get('missing_textures')}, {ring.get('ticks_with_missing_assets')} ticks with missing assets")

    # pairing
    gp = stats.get('gs_pairing')
    if gp and gp.get('frames'):
        share = gp['matched'] / gp['frames']
        summary['gs_match'] = round(share, 4)
        want = float(scen.get('checks', {}).get('min_pairing', 0.9))
        check(results, 'pairing', 'PASS' if share >= want else 'WARN',
              f"gs_match {share * 100:.1f}% of {gp['frames']} frames (want {want * 100:.0f}%), far frames {gp.get('far_frames')}, "
              f"held {gp.get('held')}")
    else:
        check(results, 'pairing', 'WARN', 'no gs_pairing in the stats')
    summary['link_pictures'] = stats.get('link_pictures')

    # fps
    fps = [int(v) for v in re.findall(r'gs: [\d.]+s/\d+ frames \| game (\d+) fps', log)]
    vals = fps[10:] or fps  # the first ten seconds are start-up
    if vals:
        vs = sorted(vals)
        summary['fps'] = {'samples': len(vs), 'min': vs[0], 'p10': vs[len(vs) // 10], 'median': statistics.median(vs)}
        want = int(scen.get('checks', {}).get('min_fps_median', 27))
        check(results, 'fps', 'PASS' if statistics.median(vs) >= want else 'WARN',
              f"game fps median {statistics.median(vs):g}, p10 {vs[len(vs) // 10]}, min {vs[0]} over {len(vs)} one-second "
              f"samples (rough: other work shares this PC)")
    else:
        check(results, 'fps', 'WARN', 'no gs fps lines')

    # log expectations
    for pat in scen.get('checks', {}).get('log_has', []):
        hit = re.search(pat, log)
        check(results, 'log', 'PASS' if hit else 'FAIL', f'expects /{pat}/: ' + (hit.group(0)[:120] if hit else 'not found'))
    for pat in scen.get('checks', {}).get('log_lacks', []):
        hit = re.search(pat, log)
        check(results, 'log', 'FAIL' if hit else 'PASS', f'forbids /{pat}/: ' + (hit.group(0)[:120] if hit else 'absent'))
    for pat in scen.get('checks', {}).get('files', []):
        import glob
        hits = glob.glob(os.path.join(run, pat))
        check(results, 'files', 'PASS' if hits else 'FAIL', f'expects {pat}: ' + (f'{len(hits)} found' if hits else 'none'))
    summary['playtest_lines'] = re.findall(r'playtest: [^\n]*', log)
    summary['autosaves'] = len(re.findall(r'autosave written', log))

    if scen.get('movies'):
        movie_check(run, log, results, summary)

    # hash baseline
    if args.baselines:
        hp = os.path.join(run, 'frames.hash')
        base = os.path.join(args.baselines, f"{scen.get('name')}-{(summary['aspect'] or '').replace(':', '')}.hash")
        cur = dict(l.split(' ', 1) for l in read(hp).splitlines() if l.strip())
        if args.save_baseline and cur:
            os.makedirs(args.baselines, exist_ok=True)
            shutil.copyfile(hp, base)
            check(results, 'hash', 'PASS', f'baseline saved: {base} ({len(cur)} frames)')
        elif os.path.exists(base):
            ref = dict(l.split(' ', 1) for l in read(base).splitlines() if l.strip())
            common = [k for k in ref if k in cur]
            diff = [k for k in common if ref[k] != cur[k]]
            summary['hash'] = {'compared': len(common), 'differ': len(diff), 'first': diff[0] if diff else None}
            check(results, 'hash', 'PASS' if common and not diff else 'WARN',
                  f'{len(diff)} of {len(common)} frame hashes differ from {os.path.basename(base)}'
                  + (f', first at frame {diff[0]}' if diff else ''))

    # shots: the sheet, the marks, then the PPMs go
    pts = tick_map(log)
    shots = [s for s in hd_shots(run)]
    for s in shots:
        s['frame'] = tick_to_frame(pts, s['tick']) if s['tick'] is not None else None
    marks = {int(k): v for k, v in (scen.get('marks') or {}).items()}
    mark_files = []
    if Image is not None and shots:
        ppm_shots = [s for s in shots if s['file'].endswith('.ppm')]
        for f, what in sorted(marks.items()):
            cand = [s for s in ppm_shots if s['frame'] is not None and s['frame'] >= f]
            if not cand:
                continue
            s = min(cand, key=lambda s: s['frame'])
            s['mark'] = what
            md = os.path.join(run, 'marks')
            os.makedirs(md, exist_ok=True)
            safe = re.sub(r'[^a-z0-9]+', '-', what.lower()).strip('-')
            out = os.path.join(md, f"{f:05d}-{safe}.png")
            read_ppm(s['file']).save(out, optimize=True)
            mark_files.append({'mark': what, 'frame': f, 'shot_frame': s['frame'], 'png': out})
        title = f"{summary['run']}  ({scen.get('name')}, {summary['aspect']}; {len(ppm_shots)} HD shots)"
        sheet = make_sheet(ppm_shots, os.path.join(run, 'sheet.png'), title)
        summary['sheet'] = sheet
        if sheet and args.sheet_dir:
            os.makedirs(args.sheet_dir, exist_ok=True)
            shutil.copyfile(sheet, os.path.join(args.sheet_dir, f"{summary['run']}.png"))
        for s in ppm_shots:
            os.remove(s['file'])
    if Image is not None:
        # the game's own frames (its 4:3 or anamorphic picture as the PS2 path draws it): a small
        # sheet for tuning a scenario's input timings, a PNG per mark, then the PPMs go
        game = []
        for d, pat in ((os.path.join(run, 'shots'), r'frame_(\d+)\.ppm$'), (run, r'm(\d+)\.ppm$')):
            for n in sorted(os.listdir(d)) if os.path.isdir(d) else []:
                m = re.match(pat, n)
                if m:
                    game.append({'file': os.path.join(d, n), 'frame': int(m.group(1)), 'secs': 0, 'kind': 'game',
                                 'mark': marks.get(int(m.group(1))) if n.startswith('m') else None})
        game.sort(key=lambda s: s['frame'])
        if game:
            gs = make_sheet(game, os.path.join(run, 'game-sheet.png'),
                            f"{summary['run']}: the game's own frames ({len(game)})", max_tiles=72, tile_w=240, cols=8,
                            show_secs=False)
            summary['game_sheet'] = gs
            for s in game:
                if s['mark']:
                    os.makedirs(os.path.join(run, 'marks'), exist_ok=True)
                    read_ppm(s['file']).save(os.path.join(run, 'marks', f"{s['frame']:05d}-game.png"), optimize=True)
                os.remove(s['file'])
    summary['marks'] = mark_files
    summary['hd_shots'] = len(shots)
    summary['results'] = results
    worst = 'FAIL' if any(r['status'] == 'FAIL' for r in results) else 'WARN' if any(r['status'] == 'WARN' for r in results) else 'PASS'
    summary['status'] = worst

    md = [f"# {summary['run']}: {worst}", '', f"Scenario `{scen.get('name')}` at {summary['aspect']}: {scen.get('about', '')}", '',
          '| Check | Result | Detail |', '| --- | --- | --- |']
    md += [f"| {r['check']} | {r['status']} | {r['text'].replace('|', '/')} |" for r in results]
    if summary['playtest_lines']:
        md += ['', 'Playtest log lines:', ''] + [f'- `{l}`' for l in summary['playtest_lines'][:40]]
    if mark_files:
        md += ['', 'Marks (the first HD shot at or after the frame):', '']
        md += [f"- frame {m['frame']} ({m['mark']}): `marks/{os.path.basename(m['png'])}`, shot at frame {m['shot_frame']}"
               for m in mark_files]
    with open(os.path.join(run, 'report.md'), 'w', encoding='utf-8') as f:
        f.write('\n'.join(md) + '\n')
    with open(os.path.join(run, 'report.json'), 'w', encoding='utf-8') as f:
        json.dump(summary, f, indent=1)
    print(f"{summary['run']}: {worst}")
    for r in results:
        print(f"  {r['status']:4} {r['check']}: {r['text']}")
    return summary


def write_summary(out, runs):
    rows = ['| Run | Status | Exit | Ring | gs_match | fps median | Autosaves | HD shots |', '| --- | --- | --- | --- | --- | --- | --- | --- |']
    for run in runs:
        try:
            s = json.loads(read(os.path.join(run, 'report.json')))
        except ValueError:
            rows.append(f'| {os.path.basename(run)} | no report | | | | | | |')
            continue
        ex = next((r['status'] for r in s['results'] if r['check'] == 'exit'), '?')
        ring = next((r['status'] for r in s['results'] if r['check'] == 'ring'), '?')
        rows.append(f"| {s['run']} | {s['status']} | {ex} | {ring} | {s.get('gs_match', '')} | "
                    f"{(s.get('fps') or {}).get('median', '')} | {s.get('autosaves')} | {s.get('hd_shots')} |")
    with open(out, 'w', encoding='utf-8') as f:
        f.write('\n'.join(rows) + '\n')
    print('\n'.join(rows))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('runs', nargs='+')
    ap.add_argument('--summary')
    ap.add_argument('--sheet-dir')
    ap.add_argument('--baselines')
    ap.add_argument('--save-baseline', action='store_true')
    args = ap.parse_args()
    if args.summary:
        write_summary(args.summary, args.runs)
        return
    for r in args.runs:
        report(r, args)


if __name__ == '__main__':
    main()
