"""Fail on incomplete routes, inactive cache tests or mismatched inputs."""
import csv
import re
import sys
from pathlib import Path

root = Path(sys.argv[1])
reference = {}


def check(condition, message):
    if not condition:
        raise SystemExit(f"{name}: {message}")


for name, expected in (("shadow", (1, 1, 1)), ("combined", (1, 1, 0)),
                       ("base", (0, 0, 0)), ("reference", None)):
    case = root / name
    conditions = (case / "conditions.txt").read_text()
    log = (case / "run.log").read_text(errors="replace")
    check("game_exit=0" in conditions, "nonzero exit or missing exit status")
    check("game: pi_beach_00" in log, "beach level missing")
    check("UCUS98653" in log, "unexpected game")
    hashes = dict((Path(key).name, value) for value, key in
                  re.findall(r"^([a-f0-9]{64})  (.+)$", conditions, re.M))
    for key in ["route.txt", "image.bin", "settings.txt"] + (["go", "libSDL3.so.0"] if expected else []):
        check(key in hashes and reference.setdefault(key, hashes[key]) == hashes[key],
              f"missing or different {key}")
    with (case / "frames.csv").open(newline="") as source:
        frames = list(csv.DictReader(source))
    check([int(r["frame"]) for r in frames] == list(range(1, 1261)), "incomplete frame sequence")
    check(float(frames[-1]["virtual_ms"]) >= 41500, "incomplete comparison window")
    if expected:
        reuse, state, verify = expected
        check(f"backend=vk hw=1 direct=1 reuse={reuse} state={state} verify={verify}" in conditions,
              "incorrect switches")
        check("adapter: Mali-G31" in log, "wrong Vulkan adapter")
        for kind, enabled in [("parameter", reuse), ("state", state)]:
            hits = re.search(kind + r" reuse hits: (\d+)", log)
            check(hits and (int(hits[1]) > 0) == bool(enabled), f"{kind} cache coverage")
            print(name, kind, hits[1])
        with (case / "gpu.csv").open(newline="") as source:
            gpu = list(csv.DictReader(source))
        check([r["frame"] for r in gpu] == [r["frame"] for r in frames], "GPU frame mismatch")
    else:
        check("backend=gles" in conditions and "hardware transform" in log, "wrong GLES path")
    for index in (1240, 1255):
        picture = case / "frames" / f"frame_{index:06}.png"
        check(picture.is_file() and picture.stat().st_size > 0, "capture missing")
        print(name, index, frames[index - 1]["virtual_ms"], "ms guest")
print("PASS route, inputs, frame coverage and cache activation")
