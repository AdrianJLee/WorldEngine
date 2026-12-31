"""Exercise native IME messages on an isolated, non-input Windows desktop.

python -B tests/Ui/EditorImeSmoke.py --build build/x64-Debug --out build/ime-smoke
"""
import argparse
from contextlib import contextmanager
import ctypes as ct
from ctypes import wintypes as wt
import json
import msvcrt
import os
from pathlib import Path
import re
import socket
import subprocess
import uuid

from ContentBrowserMenuSmoke import check, wait, widget
from EditorWorkspaceSmoke import checkout_state, node
from GameUiSmoke import ROOT, project_copy, stage


class Startup(ct.Structure):
    _fields_ = [("cb", wt.DWORD), ("reserved", wt.LPWSTR), ("desktop", wt.LPWSTR), ("title", wt.LPWSTR),
                ("geometry", wt.DWORD * 7), ("flags", wt.DWORD), ("show", wt.WORD), ("size", wt.WORD),
                ("data", wt.LPVOID), ("stdin", wt.HANDLE), ("stdout", wt.HANDLE), ("stderr", wt.HANDLE)]


class Process(ct.Structure):
    _fields_ = [("process", wt.HANDLE), ("thread", wt.HANDLE), ("pid", wt.DWORD), ("tid", wt.DWORD)]


user = ct.WinDLL("user32", use_last_error=True)
kernel = ct.WinDLL("kernel32", use_last_error=True)
user.CreateDesktopW.restype = user.GetThreadDesktop.restype = user.GetKeyboardLayout.restype = wt.HANDLE
SCALE = 1.25


@contextmanager
def private_desktop():
    # A hidden/headless GLFW window never gets native keyboard focus. Create a
    # separate desktop and bind only this test thread. Never call SwitchDesktop.
    name = "WorldIme-" + uuid.uuid4().hex
    old = user.GetThreadDesktop(kernel.GetCurrentThreadId())
    handle = user.CreateDesktopW(name, None, None, 0, 0x10000000, None)  # GENERIC_ALL
    if not handle:
        raise ct.WinError(ct.get_last_error())
    try:
        if not user.SetThreadDesktop(wt.HANDLE(handle)):
            raise ct.WinError(ct.get_last_error())
        try:
            yield name, wt.HANDLE(handle)
        finally:
            check(user.SetThreadDesktop(wt.HANDLE(old)), "Could not restore test thread desktop")
    finally:
        user.CloseDesktop(wt.HANDLE(handle))


@contextmanager
def editor(exe, project, out, desktop, result, *, vulkan_validation=False):
    with socket.socket() as sock:
        sock.bind(("127.0.0.1", 0))
        port = sock.getsockname()[1]
    profile = out / "profile"
    for path in ("AppData/Local", "AppData/Roaming", "Temp"):
        (profile / path).mkdir(parents=True)
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith("WLD_")}
    env.update(USERPROFILE=str(profile), HOME=str(profile), APPDATA=str(profile / "AppData/Roaming"),
               LOCALAPPDATA=str(profile / "AppData/Local"), TEMP=str(profile / "Temp"), TMP=str(profile / "Temp"),
               WLD_PROJECT_DIR=str(project), WLD_WINDOW_SIZE="1920x1080", WLD_UI_SCALE=str(SCALE),
               WLD_WUI_LAYOUT_PATH=str(out / "layout.json"), WLD_RESTORE_WINDOWS="none",
               WLD_MCP_AUTO_LAUNCH="0", WLD_LANG="en", WLD_TRACE_IME="1")
    if vulkan_validation:
        env["WLD_VULKAN_VALIDATION"] = "1"
    block = ct.create_unicode_buffer("".join(f"{k}={v}\0" for k, v in sorted(env.items(), key=lambda p: p[0].upper())))
    scene = project / "assets/scenes/ScriptingShowcase.wlevel"
    command = subprocess.list2cmdline([str(exe), "--project", str(project), "-scene", str(scene),
                                       f"--ai-control={port}"])
    log = out / "ime.log"
    proc = Process()
    with log.open("wb") as stream, open(os.devnull, "rb") as devnull:
        stdin, stdout = (msvcrt.get_osfhandle(f.fileno()) for f in (devnull, stream))
        for handle in (stdin, stdout):
            os.set_handle_inheritable(handle, True)
        startup = Startup(cb=ct.sizeof(Startup), desktop=desktop, flags=subprocess.STARTF_USESTDHANDLES,
                          stdin=stdin, stdout=stdout, stderr=stdout)
        if not kernel.CreateProcessW(str(exe), ct.create_unicode_buffer(command), None, None, True,
                                     subprocess.CREATE_NO_WINDOW | 0x400, block, str(exe.parent),
                                     ct.byref(startup), ct.byref(proc)):  # CREATE_UNICODE_ENVIRONMENT
            raise ct.WinError(ct.get_last_error())
    kernel.CloseHandle(wt.HANDLE(proc.thread))
    process = wt.HANDLE(proc.process)
    result.update(pid=proc.pid, desktop=desktop, scene=str(scene))
    print("Private Editor", proc.pid, desktop, log, flush=True)
    seq = 0

    def alive():
        return kernel.WaitForSingleObject(process, 0) == 258  # WAIT_TIMEOUT

    def send(cmd, **args):
        nonlocal seq
        check(alive(), log)
        seq += 1
        payload = dict(seq=seq, cmd=cmd, **{k: str(v) for k, v in args.items()})
        with socket.create_connection(("127.0.0.1", port), timeout=15) as link:
            link.sendall((json.dumps(payload) + "\n").encode())
            with link.makefile("rb") as reader:
                reply = json.loads(reader.readline(16 * 1024 * 1024))
        check(reply["seq"] == seq and reply["ok"], reply)
        value = reply.get("result")
        return json.loads(value) if cmd in ("state.dump", "ui.tree") and isinstance(value, str) else value

    def ready():
        check(alive(), log)
        return f"control channel listening on 127.0.0.1:{port}" in log.read_text("utf-8", errors="replace")

    listening = False
    try:
        listening = wait("private control channel", ready, 150)
        wait("ready Editor", lambda: send("ui.tree"), 30)
        snapshot = send("state.dump")
        check(Path(snapshot["scene"]) == scene and snapshot["entities"], snapshot["scene"])
        result["layout"] = hex(user.GetKeyboardLayout(proc.tid) or 0)
        yield send, proc.pid
    finally:
        try:
            if listening and alive():
                send("quit")
                check(kernel.WaitForSingleObject(process, 25000) == 0, "Editor did not quit")
            code = wt.DWORD()
            check(kernel.GetExitCodeProcess(process, ct.byref(code)) and code.value == 0, (log, code.value))
        finally:
            if alive():
                kernel.TerminateProcess(process, 1)
                kernel.WaitForSingleObject(process, 5000)
            kernel.CloseHandle(process)


def private_window(desktop, pid):
    handles = []

    def owned(hwnd):
        owner = wt.DWORD()
        return user.GetWindowThreadProcessId(hwnd, ct.byref(owner)) and owner.value == pid

    @ct.WINFUNCTYPE(wt.BOOL, wt.HWND, wt.LPARAM)
    def collect(handle, _):
        hwnd = wt.HWND(handle)
        name = ct.create_unicode_buffer(64)
        if (owned(hwnd) and user.IsWindowVisible(hwnd) and user.GetClassNameW(hwnd, name, len(name))
                and name.value.startswith("GLFW")):
            handles.append(hwnd)
        return True

    check(user.EnumDesktopWindows(desktop, collect, 0) and len(handles) == 1, (pid, handles))
    hwnd = handles[0]

    def post(msg, key=0, data=0):
        check(owned(hwnd) and user.PostMessageW(hwnd, msg, wt.WPARAM(key), wt.LPARAM(data)), (msg, key, pid))

    return post


def exercise(send, post, out, result):
    def field(**attrs):
        return node(send, "browser.search", kind="text-field", **attrs)

    def camera():
        return node(send, "viewport.camera.mode")["value"]

    def key(vk, scan):
        down = 1 | (scan << 16)
        post(0x100, vk, down)
        post(0x101, vk, down | 0xc0000000)

    def advance():
        start = field()["frame"]
        wait("native message pump", lambda: field()["frame"] >= start + 4)

    def trace():
        return (out / "ime.log").read_text("utf-8", errors="replace")

    def placement(previous=None):
        def changed():
            matches = re.findall(r"\[wui-ime\] caret field=(\d+) x=(\d+) y=(\d+) h=(\d+) composition=1 candidate=1", trace())
            points = [(int(x), int(y), int(h)) for target, x, y, h in matches if int(target) == widget("browser.search")]
            return points[-1] if points and points[-1] != previous else None

        point = wait("IMM composition and candidate read-back at the caret", changed)
        x, y, width, height = field()["rect"]
        check(x * SCALE <= point[0] <= (x + width) * SCALE and y * SCALE <= point[1]
              and point[1] + point[2] <= (y + height) * SCALE + 1, (point, field()))
        return point

    target = field()
    invoke = {k: target[k] for k in ("window", "panel", "kind", "id")}
    send("ui.invoke", **invoke)
    result["editing"] = field(focused=True)
    start = placement()
    before = camera()
    post(0x102, ord("a"), 1)  # Ordinary WM_CHAR before preedit.
    field(value="a", focused=True)
    typed = placement(start)
    check(typed[0] > start[0], (start, typed))

    # Exercise the Win32 window procedure. These are targeted IME messages,
    # not a claim that a physical user selected a particular conversion.
    post(0x10d)  # WM_IME_STARTCOMPOSITION
    key(0x0d, 0x1c)  # Return and Backspace belong to the IME during conversion.
    key(0x08, 0x0e)
    key(0x65, 0x4c)  # Keypad 5 must not switch the viewport projection.
    advance()
    check(camera() == before and field()["focused"] and field()["value"] == "a", field())
    post(0x10f, 0, 0x88)  # WM_IME_COMPOSITION, GCS_COMPSTR | GCS_CURSORPOS
    value = "中𠀀中"  # Repeated BMP characters and a UTF-16 surrogate pair.
    units = value.encode("utf-16-le")
    for i in range(0, len(units), 2):
        post(0x286, int.from_bytes(units[i:i+2], "little"), 1)  # WM_IME_CHAR
    post(0x10e)  # WM_IME_ENDCOMPOSITION
    advance()
    result["committed"] = field(value="a" + value, focused=True)
    end = placement(typed)
    check(end[0] > typed[0] and end[1:] == start[1:], (start, typed, end))
    result["caret"] = [start, typed, end]

    post(0x10d)
    wait("new composition", lambda: trace().count("[wui-ime] start") >= 2)
    send("ui.key", **invoke, key="Escape")  # WUI dismissal independent of the native IME.
    field(focused=False)
    wait("cancel on field loss", lambda: "[wui-ime] cancel" in trace())
    post(0x286, ord("坏"), 1)
    post(0x10e)
    key(0x65, 0x4c)
    advance()
    check(field()["value"] == "a" + value and camera() != before, (field(), camera()))
    result.update(cameraBefore=before, cameraAfter=camera(), dismissed=field())
    key(0x65, 0x4c)
    wait("restored projection", lambda: camera() == before)

    # Probe the existing keyboard profile without selecting or enabling an IME.
    # Only an actual, non-empty GCS_COMPSTR counts as OS preedit evidence.
    send("ui.invoke", **invoke)
    field(focused=True)
    send("ui.key", **invoke, key="A", ctrl=1)
    advance()
    send("ui.key", **invoke, key="Backspace")
    field(value=target["value"], focused=True)
    offset = len(trace())
    for vk, scan in ((ord("N"), 0x31), (ord("I"), 0x17)):
        key(vk, scan)
        advance()
    units = [int(n) for n in re.findall(r"\[wui-ime\] preedit units=(\d+)", trace()[offset:])]
    probe = result["systemIme"] = dict(preeditUnits=units, beforeConfirmation=field(), nonemptyPreedit=any(units))
    if any(units):
        key(0x20, 0x39)
        advance()
        probe["afterConfirmation"] = field(focused=True)
        converted = [int(n) for n in re.findall(r"\[wui-ime\] result units=(\d+)", trace()[offset:])]
        probe["resultUnits"] = converted
        check(probe["beforeConfirmation"]["value"] == target["value"], "Unconfirmed preedit entered the buffer")
        if converted:
            committed = probe["afterConfirmation"]["value"]
            check(committed != target["value"] and len(committed.encode("utf-16-le")) == 2 * sum(converted),
                  ("Wrong conversion result length", probe))
        else:
            print("NOT OBSERVED: system IME result after Space", flush=True)
    else:
        print("NOT OBSERVED: non-empty system IME preedit on the current private desktop profile", flush=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    build, out = args.build.resolve(), args.out.resolve()
    check(ROOT / "build" in out.parents and (ROOT / "build").resolve() == ROOT / "build", out)
    cache = (build / "CMakeCache.txt").read_text("utf-8").splitlines()
    check(any(s.startswith("CMAKE_HOME_DIRECTORY:INTERNAL=") and Path(s.split("=", 1)[1]) == ROOT
              for s in cache), "Build must belong to this checkout")
    before = checkout_state()
    out.mkdir(parents=True, exist_ok=False)
    exe, project = stage(build, out, "Editor"), project_copy(out)
    result = {"input": "targeted Win32 messages", "physicalCandidateSelection": False}
    try:
        with private_desktop() as (name, desktop), editor(exe, project, out, name, result) as (send, pid):
            try:
                exercise(send, private_window(desktop, pid), out, result)
            except Exception:
                result["tree"] = send("ui.tree")
                raise
    finally:
        (out / "ime.json").write_text(json.dumps(result, indent=2, ensure_ascii=False), encoding="utf-8")
        check(checkout_state() == before, "Unexpected checkout-local write")
    print("PASS: native IME messages, scaled IMM placement, UTF-16 commit, cancellation and keypad ownership")


if __name__ == "__main__":
    main()
