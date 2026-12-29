"""Correlate the memory panel's orange GPU trace with real OpenGL texture previews.

python -B tests/Ui/EditorMemoryChartSmoke.py --build build/x64-Release --config Release --out build/measure-memory
"""
import argparse
import math
from pathlib import Path
import struct
import shutil
from statistics import median

from AssetPreviewSmoke import write
from ContentBrowserMenuSmoke import check, editor, wait, widget
from EditorLocalizationSmoke import stage
from EditorPluginPanelSmoke import data
from GameUiSmoke import ROOT, project_copy
from UiThemeEditorSmoke import Native


SMALL = "textures/quadrants.wtex"
LARGE = "textures/cloth/linen_border.wtex"
MIB = 1024 * 1024


def find(tree, key):
    return next((n for n in tree if n["visible"] and int(n["id"]) == widget(key)), None)


def summary(tree):
    n = find(tree, "memory.summary")
    if not n:
        return None
    values = {key: float(value) for key, value in (s.split("=", 1) for s in n["value"].split())}
    if not values["trendFrames"]:
        return None
    values.update(rect=n["rect"], frame=n["frame"])
    for key in ("trendHeapMiB", "trendGpuMiB"):
        check(values["minMiB"] <= values[key] <= values["maxMiB"], values)
    return values


def preview_size(source, preview):
    # Both template assets use embedded PNG data, a 1024 px RGBA8 draft
    # (one level) and a full-resolution BC7 artifact with a complete mip chain.
    png = source.split(b"---payload\n", 1)[1]
    check(png.startswith(b"\x89PNG\r\n\x1a\n"), "missing embedded PNG")
    width, height = struct.unpack_from(">II", png, 16)
    check(f"format=bc7;size={width}x{height};" in preview, preview)
    factor = min(1, 1024 / max(width, height))
    draft = math.floor(width * factor) * math.floor(height * factor) * 4
    bc7, levels = 0, 0
    while True:
        # Each BC7 block consumes 16 bytes, including partly occupied blocks.
        bc7 += ((width + 3) // 4) * ((height + 3) // 4) * 16
        levels += 1
        if width == height == 1:
            return {"draftRgba8": draft, "bc7": bc7, "mips": levels, "total": draft + bc7}
        width, height = max(1, width // 2), max(1, height // 2)


def chart_traces(image, rect):
    # The tree places memory.summary at the plot's top left. Restrict detection
    # to the 96 px plot, excluding the sides where scrolling can obscure it.
    width, height, pixels = image
    x, y, extent, _ = map(round, rect)
    check(0 <= x < x + extent <= width and 0 <= y < y + 96 <= height, rect)
    orange, green = {}, {}
    for row in range(y, y + 96):
        for col in range(x + 5, x + extent - 10):
            i = 3 * (row * width + col)
            r, g, b = pixels[i:i+3]
            # The orange stroke is tinted by the translucent green heap fill.
            if r > 145 and g > 85 and r - g > 20 and g - b > 40:
                orange.setdefault(col, []).append(row + .5)
            if g > 120 and g - r > 26 and g - b > 26:
                green.setdefault(col, []).append(row + .5)
    return orange, green


def measure(send, project, out, report):
    state = data(send, "state.dump")
    report.update(pid=send.pid, port=send.port, backend=state["backend"], scene=state["scene"])
    check(Path(state["scene"]).stem == "ScriptingShowcase", state["scene"])
    originals = {p: (project / "assets" / p).read_bytes() for p in (SMALL, LARGE)}
    samples = report["observations"] = []
    runs = report["stages"] = []
    native = Native(send, out)

    def observe():
        tree = native.nodes()
        reading = summary(tree)
        if reading:
            samples.append(reading)
        return reading

    def ready(start):
        reading = observe()
        if not reading or reading["frame"] < start or reading["trendFrames"] < 600:
            return None
        return reading

    def sample(name, target):
        send("asset.open", path=target)
        def baked():
            preview = find(native.nodes(), "texture.preview.image")
            if preview and "source=" + target in preview["value"] and "kind=artifact" in preview["value"]:
                return preview

        preview = wait("baked preview " + target, baked, 45)
        send("ui.activate", panel="memory")
        first = wait("memory samples", lambda: ready(0), 35)
        print("initial", name, first, flush=True)
        # Wait through upload, bake and deferred texture destruction. Keep at
        # least 40 frames per plateau so the final plot shows both transitions.
        def settled():
            reading = ready(first["frame"] + 65)
            if not reading or len(samples) < 3:
                return None
            if any(s["gpuResident"] != reading["gpuResident"] for s in samples[-3:]):
                return None
            if not math.isclose(reading["trendGpuMiB"], reading["gpuResident"] / MIB, abs_tol=1e-4):
                return None
            return reading, preview

        reading, preview = wait("settled " + name, settled, 20)
        image, tree = native.capture(name)
        current = summary(tree)
        stats = data(send, "prof.memory")
        check(stats["collected"] and stats["gpuResident"] == current["gpuResident"] == reading["gpuResident"],
              (name, stats, current, reading))
        check(math.isclose(current["trendGpuMiB"], stats["gpuResident"] / MIB, abs_tol=1e-4), current)
        entry = {"stage": name, "preview": preview["value"], "telemetry": stats, "memory": current,
                 "fromFrame": first["frame"], "toFrame": current["frame"]}
        entry["previewBytes"] = preview_size(originals[target], preview["value"])
        runs.append(entry)
        print(name, entry, flush=True)
        return image

    sample("small", SMALL)
    sample("large", LARGE)
    final = sample("released", SMALL)
    check(all((project / "assets" / p).read_bytes() == b for p, b in originals.items()), "source changed")
    a, b, c = [stage["memory"]["gpuResident"] for stage in runs]
    check(b > a and b > c, ("VRAM did not rise then fall", a, b, c))
    expected_delta = runs[1]["previewBytes"]["total"] - runs[0]["previewBytes"]["total"]
    check(b - a == b - c == expected_delta, ("unexpected resident texture delta", a, b, c, expected_delta))
    report["textureDeltaBytes"] = expected_delta
    check(all(s["trendHeapMiB"] > s["trendGpuMiB"] and s["heapLive"] > s["gpuResident"] for s in samples),
          ("heap must stay above VRAM", min(s["trendHeapMiB"] - s["trendGpuMiB"] for s in samples)))
    last = runs[-1]["memory"]
    orange, green = chart_traces(final, last["rect"])
    x, y, width, _ = last["rect"]
    shared = orange.keys() & green.keys()
    check(len(shared) >= .95 * width, ("missing chart strokes", len(shared), width))
    # Includes transitions while the texture editor occupied a different tab.
    gap = min(min(orange[col]) - max(green[col]) for col in shared)
    check(gap > 0, ("heap must be above resident memory on the whole plot", gap))
    report.update(orangeColumns=len(orange), greenColumns=len(green), pairedColumns=len(shared), minGapPixels=gap)
    trace = {col: median(rows) for col, rows in orange.items()}
    # Compare all three plateaus in one captured plot, using a single axis
    # range even if CPU-side decompression temporarily enlarged that range.
    for entry in runs:
        # A status sample is collected just before capture. Read the interior of
        # each stable plateau, avoiding turnarounds, raster joins and scrollbars.
        age = last["frame"] - entry["toFrame"]
        left = x + width * (1 - (age + 42) / (last["trendFrames"] - 1))
        right = x + width * (1 - (age + 14) / (last["trendFrames"] - 1))
        check(x <= left < right <= x + width, (entry, last))
        rows = [row for col, row in trace.items() if left <= col <= right]
        check(len(rows) > .8 * (right - left), (entry, rows))
        gpu = entry["telemetry"]["gpuResident"] / MIB
        predicted = y + 92 - 86 * (gpu - last["minMiB"]) / (last["maxMiB"] - last["minMiB"])
        entry["pixels"] = {"left": left, "right": right, "observedY": median(rows), "expectedY": predicted,
                           "columns": len(rows)}
        check(abs(median(rows) - predicted) <= 1.5, (entry["pixels"], gpu, last))
    before, loaded, released = [r["pixels"]["observedY"] for r in runs]
    check(loaded < before and loaded < released, ("orange line direction", before, loaded, released))
    report.update(ok=True, observedY=[before, loaded, released], gpuBytes=[a, b, c])
    print("PASS: resident bytes", [a, b, c], "orange screen Y", report["observedY"], flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--config", choices=("Release", "Debug"), required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()
    out = args.out.resolve()
    check(ROOT / "build" in out.parents and (ROOT / "build").resolve() == ROOT / "build", out)
    out.mkdir(parents=True, exist_ok=False)
    exe = stage(args.build.resolve(), out, args.config)
    project = project_copy(out)
    game = project / f"build/x64-{args.config}/bin/{args.config}/Game/{args.config}/Game.dll"
    game.parent.mkdir(parents=True, exist_ok=True)
    shutil.copy2(exe.parent / "bin/Game.dll", game)
    layout = out / "initial.layout.json"
    write(layout, {"version": 2, "root": {"type": "split", "direction": "column", "ratio": .62, "children": [
        {"type": "tabs", "panels": ["view"], "active": 0},
        {"type": "tabs", "panels": ["memory", "content_browser"], "active": 0}]}})
    report = {"ok": False}
    try:
        with editor(exe, project, out, "memory", width=1088, height=810, restore_layout=layout, language="en") as send:
            measure(send, project, out, report)
    finally:
        write(out / "memory-chart.json", report)


if __name__ == "__main__":
    main()
