#!/usr/bin/env python3
"""Generates the files derived from the game: the C++ tables read from `Runtime.exe` and the test references (golden TSVs).

None of them is committed, since they come from the original game. CMake runs this script at build time when the game folder
is known (OMIKRON_GAME_DIR).

Usage:
    python3 tools/generate.py --game-dir <installation> --out-dir <dir> tables|goldens [--jobs N] [--only NAME ...]
    python3 tools/generate.py --list tables|goldens      # output paths, relative to --out-dir, one per line

Tables are written to <out-dir>/src, references to <out-dir>/data; the references need the tables. Requires Python 3 and capstone (`pip install capstone`).
"""
import argparse
import concurrent.futures as cf
import os
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))

# name: (script, arguments, outputs). Arguments: {game} = game folder, {exe} = Runtime.exe, {out}/{out2} = the outputs,
# {ui_tables} = the generated ui_tables.cpp (the tables are generated first).
TABLES = {
    "ui_tables": ("gen_ui_tables.py", ["--game-dir", "{game}", "--out", "{out}"], ["src/ui_tables.cpp"]),
    # Also writes binding_defaults.cpp next to its output.
    "options_table": ("gen_option_table.py", ["--game-dir", "{game}", "--out", "{out}"], ["src/options_table.cpp", "src/binding_defaults.cpp"]),
    "key_name_table": ("gen_key_name_table.py", ["--game-dir", "{game}", "--out", "{out}"], ["src/key_name_table.cpp"]),
    "area_map_tables": ("gen_area_map_tables.py", ["--game-dir", "{game}", "--out", "{out}"], ["src/area_map_tables.cpp"]),
}

# Generators that take the executable (`--runtime`) rather than the game folder.
_RUNTIME_ONLY = {"animated_color", "env_projection", "lighting", "path_tangent", "projection", "slider_follow", "slider_motion",
                 "slider_steer", "sound3d"}
# Output name when it differs from <name>_golden.tsv.
_OUTPUT = {"iam_state": "iam_start_golden.tsv", "tag": "tag_scripts_golden.tsv"}
# Generators that read the generated UI tables.
_UI_TABLES = {"ui_layout", "ui_draw", "ui_objects", "ui_menu_slide", "ui_screens", "ui_page", "ui_text"}
_NAMES = ["adpcm", "anim_math", "animated_color", "animation", "area_map", "best_times", "cloud", "combat_log", "ctl",
          "elapsed_clock", "env_projection", "fade_noise", "fnt", "game_text", "head_aim", "hud_draw", "iam_dialog", "iam_global",
          "iam", "iam_scene", "iam_state", "lighting", "md_table", "meca_text", "particles", "path_tangent", "pose", "projection",
          "radar", "save", "save_text", "scene_timer", "screen_fade", "screen_noise", "scx", "slider_follow", "slider_motion",
          "slider_steer", "sound3d", "tag", "text_layout", "three_do_extras", "three_do", "three_dt", "ui_draw", "ui_hooks",
          "ui_layout", "ui_list", "ui_menu_slide", "ui_objects", "ui_options", "ui_page", "ui_providers", "ui_scene", "ui_screens",
          "ui_slide", "ui_text", "ui_timers", "wre"]


def _goldens():
    jobs = {}
    for name in _NAMES:
        out = "data/" + _OUTPUT.get(name, name + "_golden.tsv")
        if name in _RUNTIME_ONLY:
            args = ["--runtime", "{exe}"]
        elif name in ("adpcm", "text_layout"):
            args = ["--runtime", "{exe}", "--game-dir", "{game}"]
        else:
            args = ["--game-dir", "{game}"]
        if name in _UI_TABLES:
            args += ["--ui-tables", "{ui_tables}"]
        outs = [out]
        args += ["--out", "{out}"]
        if name == "iam_scene":
            outs.append("data/iam_area_golden.tsv")
            args += ["--out-area", "{out2}"]
        jobs[name] = ("gen_%s_golden.py" % name, args, outs)
    return jobs


GROUPS = {"tables": TABLES, "goldens": _goldens()}


def _run(name, job, game, exe, out_dir):
    script, args, outs = job
    paths = [os.path.join(out_dir, o) for o in outs]
    for p in paths:
        os.makedirs(os.path.dirname(p), exist_ok=True)
    tmp = [p + ".tmp" for p in paths]
    values = {"game": game, "exe": exe, "out": tmp[0], "out2": tmp[1] if len(tmp) > 1 else "",
              "ui_tables": os.path.join(out_dir, "src", "ui_tables.cpp")}
    cmd = [sys.executable, os.path.join(HERE, script)] + [a.format(**values) for a in args]
    start = time.monotonic()
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode != 0:
        return name, False, "%s failed (%d):\n%s%s" % (script, r.returncode, r.stdout[-2000:], r.stderr[-4000:])
    # binding_defaults.cpp is written under its final name next to the temporary output.
    for t, p in zip(tmp, paths):
        if os.path.exists(t):
            os.replace(t, p)
        elif not os.path.exists(p):
            return name, False, "%s did not write %s" % (script, p)
    return name, True, "%.1f s" % (time.monotonic() - start)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("group", choices=sorted(GROUPS))
    ap.add_argument("--game-dir")
    ap.add_argument("--out-dir")
    ap.add_argument("--list", action="store_true", help="print the outputs and exit")
    ap.add_argument("--only", nargs="*", help="generate only these entries")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 4)
    args = ap.parse_args()
    jobs = GROUPS[args.group]
    if args.list:
        for _, _, outs in jobs.values():
            print("\n".join(outs))
        return 0
    if not args.game_dir or not args.out_dir:
        ap.error("--game-dir and --out-dir are required")
    try:
        import capstone  # noqa: F401
    except ImportError:
        sys.exit("generate.py: the capstone module is missing (pip install capstone)")
    exe = os.path.join(args.game_dir, "Runtime.exe")
    if not os.path.isfile(exe):
        sys.exit("generate.py: no Runtime.exe in %s" % args.game_dir)
    selected = {n: j for n, j in jobs.items() if not args.only or n in args.only}
    failed = 0
    with cf.ThreadPoolExecutor(max(1, args.jobs)) as pool:
        for name, ok, msg in pool.map(lambda kv: _run(kv[0], kv[1], args.game_dir, exe, args.out_dir), selected.items()):
            if not ok:
                failed += 1
                print("generate.py: " + msg, file=sys.stderr)
    if failed:
        sys.exit("generate.py: %d of %d %s failed" % (failed, len(selected), args.group))
    print("generate.py: %d %s written to %s" % (len(selected), args.group, args.out_dir))
    return 0


if __name__ == "__main__":
    sys.exit(main())
