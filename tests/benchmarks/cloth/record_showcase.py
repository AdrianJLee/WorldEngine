"""Record two real ClothShowcase runs side by side. This is not a benchmark.

python -B tests/benchmarks/cloth/record_showcase.py --backend opengl

Windows Release Runtime, Python with Pillow, ffmpeg/libx264 and ffprobe.
The movie is sampled at 30 Hz on the common 60 Hz physics clock. Readback,
file IO and IPC perturb pacing. Use the separate timing scripts for FPS.
"""
import argparse
import hashlib
import json
import os
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time
from datetime import datetime
from pathlib import Path

from PIL import Image, ImageChops, ImageDraw, ImageFont, ImageStat

from editor import check_diagnostics
from run import HERE, NUMBER, check, digest, stage, write_json


WARMUP, DURATION, FPS = 90, 240, 30
SIZE = (2560, 1440)
CROP = (1024, 0, 2304, 1440)
SIDES = ("before", "after")
SHOTS = ("cut", "tear")


def capture(build, folder, frames, action, args):
    drive = (f'local action, warmup, duration = "{action}", {WARMUP}, {DURATION}\n'
             + (HERE / "RecordShowcase.luau").read_text(encoding="utf-8"))
    project = stage(build, folder, args, drive=drive)
    with socket.socket() as probe:
        probe.bind(("127.0.0.1", 0))
        port = probe.getsockname()[1]
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(WLD_WINDOW_HIDDEN="1", WLD_WINDOW_SIZE="2560x1440", WLD_CLOTH_CPU_TIMING="1",
               WLD_LOG_FILE=str(folder / "host.log"), WLD_FRAME_TIMING_CSV=str(folder / "frames.csv"))
    startup = subprocess.STARTUPINFO()
    startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
    startup.wShowWindow = 0  # SW_HIDE
    argv = [build / "Runtime/Release/Runtime.exe", "--project", project, f"--ai-control={port}"]
    log = folder / "stdout.log"
    deadline = time.monotonic()+args.timeout
    with log.open("wb") as out, (folder / "stderr.log").open("wb") as err:
        with subprocess.Popen(argv, cwd=project, env=env, startupinfo=startup, stdout=out, stderr=err) as proc:
            try:
                # Only request screenshots once our own child confirms that
                # it bound the selected local port. Never inject OS input.
                ready = f"[runtime-ai] control channel listening on 127.0.0.1:{port}".encode()
                while ready not in log.read_bytes():
                    check(proc.poll() is None and time.monotonic() < deadline, f"Runtime did not start, see {log}")
                    time.sleep(.03)
                with socket.create_connection(("127.0.0.1", port), timeout=10) as sock, sock.makefile("rb") as reader:
                    sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
                    seq = 0
                    while proc.poll() is None:
                        check(time.monotonic() < deadline, f"Timed out recording {folder}")
                        seq += 1
                        path = frames / f"r{seq:05d}.ppm"
                        request = dict(seq=seq, cmd="capture.screen", path=str(path))
                        sent = time.monotonic()
                        try:
                            sock.sendall((json.dumps(request, ensure_ascii=False)+"\n").encode())
                            line = reader.readline()
                        except ConnectionError:
                            break  # App.Quit closes the connection at the end of each shot.
                        if not line:
                            break
                        reply = json.loads(line)
                        if reply.get("error") == "server stopping":
                            break
                        check(reply.get("seq") == seq and reply.get("ok"), f"Capture failed: {reply}")
                        # Never build up a queue of duplicate readbacks in a single frame.
                        time.sleep(max(0, 1/40-(time.monotonic()-sent)))
                code = proc.wait(timeout=max(1, deadline-time.monotonic()))
            except BaseException:
                if proc.poll() is None:
                    proc.terminate()
                raise
    check(code == 0, f"Runtime exited with {code}, see {log}")
    raw = log.read_text(encoding="utf-8", errors="replace")
    check_diagnostics(folder, args.backend, raw)
    for marker in ("[window] hidden client 2560x1440 (requested 2560x1440)",
                   "RHI backend initialized: "+args.backend, "[record-ready] "+action, "[record-end]"):
        check(raw.count(marker) == 1, f"Missing or repeated {marker}, see {log}")
    check(not any(s in raw for s in ("[record-error]", "script error:", "update error:", "VUID-")),
          f"Failed recording, see {log}")
    loaded = re.findall(r"\[game-module\] loaded: (.+)", raw)
    check(len(loaded) == 1 and Path(loaded[0].strip()) == project / "build/x64-Release/bin/Release/Game/Release/Game.dll",
          "Did not load staged Game.dll")
    return index_captures(raw, frames, folder, action)


def index_captures(raw, frames, folder, action):
    # The control command is asynchronous. Join each actual frame-end write
    # to its Luau tick and published damage, not the Python request time.
    timeline = []
    motion = cpu = None
    for line in raw.splitlines():
        if "[record-frame]" in line:
            motion = {k: int(v) for k, v in NUMBER.findall(line)}
        elif "[cloth-cpu]" in line:
            cpu = {k: int(v) for k, v in NUMBER.findall(line) if k in ("frame", "draws", "cuts", "tears")}
        elif "[capture] wrote " in line:
            match = re.search(r"[/\\](r\d+\.ppm) \(2560x1440\)", line)
            if match and motion and cpu and motion["tick"] >= -4:
                check(motion["frame"] == cpu["frame"] and cpu["draws"] == 3, "Shifted capture or missing cloth")
                timeline.append(dict(file=match[1], tick=motion["tick"], **cpu))
    check(timeline and timeline[0]["tick"] <= 4 and timeline[-1]["tick"] >= DURATION-4, "Incomplete shot")
    check(all(a["tick"] <= b["tick"] and a["frame"] <= b["frame"] for a, b in zip(timeline, timeline[1:])),
          "Out-of-order capture")
    selected = [min(timeline, key=lambda r: abs(r["tick"]-t)) for t in range(0, DURATION, 60//FPS)]
    error = max(abs(r["tick"]-i*60//FPS) for i, r in enumerate(selected))
    unique = len({r["frame"] for r in selected})
    check(error <= 6 and unique >= len(selected)*.60, f"Capture too sparse: {unique} frames, {error} ticks error")
    check(selected[-1]["cuts" if action == "cut" else "tears"] > selected[0]["cuts" if action == "cut" else "tears"],
          "No new visible-window damage")
    if action == "cut":
        strokes = [dict(NUMBER.findall(line)) for line in raw.splitlines() if "[record-blade]" in line]
        check({int(e["line"]) for e in strokes if int(e["segments"]) > 0} == {1, 2, 3}, "Empty stroke")
        check(sum(int(e["segments"]) for e in strokes) == selected[-1]["cuts"], "Unattributed blade damage")
    write_json(folder / "capture.json", dict(action=action, captures=len(timeline), unique_frames=unique,
                                             max_sample_error_ticks=error, frames=selected))
    return selected


def encode_shot(pipe, action, clips, out, fonts):
    title, number = fonts
    evidence = {}
    counters = {}
    for side in SIDES:
        counters[side] = dict(reference=None, hashes=set(), change=0)
    for index in range(DURATION*FPS//60):
        view = Image.new("RGB", SIZE)
        for i, side in enumerate(SIDES):
            frames, selected = clips[side]
            info = selected[index]
            with Image.open(frames / info["file"]) as image:
                check(image.size == SIZE and image.mode == "RGB", "Invalid source frame")
                tile = image.crop(CROP)
            # Restrict the motion check to the linen, excluding the animated
            # mannequin and all captions. Keep raw stills for independent review.
            detail = tile.crop((180, 240, 1090, 997)).convert("L").resize((180, 150))
            state = counters[side]
            if not index:
                values = ImageStat.Stat(detail)
                check(values.mean[0] > 10 and values.stddev[0] > 4, "Black or featureless curtain")
                state["reference"] = detail
            state["hashes"].add(hashlib.sha256(detail.tobytes()).digest())
            delta = ImageStat.Stat(ImageChops.difference(detail, state["reference"])).mean[0]
            state["change"] = max(state["change"], delta)
            if index in (0, 2*FPS, 3*FPS):
                shutil.copyfile(frames / info["file"], out / f"{action}-{side}-{index:03d}.ppm")
            view.paste(tile, (i*1280, 0))
        draw = ImageDraw.Draw(view)
        draw.rectangle((0, 0, 2559, 111), fill="#12191f")
        draw.rectangle((1278, 0, 1281, 1439), fill="#12191f")
        for i, side in enumerate(SIDES):
            row = clips[side][1][index]
            x = 1280*i
            color = ("#edbf86", "#8edac8")[i]
            draw.rectangle((x+42, 36, x+49, 76), fill=color)
            draw.text((x+72, 54), ("优化前", "优化后")[i], font=title, fill=color, anchor="lm")
            label = "交叉切割" if action == "cut" else "抓取撕裂"
            draw.text((x+290, 54), label, font=title, fill="white", anchor="lm")
            counter = f"切段  {row['cuts']}" if action == "cut" else f"撕裂断边  {row['tears']}"
            draw.text((x+1232, 55), counter, font=number, fill="#d3dce4", anchor="rm")
        pipe.write(view.tobytes())
    for side, state in counters.items():
        check(len(state["hashes"]) >= 30 and state["change"] > 2, f"No visible motion: {action} {side}")
        evidence[side] = dict(unique_linen_images=len(state["hashes"]), peak_luma_change=state["change"])
    return evidence


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--before", type=Path, default=Path("build/cloth-pacing/baseline"))
    parser.add_argument("--after", type=Path, default=Path("build/x64-Release"))
    parser.add_argument("--backend", choices=("opengl", "vulkan"), default="opengl")
    parser.add_argument("--timeout", type=int, default=90, help="Per Runtime process, in seconds")
    parser.add_argument("--keep-frames", action="store_true", help="Keep all raw PPMs, about 10 GB")
    parser.set_defaults(every_frame=False, project_defaults=True, present_wait=None)
    args = parser.parse_args()
    if sys.platform != "win32" or not shutil.which("ffmpeg") or not shutil.which("ffprobe"):
        parser.error("Requires Windows, ffmpeg and ffprobe on PATH")
    builds = {}
    for side in SIDES:
        path = Path(os.path.abspath(getattr(args, side)))
        check(path.is_relative_to(HERE.parents[2]) and path.resolve(strict=True).is_relative_to(HERE.parents[2]),
              "Use a build in this engine checkout")
        builds[side] = path.resolve()
    fonts = Path(os.environ["WINDIR"]) / "Fonts"
    captions = (ImageFont.truetype(str(fonts / "msyhbd.ttc"), 44), ImageFont.truetype(str(fonts / "msyh.ttc"), 36))
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    roots = {side: build / "benchmarks" / f"record-{args.backend}-{stamp}-{side}" for side, build in builds.items()}
    out = roots["after"]
    for root in roots.values():
        root.mkdir(parents=True)
    movie = out / "ClothShowcase.mp4"
    print("Recording:", movie, flush=True)
    args_ffmpeg = ["ffmpeg", "-v", "error", "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", "2560x1440",
                   "-framerate", str(FPS), "-i", "pipe:0", "-an", "-c:v", "libx264", "-preset", "fast",
                   "-crf", "16", "-pix_fmt", "yuv420p", "-movflags", "+faststart", str(movie)]
    report = dict(backend=args.backend, fps=FPS, source_pixels=SIZE, crop=CROP,
                  note="Real Runtime presents aligned by physics tick. Capture overhead makes these unsuitable for timing.",
                  sources={k: str(v) for k, v in roots.items()}, shots={})
    with (out / "ffmpeg.log").open("wb") as log, subprocess.Popen(
            args_ffmpeg, stdin=subprocess.PIPE, stderr=log, creationflags=subprocess.CREATE_NO_WINDOW) as encoder:
        for action in SHOTS:
            clips = {}
            with tempfile.TemporaryDirectory(dir=out) as scratch:
                for side, build in builds.items():
                    folder = roots[side] / action
                    frames = folder / "frames" if args.keep_frames else Path(scratch) / side
                    folder.mkdir()
                    frames.mkdir()
                    print("Capture:", folder, flush=True)
                    clips[side] = (frames, capture(build, folder, frames, action, args))
                report["shots"][action] = encode_shot(encoder.stdin, action, clips, out, captions)
        encoder.stdin.close()
        check(encoder.wait(timeout=120) == 0, "Encoding failed, see ffmpeg.log")
    stream = subprocess.check_output(["ffprobe", "-v", "error", "-select_streams", "v:0", "-count_frames",
                                      "-show_entries", "stream=codec_name,width,height,nb_read_frames",
                                      "-of", "json", str(movie)], creationflags=subprocess.CREATE_NO_WINDOW)
    video, = json.loads(stream)["streams"]
    check((video["width"], video["height"]) == SIZE and video["codec_name"] == "h264"
          and int(video["nb_read_frames"]) == len(SHOTS)*DURATION*FPS//60, "Incomplete video")
    report.update(video=video, sha256=digest(movie))
    write_json(out / "recording.json", report)
    print("Ready:", movie)


if __name__ == "__main__":
    main()
