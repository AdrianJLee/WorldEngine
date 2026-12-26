"""Verify the zero-sized presentation path with a real hidden listen host on Windows."""
import argparse
from contextlib import ExitStack, contextmanager
import ctypes
from ctypes import wintypes
from pathlib import Path
import subprocess
import sys
import tempfile

from EditorPlay import free_port, require, wait_for
from RunMultiplayer import Peer, ROOT


@contextmanager
def zero_surface(host):
    # The engine's IsMinimized() handles both an iconified window and a
    # zero-sized client area. Exercise the latter without showing a taskbar item.
    user = ctypes.windll.user32
    windows = []

    @ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
    def find(hwnd, _):
        handle = wintypes.HWND(hwnd)
        owner = wintypes.DWORD()
        user.GetWindowThreadProcessId(handle, ctypes.byref(owner))
        if owner.value != host.proc.pid or user.IsWindowVisible(handle):
            return True
        rect = wintypes.RECT()
        if user.GetClientRect(handle, ctypes.byref(rect)) and rect.right > 0 and rect.bottom > 0:
            windows.append((rect.right * rect.bottom, handle))
        return True

    user.EnumWindows(find, 0)
    require(windows, "Hidden Runtime window missing")
    hwnd = max(windows, key=lambda pair: pair[0])[1]
    original = wintypes.RECT()
    require(user.GetWindowRect(hwnd, ctypes.byref(original)), "Cannot sample host window")

    def resize(width, height):
        # NOMOVE, NOZORDER, NOACTIVATE, NOSENDCHANGING. Do not activate the host.
        require(user.SetWindowPos(hwnd, None, 0, 0, width, height, 0x0416), "Window resize failed")
        require(not user.IsWindowVisible(hwnd), "Host was made visible")

    def minimized():
        rect = wintypes.RECT()
        require(user.GetClientRect(hwnd, ctypes.byref(rect)), "Host lost its presentation window")
        return rect.right == 0 or rect.bottom == 0

    try:
        resize(0, 0)
        wait_for("zero-sized host surface", minimized, 5)
        yield
        require(minimized(), "Host surface was restored before gameplay completed")
    finally:
        resize(original.right - original.left, original.bottom - original.top)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--runtime", type=Path, required=True)
    args = parser.parse_args()
    runtime = args.runtime.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix="WorldMinimized-") as tmp, ExitStack() as stack:
        directory = Path(tmp)
        project = directory / "projects/default"
        subprocess.run([sys.executable, "-B", ROOT / "tools/network/CreateExample.py",
                        "--language", "luau", "--output", project], check=True,
                       creationflags=subprocess.CREATE_NO_WINDOW)
        port = free_port()
        host = Peer(stack, directory, runtime, project, "host", port)
        wait_for("host UI frame", lambda: "Leave" in host.command("ui.text"))
        require(abs(host.height("Amber key") - 1) < .001, "Wrong initial key position")
        with zero_surface(host):
            tick = host.status()["tick"]
            guest = Peer(stack, directory, runtime, project, "guest", port)
            wait_for("admitted while not presenting", lambda: host.status()["ready"] == 2
                     and guest.status()["ready"] == 2)
            guest.send("take", 1)
            wait_for("key awarded", lambda: guest.height("Amber key") < 0 and
                     "private inventory key" in guest.text())
            guest.send("open", 2)
            wait_for("door lifted", lambda: abs(guest.height("Vault door") - 4.7) < .001)
            last = host.status()["tick"]
            require(last > tick and host.status()["received"] > 0, "Authority simulation stalled")
        wait_for("host can present again", lambda: abs(host.height("Vault door") - 4.7) < .001)
        require(host.text().count("granted once to") == 1, "Duplicate award after restore")
        print(f"PASS zero-sized host admitted guest, awarded key and lifted door at ticks {tick}..{last}")


if __name__ == "__main__":
    main()
