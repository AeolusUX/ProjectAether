"""Compare guest-time windows and Vulkan stage costs within the isolated replay."""
import argparse
import csv
import math
from pathlib import Path
from statistics import mean


def load(path):
    with path.open(newline="", encoding="utf-8") as source:
        return [{key: float(value) if value else None for key, value in row.items()}
                for row in csv.DictReader(source) if None not in row.values()]


def percentile(values, p):
    return sorted(values)[max(0, math.ceil(p * len(values)) - 1)]


def summarize(path, start, stop):
    data = load(path / "frames.csv")
    rows = [r for r in data if start <= r["virtual_ms"] < stop]
    if not rows:
        print(f"{path.name}: no frames in window")
        return
    costs = [r["host_frame_ms"] for r in rows]
    wall = sum(costs)
    # host_frame_ms includes the first frame, so include its guest step too.
    first = data.index(rows[0])
    guest = rows[-1]["virtual_ms"] - (data[first - 1]["virtual_ms"] if first else 0)
    print(f"{path.name}: {len(rows)} frames, guest {rows[0]['virtual_ms']:.2f}..{rows[-1]['virtual_ms']:.2f} ms, "
          f"wall {wall:.2f} ms, {len(rows) * 1000 / wall:.2f} fps, approximate speed {guest / wall:.3f}x, "
          f"mean {mean(costs):.2f} p95 {percentile(costs, .95):.2f} p99 {percentile(costs, .99):.2f} ms")
    fields = ("ge_ms", "present_ms", "io_ms", "prims", "verts")
    for key in fields:
        values = [r[key] for r in rows if r.get(key) is not None]
        if values:
            print(f"  {key}: mean {mean(values):.2f}, p95 {percentile(values, .95):.2f}, n={len(values)}")
    ge = [r for r in rows if r.get("ge_ms") is not None and r.get("prims")]
    if ge:
        print(f"  GE ms per 1000 PSP primitives: {sum(r['ge_ms'] for r in ge) * 1000 / sum(r['prims'] for r in ge):.2f}")
    if (path / "gpu.csv").exists():
        frame_ids = {r["frame"] for r in rows}
        gpu = load(path / "gpu.csv")
        timings = [r for r in gpu if r["frame"] in frame_ids]
        for key in ("upload_ms", "encode_ms", "window_ms", "acquire_ms", "submit_ms", "fence_ms",
                    "passes", "snapshots", "resolves", "vertices"):
            values = [r[key] for r in timings]
            if values:
                print(f"  Vulkan {key}: mean {mean(values):.2f}, p95 {percentile(values, .95):.2f}")
        if timings and "smoke_total" in timings[0]:
            first = gpu.index(timings[0])
            before = gpu[first - 1] if first else {}
            for effect in ("smoke", "shadow", "blur", "glow"):
                key = effect + "_total"
                removed = timings[-1][key] - before.get(key, 0)
                print(f"  {effect} removed in window: {removed:.0f}")


parser = argparse.ArgumentParser()
parser.add_argument("start_ms", type=float)
parser.add_argument("stop_ms", type=float)
parser.add_argument("cases", nargs="+", type=Path)
args = parser.parse_args()
for case in args.cases:
    summarize(case, args.start_ms, args.stop_ms)
