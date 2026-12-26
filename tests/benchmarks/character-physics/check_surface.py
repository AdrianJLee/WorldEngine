"""Compare the two real presented frames from the pressure lab. Python 3, no GPU readback API."""
import argparse
from itertools import product
import json
import math
from pathlib import Path
from project import ACTOR_SEPARATION, CAMERA_Z, VOLUME_SCENES


def capture(folder, unloaded):
    settings = json.loads((folder / "settings.json").read_text())
    if settings.pop("unloaded") is not unloaded or settings.get("scene") not in VOLUME_SCENES:
        raise ValueError("Pass the loaded pressure capture first, then its unloaded reference")
    if int((folder / "exit.txt").read_text()) != 0:
        raise ValueError(f"Host failed: {folder}")
    log = (folder / "stdout.log").read_text(encoding="utf-8", errors="replace")
    if f"RHI backend initialized: {settings['backend']}" not in log:
        raise ValueError("Different backend than requested")
    marker = "[cushion-control]" if settings["scene"] == "CushionControl" else "[volume-control]"
    if unloaded:
        if marker in log:
            raise ValueError("Reference was driven by the pressure script")
    elif marker + " PASS" not in log:
        raise ValueError("Pressure cycle did not finish before the capture")
    w, h = map(int, settings["size"].split("x"))
    with (folder / "present.ppm").open("rb") as stream:
        if (stream.readline().strip() != b"P6" or stream.readline().split() != [str(w).encode(), str(h).encode()]
                or stream.readline().strip() != b"255"):
            raise ValueError("Unrecognised capture format")
        pixels = stream.read()
    if len(pixels) != w*h*3:
        raise ValueError("Incomplete capture")
    return settings, pixels


def region(w, h, origin):
    # Project the eight corners of the authored bind volume using the lab camera.
    # Orientations and centres match project.py's stationary pair in VolumeControl.
    yaw = math.radians(24)
    focal = h/(2*math.tan(math.radians(20)))
    xs, ys = [], []
    for x, y, z in product((0, .2), (1.27, 1.53), (.01, .21)):
        depth = CAMERA_Z - (.22 + z*math.cos(yaw) - x*math.sin(yaw))
        xs.append(w/2 + focal*(origin + x*math.cos(yaw) + z*math.sin(yaw))/depth)
        ys.append(h/2 - focal*(.035+y-1.42)/depth)
    return (max(0, math.floor(min(xs))), min(w, math.ceil(max(xs))),
            max(0, math.floor(min(ys))), min(h, math.ceil(max(ys))))


def compare(loaded, reference):
    settings, a = capture(loaded, False)
    baseline, b = capture(reference, True)
    if settings != baseline:
        raise ValueError("Project, binaries, capture timing and rendering settings must match")
    w, h = map(int, settings["size"].split("x"))

    def changed(box):
        x0, x1, y0, y1 = box
        # Ignore low-level quantisation noise. Require a localised patch rather than
        # isolated different pixels from the temporal post processing sequence.
        pixels = 0
        for y in range(y0, y1):
            for i in range(3*(w*y+x0), 3*(w*y+x1), 3):
                if any(abs(a[i+j]-b[i+j]) > 4 for j in range(3)):
                    pixels += 1
        return pixels

    if settings["scene"] == "CushionControl":
        # The top-down camera places the two pads on opposite sides of the centre line.
        subject, control = (0, w//2, h//4, h*3//4), (w//2, w, h//4, h*3//4)
    else:
        subject = region(w, h, -ACTOR_SEPARATION)
        control = region(w, h, ACTOR_SEPARATION)
    moved, noise = changed(subject), changed(control)
    result = dict(backend=settings["backend"], scene=settings["scene"], size=settings["size"], pressure_rect=subject,
                  control_rect=control, pressure_pixels=moved, control_pixels=noise)
    print(json.dumps(result))
    if moved < max(64, (subject[1]-subject[0])*(subject[3]-subject[2])//1000) or moved < 8*(noise+1):
        raise ValueError("No clear local change on the pressurised mannequin versus its control")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("loaded", type=Path)
    parser.add_argument("reference", type=Path)
    args = parser.parse_args()
    compare(args.loaded, args.reference)
